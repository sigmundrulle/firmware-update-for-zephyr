/* SPDX-License-Identifier: MIT */
/**
 * @file
 * @brief A small SMP client for the tests.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/mgmt/mcumgr/transport/serial.h>
#include <zephyr/sys/__assert.h>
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

/* The SMP header: the operations, the groups os and image, and their commands. */
#define OP_READ        0
#define OP_WRITE       2
#define OP_RESPONSE    1 /* Added to the request's operation. */
#define GROUP_OS       0
#define GROUP_IMAGE    1
#define ID_ECHO        0
#define ID_RESET       5
#define ID_IMAGE_STATE 0

/* Base64 characters in a full frame: without the start bytes and the newline. */
#define FRAME_CHARS (MCUMGR_SERIAL_MAX_FRAME - 3)

/* CBOR: a map without a given length, its end, and a text string whose length is one byte. */
#define CBOR_MAP       0xbf
#define CBOR_END       0xff
#define CBOR_TEXT_LEN8 0x78

/*
 * Make a request with the given operation, group, command and CBOR body, in as many frames as
 * needed.
 */
static void make_request(struct client_request *request, uint8_t op, uint16_t group, uint8_t seq,
			 uint8_t id, const uint8_t *cbor, size_t cbor_len)
{
	uint8_t packet[MAX_BYTES] = {0};
	uint8_t chars[MAX_BYTES * 2];
	size_t chars_len;
	size_t pos = LEN_SIZE;
	size_t start = 0;

	__ASSERT_NO_MSG(cbor_len <= MAX_BYTES - LEN_SIZE - HDR_SIZE - CRC_SIZE);

	packet[pos] = op;
	sys_put_be16(group, &packet[pos + 4]);
	packet[pos + 6] = seq;
	packet[pos + 7] = id;
	pos += HDR_SIZE;

	memcpy(&packet[pos], cbor, cbor_len);
	pos += cbor_len;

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

void client_make_echo(struct client_request *request, uint8_t seq, const char *text)
{
	uint8_t cbor[MAX_BYTES];
	size_t text_len = strlen(text);
	size_t pos = 0;

	__ASSERT_NO_MSG(text_len >= 24 && text_len <= 200);

	/* {"d": text} */
	cbor[pos++] = CBOR_MAP;
	cbor[pos++] = 0x61;
	cbor[pos++] = 'd';
	cbor[pos++] = CBOR_TEXT_LEN8;
	cbor[pos++] = text_len;
	memcpy(&cbor[pos], text, text_len);
	pos += text_len;
	cbor[pos++] = CBOR_END;

	make_request(request, OP_WRITE, GROUP_OS, seq, ID_ECHO, cbor, pos);
}

void client_make_reset(struct client_request *request, uint8_t seq, bool force)
{
	/* {} or {"force": true} */
	static const uint8_t empty[] = {CBOR_MAP, CBOR_END};
	static const uint8_t forced[] = {CBOR_MAP, 0x65, 'f', 'o', 'r', 'c', 'e', 0xf5, CBOR_END};

	if (force) {
		make_request(request, OP_WRITE, GROUP_OS, seq, ID_RESET, forced, sizeof(forced));
	} else {
		make_request(request, OP_WRITE, GROUP_OS, seq, ID_RESET, empty, sizeof(empty));
	}
}

void client_make_image_state(struct client_request *request, uint8_t seq, bool write)
{
	/* {} to read, {"confirm": true} to write */
	static const uint8_t empty[] = {CBOR_MAP, CBOR_END};
	static const uint8_t confirm[] = {CBOR_MAP, 0x67, 'c', 'o',  'n',     'f',
					  'i',      'r',  'm', 0xf5, CBOR_END};

	if (write) {
		make_request(request, OP_WRITE, GROUP_IMAGE, seq, ID_IMAGE_STATE, confirm,
			     sizeof(confirm));
	} else {
		make_request(request, OP_READ, GROUP_IMAGE, seq, ID_IMAGE_STATE, empty,
			     sizeof(empty));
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

/*
 * Check that data is exactly one correct response to a request with the given operation, group and
 * command; returns its CBOR body through cbor and cbor_len, and its header through hdr.
 */
static bool read_response(const uint8_t *data, size_t len, uint8_t op, uint16_t group, uint8_t id,
			  uint8_t *packet, const uint8_t **hdr_out, const uint8_t **cbor_out,
			  size_t *cbor_len_out)
{
	size_t packet_len = join_frames(data, len, packet, MAX_BYTES);
	const uint8_t *hdr = &packet[LEN_SIZE];
	size_t cbor_len;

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
	if (((hdr[0] & 0x07) != op + OP_RESPONSE) || (sys_get_be16(&hdr[2]) != cbor_len) ||
	    (sys_get_be16(&hdr[4]) != group) || (hdr[7] != id)) {
		return false;
	}

	*hdr_out = hdr;
	*cbor_out = &hdr[HDR_SIZE];
	*cbor_len_out = cbor_len;

	return true;
}

/* Find "rc" in a response's CBOR body; 0 if it has none. Returns false if its value is not read. */
static bool find_rc(const uint8_t *cbor, size_t cbor_len, int *rc)
{
	/* "rc" as a CBOR text string, then a small unsigned integer (0-23, or one byte after 0x18).
	 */
	static const uint8_t rc_key[] = {0x62, 'r', 'c'};

	*rc = 0;

	for (size_t i = 0; i + sizeof(rc_key) < cbor_len; i++) {
		if (memcmp(&cbor[i], rc_key, sizeof(rc_key)) == 0) {
			uint8_t value = cbor[i + sizeof(rc_key)];

			if (value < 0x18) {
				*rc = value;
			} else if ((value == 0x18) && (i + sizeof(rc_key) + 1 < cbor_len)) {
				*rc = cbor[i + sizeof(rc_key) + 1];
			} else {
				return false;
			}
			break;
		}
	}

	return true;
}

bool client_read_rc(const uint8_t *data, size_t len, uint8_t *seq, int *rc)
{
	uint8_t packet[MAX_BYTES];
	const uint8_t *hdr;
	const uint8_t *cbor;
	size_t cbor_len;

	if (!read_response(data, len, OP_WRITE, GROUP_OS, ID_RESET, packet, &hdr, &cbor,
			   &cbor_len)) {
		return false;
	}

	*seq = hdr[6];

	return find_rc(cbor, cbor_len, rc);
}

bool client_read_image_state_rc(const uint8_t *data, size_t len, bool write, uint8_t *seq, int *rc)
{
	uint8_t packet[MAX_BYTES];
	const uint8_t *hdr;
	const uint8_t *cbor;
	size_t cbor_len;

	if (!read_response(data, len, write ? OP_WRITE : OP_READ, GROUP_IMAGE, ID_IMAGE_STATE,
			   packet, &hdr, &cbor, &cbor_len)) {
		return false;
	}

	*seq = hdr[6];

	return find_rc(cbor, cbor_len, rc);
}

bool client_read_echo(const uint8_t *data, size_t len, struct client_response *response)
{
	uint8_t packet[MAX_BYTES];
	const uint8_t *hdr;
	const uint8_t *cbor;
	size_t cbor_len;
	size_t text_len;

	if (!read_response(data, len, OP_WRITE, GROUP_OS, ID_ECHO, packet, &hdr, &cbor,
			   &cbor_len)) {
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
