/**
 * @file
 * @brief At the start of an upload, erase the sectors of slot 1 where the new image's TLVs will be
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

#if defined(CONFIG_FUZ_ERASE_STALE_TLVS)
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

#endif /* CONFIG_FLASH_PAGE_LAYOUT */

#if defined(CONFIG_FUZ_ERASE_STALE_TLVS)

/* Called by mcumgr in its own thread before each upload chunk is written. */
static enum mgmt_cb_return upload_chunk(uint32_t event, enum mgmt_cb_return prev_status,
					int32_t *rc, uint16_t *group, bool *abort_more, void *data,
					size_t data_size)
{
	const struct img_mgmt_upload_check *check = data;
	const struct flash_area *fa;
	int err;

	ARG_UNUSED(event);
	ARG_UNUSED(prev_status);
	ARG_UNUSED(rc);
	ARG_UNUSED(group);
	ARG_UNUSED(abort_more);
	ARG_UNUSED(data_size);

	/* Offset 0: a new upload. */
	if (check->req->off != 0 || check->action->area_id != FUZ_SLOT1_ID) {
		return MGMT_CB_OK;
	}

	if (flash_area_open(FUZ_SLOT1_ID, &fa) != 0) {
		LOG_ERR("Could not open slot 1 to erase its old TLVs");
		return MGMT_CB_OK;
	}

	err = fuz_erase_stale_tlvs(fa, (off_t)boot_get_image_start_offset(FUZ_SLOT1_ID),
				   check->req->img_data.value, check->req->img_data.len,
				   check->action->size);

	flash_area_close(fa);

	/*
	 * -ENOENT: not an MCUboot image, or one that does not fit; MCUboot refuses it anyway. On an
	 * erase error the upload goes on as without this option: MCUboot still checks the image.
	 */
	if (err != 0 && err != -ENOENT) {
		LOG_ERR("Could not erase slot 1 where the new TLVs go: %d", err);
	}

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

#endif /* CONFIG_FUZ_ERASE_STALE_TLVS */
