/**
 * @file What fuz's source files share; not part of the C API.
 */
#pragma once

#include <sys/types.h>

#include <zephyr/dfu/mcuboot.h>
#include <zephyr/storage/flash_map.h>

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
