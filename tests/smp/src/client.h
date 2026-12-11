/* SPDX-License-Identifier: MIT */
/**
 * @file
 * @brief A small SMP client for the tests: makes os echo, os reset and image state requests and
 * reads the responses.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** A request as frames, each ending with a newline that its length includes. */
struct client_request {
	uint8_t frame[4][128];
	size_t len[4];
	size_t count;
};

/** An os echo response. */
struct client_response {
	uint8_t seq;
	char text[256];
};

/**
 * @brief Make an os echo request.
 *
 * @param[out] request The request, in as many frames as it needs.
 * @param seq Sequence number, which the response repeats.
 * @param text Text to echo, 24 to 200 characters.
 */
void client_make_echo(struct client_request *request, uint8_t seq, const char *text);

/**
 * @brief Make an os reset request.
 *
 * @param[out] request The request, in one frame.
 * @param seq Sequence number, which the response repeats.
 * @param force true to send {"force": true}, which fuz ignores.
 */
void client_make_reset(struct client_request *request, uint8_t seq, bool force);

/**
 * @brief Read an os reset response.
 *
 * Checks the frames' start bytes, the packet's length and checksum, and that it is the response to
 * an os reset.
 *
 * @param data The response's frames, one after the other.
 * @param len Number of bytes in @p data.
 * @param[out] seq The response's sequence number.
 * @param[out] rc The response's "rc", or 0 if it has none (success).
 *
 * @return true if @p data is exactly one correct response, false otherwise.
 */
bool client_read_rc(const uint8_t *data, size_t len, uint8_t *seq, int *rc);

/**
 * @brief Make an image state request.
 *
 * @param[out] request The request, in one frame.
 * @param seq Sequence number, which the response repeats.
 * @param write true for a write ({"confirm": true}), false for a read.
 */
void client_make_image_state(struct client_request *request, uint8_t seq, bool write);

/**
 * @brief Read an image state response.
 *
 * Checks the frames' start bytes, the packet's length and checksum, and that it is the response to
 * an image state read or write.
 *
 * @param data The response's frames, one after the other.
 * @param len Number of bytes in @p data.
 * @param write true if the request was a write, false if a read.
 * @param[out] seq The response's sequence number.
 * @param[out] rc The response's "rc", or 0 if it has none (success).
 *
 * @return true if @p data is exactly one correct response, false otherwise.
 */
bool client_read_image_state_rc(const uint8_t *data, size_t len, bool write, uint8_t *seq, int *rc);

/**
 * @brief Read an os echo response.
 *
 * Checks the frames' start bytes, the packet's length and checksum, and that it is the response to
 * an os echo.
 *
 * @param data The response's frames, one after the other.
 * @param len Number of bytes in @p data.
 * @param[out] response Filled in on success.
 *
 * @return true if @p data is exactly one correct response, false otherwise.
 */
bool client_read_echo(const uint8_t *data, size_t len, struct client_response *response);
