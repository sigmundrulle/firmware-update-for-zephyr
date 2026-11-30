/**
 * @file fuz's SMP transport: frames in from the product, mcumgr's responses out to it.
 */
#include <errno.h>
#include <string.h>

#include <zephyr/init.h>
#include <zephyr/logging/log.h>
#include <zephyr/mgmt/mcumgr/smp/smp.h>
#include <zephyr/mgmt/mcumgr/transport/serial.h>
#include <zephyr/mgmt/mcumgr/transport/smp.h>
#include <zephyr/net_buf.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>
#include <zephyr/toolchain.h>

#include <mgmt/mcumgr/transport/smp_internal.h>

#include "fuz/fuz.h"
#include "fuz_internal.h"

LOG_MODULE_DECLARE(fuz, CONFIG_FUZ_LOG_LEVEL);

/* The longest frame accepted, the newline included: the same as Zephyr's UART transport. */
#define FUZ_RX_FRAME_SIZE 128U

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

static uint16_t smp_get_mtu(const struct net_buf *nb)
{
	ARG_UNUSED(nb);

	return CONFIG_MCUMGR_TRANSPORT_NETBUF_SIZE;
}

static struct smp_transport transport = {
	.functions =
		{
			.output = smp_output,
			.get_mtu = smp_get_mtu,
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
	 * NULL until the packet is complete. A broken frame is dropped, and the client times out.
	 */
	nb = mcumgr_serial_process_frag(&rx, frame, len);
	if (nb != NULL) {
		smp_rx_req(&transport, nb);
	}

	return 0;
}
