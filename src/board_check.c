/* SPDX-License-Identifier: MIT */
/**
 * @file
 * @brief The board check: an uploaded image for another board, or without a board target, has its
 * header's sector erased, so that it cannot be tested.
 */
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/types.h>

#include <zephyr/logging/log.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/sys/util.h>

#if defined(CONFIG_FUZ_BOARD_CHECK)
#include <zephyr/dfu/mcuboot.h>
#include <zephyr/init.h>
/* With CONFIG_MCUMGR_GRP_IMG, also img_mgmt_callbacks.h, which cannot be included on its own. */
#include <zephyr/mgmt/mcumgr/mgmt/callbacks.h>
#include <zephyr/mgmt/mcumgr/mgmt/mgmt.h>
#include <zephyr/toolchain.h>
#endif

#include "fuz_internal.h"

LOG_MODULE_DECLARE(fuz, CONFIG_FUZ_LOG_LEVEL);

/* Room for this board's target and one more character, and for a longer one in the log. */
#define BOARD_BUF_SIZE MAX(sizeof(CONFIG_BOARD_TARGET) + 1U, 64U)

/* Erase the sector that starts at start, where the image's header is. */
static int erase_header_sector(const struct flash_area *fa, off_t start)
{
	/* The header is in the first sector or, with swap using offset, the second. */
	struct flash_sector sectors[2];
	uint32_t count = ARRAY_SIZE(sectors);
	int rc;

	/*
	 * -ENOMEM: the slot has more sectors than asked for, and the first ones are filled in, as
	 * Zephyr's boot_get_image_start_offset() reads them.
	 */
	rc = flash_area_sectors(fa, &count, sectors);
	if (rc != 0 && rc != -ENOMEM) {
		return rc;
	}

	for (uint32_t i = 0; i < count; i++) {
		if (sectors[i].fs_off == start) {
			return flash_area_erase(fa, start, sectors[i].fs_size);
		}
	}

	return -EINVAL;
}

int fuz_check_secondary_board(const struct flash_area *fa, off_t start)
{
	char board[BOARD_BUF_SIZE];
	off_t value_off;
	uint16_t len;
	bool has_board;
	int rc;

	/* Find where the board target TLV's value is stored, and its length. */
	rc = fuz_find_protected_tlv(fa, start, CONFIG_FUZ_BOARD_TLV, &value_off, &len);
	if (rc != 0 && rc != -ENODATA) {
		return rc;
	}

	has_board = (rc == 0);
	if (has_board) {
		/* Read the image's board target. */
		size_t n = MIN((size_t)len, sizeof(board) - 1U);

		rc = flash_area_read(fa, value_off, board, n);
		if (rc != 0) {
			return rc;
		}
		board[n] = '\0';

		/*
		 * Check that the image's board target is the same as this firmware's
		 * CONFIG_BOARD_TARGET.
		 */
		if (len == strlen(CONFIG_BOARD_TARGET) &&
		    memcmp(board, CONFIG_BOARD_TARGET, len) == 0) {
			return 0;
		}
	}

	/*
	 * If the image is for another board, or has no board target, erase its header so that
	 * mcumgr and MCUboot no longer see an image in slot 1.
	 */
	rc = erase_header_sector(fa, start);
	if (rc != 0) {
		LOG_ERR("Could not erase the image in slot 1: %d", rc);
		return rc;
	}

	if (has_board) {
		LOG_WRN("Image in slot 1 is for %s, not %s: erased", board, CONFIG_BOARD_TARGET);
	} else {
		LOG_WRN("Image in slot 1 has no board target: erased");
	}

	return 1;
}

#if defined(CONFIG_FUZ_BOARD_CHECK)

/* Called by mcumgr in its own thread when a whole image has been uploaded to slot 1. */
static enum mgmt_cb_return upload_done(uint32_t event, enum mgmt_cb_return prev_status, int32_t *rc,
				       uint16_t *group, bool *abort_more, void *data,
				       size_t data_size)
{
	const struct flash_area *fa;

	ARG_UNUSED(event);
	ARG_UNUSED(prev_status);
	ARG_UNUSED(rc);
	ARG_UNUSED(group);
	ARG_UNUSED(abort_more);
	ARG_UNUSED(data);
	ARG_UNUSED(data_size);

	if (flash_area_open(FUZ_SLOT1_ID, &fa) != 0) {
		LOG_ERR("Could not open slot 1 for the board check");
		return MGMT_CB_OK;
	}

	/* Check the board target of the uploaded image, and erase its header if it is wrong. */
	(void)fuz_check_secondary_board(fa, (off_t)boot_get_image_start_offset(FUZ_SLOT1_ID));

	flash_area_close(fa);

	/*
	 * mcumgr ignores the return value. It sends the response to the last chunk after this
	 * returns.
	 */
	return MGMT_CB_OK;
}

static struct mgmt_callback upload_callback = {
	.callback = upload_done,
	.event_id = MGMT_EVT_OP_IMG_MGMT_DFU_PENDING,
};

static int fuz_board_check_init(void)
{
	mgmt_callback_register(&upload_callback);

	return 0;
}

SYS_INIT(fuz_board_check_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);

#endif /* CONFIG_FUZ_BOARD_CHECK */
