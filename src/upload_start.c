/* SPDX-License-Identifier: MIT */
/**
 * @file
 * @brief At the start of an upload: refuse an image too large for MCUboot's swap using offset or
 * older than the running one, and erase the sectors of slot 1 where the new image's TLVs will be
 * written, so that a stopped upload leaves no earlier image's hash there.
 */
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/types.h>

#include <zephyr/drivers/flash.h>
#include <zephyr/logging/log.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>

#include <bootutil/image.h>

#if defined(CONFIG_FUZ_ERASE_STALE_TLVS) || defined(CONFIG_FUZ_UPLOAD_SIZE_CHECK) ||               \
	defined(CONFIG_FUZ_REFUSE_DOWNGRADE)
#include <zephyr/dfu/mcuboot.h>
#include <zephyr/init.h>
/* With CONFIG_MCUMGR_GRP_IMG, also img_mgmt_callbacks.h, which cannot be included on its own. */
#include <zephyr/mgmt/mcumgr/grp/img_mgmt/img_mgmt.h>
#include <zephyr/mgmt/mcumgr/mgmt/callbacks.h>
#include <zephyr/mgmt/mcumgr/mgmt/mgmt.h>
#include <zephyr/toolchain.h>
#endif

#include "fuz_internal.h"

LOG_MODULE_DECLARE(fuz, CONFIG_FUZ_LOG_LEVEL);

#if defined(CONFIG_FLASH_PAGE_LAYOUT)

int fuz_erase_stale_tlvs(const struct flash_area *fa, off_t start, const uint8_t *data, size_t len,
			 uint64_t image_size)
{
	const struct device *dev = flash_area_get_device(fa);
	struct image_header header;
	uint64_t first;
	uint64_t end;
	off_t off;
	int rc;

	/* The new image's header, from the first bytes of its upload. */
	if (start < 0 || len < sizeof(header)) {
		return -ENOENT;
	}
	memcpy(&header, data, sizeof(header));
	if (sys_le32_to_cpu(header.ih_magic) != IMAGE_MAGIC) {
		return -ENOENT;
	}

	/*
	 * The TLVs come right after the header and the code, up to the end of the image. Counted in
	 * 64 bits, so that a broken header's sizes cannot wrap around.
	 */
	first = (uint64_t)start + sys_le16_to_cpu(header.ih_hdr_size) +
		sys_le32_to_cpu(header.ih_img_size);
	end = (uint64_t)start + image_size;
	if (first >= end || end > fa->fa_size) {
		return -ENOENT;
	}

	/* Erase each sector the TLVs will be written to, whole: flash is erased by the sector. */
	off = (off_t)first;
	while ((uint64_t)off < end) {
		struct flash_pages_info page;
		off_t page_off;

		rc = flash_get_page_info_by_offs(dev, fa->fa_off + off, &page);
		if (rc != 0) {
			return rc;
		}
		page_off = page.start_offset - (off_t)fa->fa_off;

		/* flatten: also on flash that is written over without an erase, as mcumgr does. */
		rc = flash_area_flatten(fa, page_off, page.size);
		if (rc != 0) {
			return rc;
		}
		off = page_off + (off_t)page.size;
	}

	return 0;
}

/* The size of the sector at off in fa, or 0 if the flash driver does not know it. */
static size_t sector_size_at(const struct flash_area *fa, off_t off)
{
	struct flash_pages_info page;

	if (flash_get_page_info_by_offs(flash_area_get_device(fa), fa->fa_off + off, &page) != 0) {
		return 0;
	}

	return page.size;
}

int fuz_max_upload_size(const struct flash_area *slot0, const struct flash_area *slot1,
			uint32_t footer, uint64_t *max_size)
{
	size_t sector = sector_size_at(slot1, 0);
	uint64_t in_slot0;
	uint64_t in_slot1;

	/*
	 * As MCUboot's app_max_size() for swap using offset: the trailer, rounded up to whole
	 * sectors (sysbuild's footer), at the end of each slot; and in slot 1, the sector the
	 * update is written past.
	 */
	if (sector == 0 || (uint64_t)footer + sector >= slot1->fa_size ||
	    footer >= slot0->fa_size) {
		return -EINVAL;
	}

	in_slot0 = (uint64_t)slot0->fa_size - footer;
	in_slot1 = (uint64_t)slot1->fa_size - footer - sector;
	*max_size = MIN(in_slot0, in_slot1);

	return 0;
}

#endif /* CONFIG_FLASH_PAGE_LAYOUT */

#if defined(CONFIG_FUZ_ERASE_STALE_TLVS) || defined(CONFIG_FUZ_UPLOAD_SIZE_CHECK) ||               \
	defined(CONFIG_FUZ_REFUSE_DOWNGRADE)

#if defined(CONFIG_FUZ_UPLOAD_SIZE_CHECK)
/* Whether MCUboot could swap in an image of image_size; true if that cannot be worked out. */
static bool fits_for_mcuboot(uint64_t image_size)
{
	const struct flash_area *slot0;
	const struct flash_area *slot1;
	uint64_t max_size = 0;
	int err;

	if (flash_area_open(PARTITION_ID(slot0_partition), &slot0) != 0) {
		return true;
	}
	if (flash_area_open(FUZ_SLOT1_ID, &slot1) != 0) {
		flash_area_close(slot0);
		return true;
	}

	err = fuz_max_upload_size(slot0, slot1, CONFIG_MCUBOOT_UPDATE_FOOTER_SIZE, &max_size);

	flash_area_close(slot1);
	flash_area_close(slot0);

	if (err != 0) {
		/* mcumgr's own size check still applies. */
		LOG_ERR("Could not work out MCUboot's largest image: %d", err);
		return true;
	}

	if (image_size > max_size) {
		LOG_WRN("Upload of %llu B refused: MCUboot swaps at most %llu B",
			(unsigned long long)image_size, (unsigned long long)max_size);
		return false;
	}

	return true;
}
#endif /* CONFIG_FUZ_UPLOAD_SIZE_CHECK */

#if defined(CONFIG_FUZ_REFUSE_DOWNGRADE)
/* Whether the image being uploaded is older than the running one; false if that is not known. */
static bool upload_is_downgrade(const struct img_mgmt_upload_check *check)
{
	struct mcuboot_img_sem_ver version;

	/* Not an MCUboot image: mcumgr and MCUboot refuse it anyway. */
	if (fuz_read_upload_version(check->req->img_data.value, check->req->img_data.len,
				    &version) != 0) {
		return false;
	}

	return fuz_is_downgrade(&version);
}
#endif /* CONFIG_FUZ_REFUSE_DOWNGRADE */

#if defined(CONFIG_FUZ_ERASE_STALE_TLVS)
/* Erase where the new image's TLVs go; an error is logged, and MCUboot still checks the image. */
static void erase_stale_tlvs(const struct img_mgmt_upload_check *check)
{
	const struct flash_area *fa;
	int err;

	if (flash_area_open(FUZ_SLOT1_ID, &fa) != 0) {
		LOG_ERR("Could not open slot 1 to erase its old TLVs");
		return;
	}

	err = fuz_erase_stale_tlvs(fa, (off_t)boot_get_image_start_offset(FUZ_SLOT1_ID),
				   check->req->img_data.value, check->req->img_data.len,
				   check->action->size);

	flash_area_close(fa);

	/* -ENOENT: not an MCUboot image, or one that does not fit; MCUboot refuses it anyway. */
	if (err != 0 && err != -ENOENT) {
		LOG_ERR("Could not erase slot 1 where the new TLVs go: %d", err);
	}
}
#endif /* CONFIG_FUZ_ERASE_STALE_TLVS */

/* Called by mcumgr in its own thread before each upload chunk is written; an error stops it. */
static enum mgmt_cb_return upload_chunk(uint32_t event, enum mgmt_cb_return prev_status,
					int32_t *rc, uint16_t *group, bool *abort_more, void *data,
					size_t data_size)
{
	const struct img_mgmt_upload_check *check = data;

	ARG_UNUSED(event);
	ARG_UNUSED(prev_status);
	ARG_UNUSED(group);
	ARG_UNUSED(abort_more);
	ARG_UNUSED(data_size);

	/* Only the first chunk (offset 0) is checked: it holds the image's header. */
	if (check->req->off != 0 || check->action->area_id != FUZ_SLOT1_ID) {
		return MGMT_CB_OK;
	}

#if defined(CONFIG_FUZ_UPLOAD_SIZE_CHECK)
	/* An rc, not a group error: from this hook, Zephyr 4.4 sends a group error malformed. */
	if (!fits_for_mcuboot(check->action->size)) {
		LOG_WRN("Upload refused: the image is larger than MCUboot can swap in");
		*rc = MGMT_ERR_EINVAL;
		return MGMT_CB_ERROR_RC;
	}
#endif

#if defined(CONFIG_FUZ_REFUSE_DOWNGRADE)
	if (upload_is_downgrade(check)) {
		LOG_WRN("Upload refused: the image is older than the running one");
		*rc = MGMT_ERR_EACCESSDENIED;
		return MGMT_CB_ERROR_RC;
	}
#endif

#if !defined(CONFIG_FUZ_UPLOAD_SIZE_CHECK) && !defined(CONFIG_FUZ_REFUSE_DOWNGRADE)
	ARG_UNUSED(rc);
#endif

#if defined(CONFIG_FUZ_ERASE_STALE_TLVS)
	erase_stale_tlvs(check);
#endif

	return MGMT_CB_OK;
}

static struct mgmt_callback upload_chunk_callback = {
	.callback = upload_chunk,
	.event_id = MGMT_EVT_OP_IMG_MGMT_DFU_CHUNK,
};

static int fuz_upload_start_init(void)
{
	mgmt_callback_register(&upload_chunk_callback);

	return 0;
}

SYS_INIT(fuz_upload_start_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);

#endif /* the options on the upload hook */
