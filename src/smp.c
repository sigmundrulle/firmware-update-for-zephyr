/* SPDX-License-Identifier: MIT */
/**
 * @file
 * @brief fuz's SMP transport: frames in from the product, mcumgr's responses out to it.
 *
 * An SMP packet, a request or a response, is sent as one or more frames. A frame is one line on the
 * serial port: two start bytes, base64 and a newline.
 *
 * In, in the product's thread: the product calls fuz_receive_smp_frame() for each frame.
 * mcumgr_serial_process_frag() decodes it and puts the packet together in a net_buf (a buffer from
 * a fixed pool). When the packet is whole, smp_rx_req() queues it for mcumgr, and the product's
 * thread goes on.
 *
 * Out, in mcumgr's thread: mcumgr carries out the command and calls smp_output() with the response.
 * mcumgr_serial_tx_pkt() makes frames of it and calls collect_frame() with a few bytes at a time;
 * collect_frame() gives the product one whole frame at a time, through fuz_write_out().
 */
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/init.h>
#include <zephyr/logging/log.h>
#include <zephyr/mgmt/mcumgr/smp/smp.h>
#include <zephyr/mgmt/mcumgr/transport/serial.h>
#include <zephyr/mgmt/mcumgr/transport/smp.h>
#include <zephyr/net_buf.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/toolchain.h>

#include <mgmt/mcumgr/transport/smp_internal.h>

#include "fuz/fuz.h"
#include "fuz_internal.h"

LOG_MODULE_DECLARE(fuz, CONFIG_FUZ_LOG_LEVEL);

/* The longest frame accepted, the newline included: the same as Zephyr's UART transport. */
#define FUZ_RX_FRAME_SIZE 128U

BUILD_ASSERT(FUZ_RX_FRAME_SIZE >= MCUMGR_SERIAL_MAX_FRAME,
	     "fuz: the longest frame a client may send must be accepted");

/* The response frame being put together; only mcumgr's thread uses it. */
static uint8_t tx_frame[MCUMGR_SERIAL_MAX_FRAME];
static size_t tx_len;

/*
 * mcumgr hands over a frame a few bytes at a time, and ends it with a newline. The product gets it
 * in one call, so that its own text cannot end up in the middle of a frame.
 */
static int collect_frame(const void *data, int len)
{
	int rc;

	if (tx_len + (size_t)len > sizeof(tx_frame)) {
		return -ENOMEM;
	}

	memcpy(&tx_frame[tx_len], data, len);
	tx_len += len;

	/* The frame is not whole yet: the rest of it comes in the next calls. */
	if (tx_frame[tx_len - 1] != '\n') {
		return 0;
	}

	rc = fuz_write_out(tx_frame, tx_len);
	tx_len = 0;

	return rc;
}

static int smp_output(struct net_buf *nb)
{
	int rc;

	tx_len = 0;
	rc = mcumgr_serial_tx_pkt(nb->data, nb->len, collect_frame);
	smp_packet_free(nb);

	if (rc != 0) {
		LOG_ERR("Could not write an SMP response: %d", rc);
	}

	/*
	 * 0 also when the write failed: otherwise mcumgr sends an error response, although the
	 * command has been carried out. The client times out instead.
	 */
	return 0;
}

/* How mcumgr reaches us: it calls output with each response to a packet given to smp_rx_req(). */
static struct smp_transport transport = {
	.functions =
		{
			.output = smp_output,
		},
};

static int fuz_smp_init(void)
{
	return smp_transport_init(&transport);
}

SYS_INIT(fuz_smp_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);

int fuz_receive_smp_frame(const uint8_t *data, size_t len)
{
	/*
	 * Aligned: mcumgr reads the start bytes as a uint16_t, which faults at an odd address on
	 * Cortex-M0+.
	 */
	static uint8_t frame[FUZ_RX_FRAME_SIZE] __aligned(2);
	static struct mcumgr_serial_rx_ctxt rx;
	struct net_buf *nb;
	uint16_t start;

	if (!fuz_is_initialized()) {
		return -EPERM;
	}

	if ((data == NULL) || (len < sizeof(start)) || (len > sizeof(frame))) {
		return -EINVAL;
	}

	start = sys_get_be16(data);
	if ((start != MCUMGR_SERIAL_HDR_PKT) && (start != MCUMGR_SERIAL_HDR_FRAG)) {
		return -EINVAL;
	}

	/* Allocated here and not by mcumgr, whose NULL below does not say why. */
	if (rx.nb == NULL) {
		rx.nb = smp_packet_alloc();
		if (rx.nb == NULL) {
			return -ENOMEM;
		}
		net_buf_reset(rx.nb);
	}

	memcpy(frame, data, len);

	/*
	 * NULL until the packet is complete; rx then keeps what has come so far, until the next
	 * call. NULL also for a broken frame, which is dropped: the client times out.
	 */
	nb = mcumgr_serial_process_frag(&rx, frame, len);
	if (nb != NULL) {
		smp_rx_req(&transport, nb);
	}

	return 0;
}
