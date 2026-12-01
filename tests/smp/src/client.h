/**
 * @file A small SMP client for the tests: makes os echo requests and reads the responses.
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
