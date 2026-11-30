/**
 * @file What fuz's source files share; not part of the C API.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/**
 * @brief Check whether fuz_init() has been called.
 *
 * @return true if it has been called with a write function, false otherwise.
 */
bool fuz_is_initialized(void);

/**
 * @brief Write bytes to the product's serial port, with the function given to fuz_init().
 *
 * @param data Bytes to write, only valid during the call.
 * @param len Number of bytes in @p data.
 *
 * @retval 0 Success.
 * @retval -EPERM fuz_init() has not been called.
 * @retval -errno Other negative errno from the product's function.
 */
int fuz_write_out(const uint8_t *data, size_t len);
