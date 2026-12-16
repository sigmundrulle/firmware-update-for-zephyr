/* SPDX-License-Identifier: MIT */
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

/**
 * @brief Read the version of the image in slot 1 only where mcumgr looks for it, at @p start.
 *
 * With swap using offset, the previous image at the start of the slot after a confirmed swap is
 * not read: mcumgr cannot mark it for test. Takes @p start for the tests, as
 * fuz_read_secondary_version() does.
 *
 * @param fa Slot 1, open.
 * @param start Where Zephyr places the image in the slot.
 * @param[out] version Filled in on success only.
 *
 * @retval 0 Success.
 * @retval -ENOENT No complete image at @p start.
 * @retval -errno Other negative errno if slot 1 could not be read.
 */
int fuz_read_mcumgr_secondary_version(const struct flash_area *fa, off_t start,
				      struct mcuboot_img_sem_ver *version);

/**
 * @brief Open slot 1 and read its image's version where mcumgr looks for it.
 *
 * @param[out] version Filled in on success only.
 *
 * @retval 0 Success.
 * @retval -EINVAL @p version is NULL.
 * @retval -ENOENT No complete image where mcumgr looks.
 * @retval -errno Other negative errno if slot 1 could not be opened or read.
 */
int fuz_get_mcumgr_secondary_version(struct mcuboot_img_sem_ver *version);

/**
 * @brief Compare two image versions as MCUboot does by default: major, minor and revision, not the
 * build number.
 *
 * @param a The first version.
 * @param b The second version.
 *
 * @return A negative value if @p a is older than @p b, 0 if they are the same version, whatever
 * their build numbers, and a positive value if @p a is newer.
 */
int fuz_version_cmp(const struct mcuboot_img_sem_ver *a, const struct mcuboot_img_sem_ver *b);

/**
 * @brief Read a new image's version from the first bytes of its upload.
 *
 * @param data The first bytes of the new image, from its first upload chunk.
 * @param len Number of bytes in @p data.
 * @param[out] version Filled in on success only.
 *
 * @retval 0 Success.
 * @retval -ENOENT @p data does not start with an MCUboot image header.
 */
int fuz_read_upload_version(const uint8_t *data, size_t len, struct mcuboot_img_sem_ver *version);

/**
 * @brief Check whether an image of @p version is older than the running image.
 *
 * @param version The version of the image to install.
 *
 * @return true if it is older; false if it is not, or if the running image's version cannot be
 * read (MCUboot still checks the image).
 */
bool fuz_is_downgrade(const struct mcuboot_img_sem_ver *version);

/**
 * @brief Find a TLV in the protected TLV area of the image at @p off, which MCUboot's hash and
 * signature cover.
 *
 * @param fa The slot, open.
 * @param off Where the image starts in the slot.
 * @param type The type of the TLV to find.
 * @param[out] value_off Where the TLV's value starts in the slot, on success only.
 * @param[out] len The value's length, on success only.
 *
 * @retval 0 Success.
 * @retval -ENOENT No image starts at @p off.
 * @retval -ENODATA The image has no protected TLV area, or no TLV of @p type in it.
 * @retval -errno Other negative errno if the slot could not be read.
 */
int fuz_find_protected_tlv(const struct flash_area *fa, off_t off, uint16_t type, off_t *value_off,
			   uint16_t *len);

/**
 * @brief Check that the image at @p start in slot 1 is for this board, and erase its header's
 * sector if not.
 *
 * The image is for this board if the protected TLV area, which the hash and the signature cover,
 * has a TLV of type CONFIG_FUZ_BOARD_TLV whose value is CONFIG_BOARD_TARGET, all of it. An image
 * without one is erased too.
 *
 * @param fa Slot 1, open.
 * @param start Where the image starts in the slot.
 *
 * @retval 0 The image is for this board, and is kept.
 * @retval 1 The image is for another board or has no board target: its header's sector was
 * erased.
 * @retval -ENOENT No image starts at @p start.
 * @retval -errno Other negative errno if the slot could not be read or erased.
 */
int fuz_check_secondary_board(const struct flash_area *fa, off_t start);

/**
 * @brief Erase the sectors of slot 1 where a new image's TLVs will be written, at the start of its
 * upload.
 *
 * mcumgr erases slot 1 only as it writes, so after a stopped upload an earlier image's TLVs can
 * still be where the new image's go. If they hold the new image's hash, mcumgr would accept an
 * image test of the half image. Needs CONFIG_FLASH_PAGE_LAYOUT.
 *
 * @param fa Slot 1, open.
 * @param start Where the image starts in the slot.
 * @param data The first bytes of the new image, from its first upload chunk.
 * @param len Number of bytes in @p data.
 * @param image_size The size of the whole image: header, code and TLVs.
 *
 * @retval 0 The sectors were erased.
 * @retval -ENOENT @p data does not start with an MCUboot image header, or its TLVs would not fit
 * in the slot: nothing erased.
 * @retval -errno Other negative errno if the flash could not be erased.
 */
int fuz_erase_stale_tlvs(const struct flash_area *fa, off_t start, const uint8_t *data, size_t len,
			 uint64_t image_size);

/**
 * @brief The largest image MCUboot can swap in with swap using offset, as its app_max_size().
 *
 * The smaller of slot 0 minus @p footer and slot 1 minus @p footer and one sector (an update is
 * written one sector into slot 1). Needs CONFIG_FLASH_PAGE_LAYOUT, for the sector's size.
 *
 * @param slot0 Slot 0, open.
 * @param slot1 Slot 1, open.
 * @param footer MCUboot's trailer rounded up to whole sectors: CONFIG_MCUBOOT_UPDATE_FOOTER_SIZE,
 * from sysbuild.
 * @param[out] max_size Header, code and TLVs at most, in bytes; on success only.
 *
 * @retval 0 Success.
 * @retval -EINVAL The sector size is not known, or @p footer does not leave room in a slot.
 */
int fuz_max_upload_size(const struct flash_area *slot0, const struct flash_area *slot1,
			uint32_t footer, uint64_t *max_size);
