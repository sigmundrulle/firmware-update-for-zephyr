/**
 * @file
 * @brief What fuz's source files share; not part of the C API.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include <zephyr/dfu/mcuboot.h>
#include <zephyr/storage/flash_map.h>

/* The flash area of slot 1. */
#define FUZ_SLOT1_ID PARTITION_ID(slot1_partition)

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

/**
 * @brief Read the version of the image in slot 1.
 *
 * Looks at @p start and, if no complete image is there, at the start of the slot. Takes @p start so
 * that the tests can try it: swap using offset cannot be built on native_sim.
 *
 * @param fa Slot 1, open.
 * @param start Where Zephyr places the image in the slot.
 * @param[out] version Filled in on success only.
 *
 * @retval 0 Success.
 * @retval -ENOENT No complete image.
 * @retval -errno Other negative errno if slot 1 could not be read.
 */
int fuz_read_secondary_version(const struct flash_area *fa, off_t start,
			       struct mcuboot_img_sem_ver *version);
