/**
 * @file A small SMP client for the tests.
 */
#include <string.h>

#include <zephyr/mgmt/mcumgr/transport/serial.h>
#include <zephyr/sys/base64.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/crc.h>
#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>

#include "client.h"

/* A packet on the serial port: length, SMP header, CBOR, CRC. */
#define LEN_SIZE  2
#define HDR_SIZE  8
#define CRC_SIZE  2
#define MAX_BYTES 384

/* The SMP header of an os echo: the operation, group 0 (os) and command 0 (echo). */
#define OP_WRITE          2
#define OP_WRITE_RESPONSE 3

/* Base64 characters in a full frame: without the start bytes and the newline. */
#define FRAME_CHARS (MCUMGR_SERIAL_MAX_FRAME - 3)

/* CBOR: a map without a given length, its end, and a text string whose length is one byte. */
#define CBOR_MAP       0xbf
#define CBOR_END       0xff
#define CBOR_TEXT_LEN8 0x78

void client_make_echo(struct client_request *request, uint8_t seq, const char *text)
{
	uint8_t packet[MAX_BYTES] = {0};
	uint8_t chars[MAX_BYTES * 2];
	size_t text_len = strlen(text);
	size_t chars_len;
	size_t pos = LEN_SIZE;
	size_t start = 0;

	__ASSERT_NO_MSG(text_len >= 24 && text_len <= 200);

	packet[pos] = OP_WRITE;
	packet[pos + 6] = seq;
	pos += HDR_SIZE;

	/* {"d": text} */
	packet[pos++] = CBOR_MAP;
	packet[pos++] = 0x61;
	packet[pos++] = 'd';
	packet[pos++] = CBOR_TEXT_LEN8;
	packet[pos++] = text_len;
	memcpy(&packet[pos], text, text_len);
	pos += text_len;
	packet[pos++] = CBOR_END;

	sys_put_be16(pos - LEN_SIZE - HDR_SIZE, &packet[LEN_SIZE + 2]);
	sys_put_be16(pos - LEN_SIZE + CRC_SIZE, packet);
	sys_put_be16(crc16_itu_t(0, &packet[LEN_SIZE], pos - LEN_SIZE), &packet[pos]);
	pos += CRC_SIZE;

	zassert_ok(base64_encode(chars, sizeof(chars), &chars_len, packet, pos));

	request->count = 0;
	while (start < chars_len) {
		uint8_t *frame = request->frame[request->count];
		size_t n = MIN(chars_len - start, FRAME_CHARS);

		sys_put_be16((start == 0) ? MCUMGR_SERIAL_HDR_PKT : MCUMGR_SERIAL_HDR_FRAG, frame);
		memcpy(&frame[2], &chars[start], n);
		frame[2 + n] = '\n';
		request->len[request->count] = 2 + n + 1;
		request->count++;
		start += n;
	}
}

/* Put the frames' contents together into packet; returns its length, 0 if a frame is wrong. */
static size_t join_frames(const uint8_t *data, size_t len, uint8_t *packet, size_t size)
{
	size_t packet_len = 0;
	size_t pos = 0;

	while (pos < len) {
		const uint8_t *end = memchr(&data[pos], '\n', len - pos);
		uint16_t start = (pos == 0) ? MCUMGR_SERIAL_HDR_PKT : MCUMGR_SERIAL_HDR_FRAG;
		size_t frame_len;
		size_t n;

		if (end == NULL) {
			return 0;
		}

		frame_len = end - &data[pos];
		if ((frame_len < 2) || (sys_get_be16(&data[pos]) != start)) {
			return 0;
		}

		if (base64_decode(&packet[packet_len], size - packet_len, &n, &data[pos + 2],
				  frame_len - 2) != 0) {
			return 0;
		}

		packet_len += n;
		pos += frame_len + 1;
	}

	return packet_len;
}

bool client_read_echo(const uint8_t *data, size_t len, struct client_response *response)
{
	uint8_t packet[MAX_BYTES];
	size_t packet_len = join_frames(data, len, packet, sizeof(packet));
	const uint8_t *hdr = &packet[LEN_SIZE];
	const uint8_t *cbor = &hdr[HDR_SIZE];
	size_t cbor_len;
	size_t text_len;

	if (packet_len < LEN_SIZE + HDR_SIZE + CRC_SIZE) {
		return false;
	}

	if (sys_get_be16(packet) != packet_len - LEN_SIZE) {
		return false;
	}

	/* Over the packet and its CRC, the result is 0. */
	if (crc16_itu_t(0, hdr, packet_len - LEN_SIZE) != 0) {
		return false;
	}

	cbor_len = packet_len - LEN_SIZE - HDR_SIZE - CRC_SIZE;
	if (((hdr[0] & 0x07) != OP_WRITE_RESPONSE) || (sys_get_be16(&hdr[2]) != cbor_len) ||
	    (sys_get_be16(&hdr[4]) != 0) || (hdr[7] != 0)) {
		return false;
	}

	/* {"r": text} */
	if ((cbor_len < 6) || (cbor[0] != CBOR_MAP) || (cbor[1] != 0x61) || (cbor[2] != 'r') ||
	    (cbor[3] != CBOR_TEXT_LEN8)) {
		return false;
	}

	text_len = cbor[4];
	if ((cbor_len != text_len + 6) || (cbor[5 + text_len] != CBOR_END)) {
		return false;
	}

	response->seq = hdr[6];
	memcpy(response->text, &cbor[5], text_len);
	response->text[text_len] = '\0';

	return true;
}
