/* SPDX-License-Identifier: MIT */
/**
 * @file
 * @brief Ztest: the board check: an image in slot 1 for another board, or without a board target,
 * has its header's sector erased.
 */
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/types.h>

#include <zephyr/storage/flash_map.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>
#include <zephyr/toolchain.h>
#include <zephyr/ztest.h>

#include <bootutil/image.h>

#include "fakes.h"
#include "fuz_internal.h"

/* Slot 1 as the flash map fakes give it: four sectors, erased (0xff) before every test. */
#define SECTOR_SIZE 512U
#define SECTORS     4U
#define SLOT1_SIZE  (SECTORS * SECTOR_SIZE)
static uint8_t slot1[SLOT1_SIZE];
static const struct flash_area slot1_area = {.fa_size = SLOT1_SIZE};

/* An image as the tests write it: a header, CODE_SIZE bytes of code, then the TLV areas. */
#define CODE_SIZE 100U

/* A TLV of another vendor's type, which the check must step over. */
#define OTHER_TLV 0x00a1U

static int read_slot1(const struct flash_area *fa, off_t off, void *dst, size_t len)
{
	ARG_UNUSED(fa);

	if (off < 0 || (size_t)off + len > SLOT1_SIZE) {
		return -EINVAL;
	}

	memcpy(dst, &slot1[off], len);
	return 0;
}

static int erase_slot1(const struct flash_area *fa, off_t off, size_t len)
{
	ARG_UNUSED(fa);

	if (off < 0 || (size_t)off + len > SLOT1_SIZE) {
		return -EINVAL;
	}

	memset(&slot1[off], 0xff, len);
	return 0;
}

/* As Zephyr's: the first *count sectors, and -ENOMEM if the slot has more. */
static int slot1_sectors(const struct flash_area *fa, uint32_t *count, struct flash_sector *sectors)
{
	ARG_UNUSED(fa);

	for (uint32_t i = 0; i < MIN(*count, SECTORS); i++) {
		sectors[i].fs_off = i * SECTOR_SIZE;
		sectors[i].fs_size = SECTOR_SIZE;
	}

	if (*count < SECTORS) {
		return -ENOMEM;
	}

	*count = SECTORS;
	return 0;
}

/* Write a TLV of the given type and value at off; return the offset after it. */
static size_t put_tlv(size_t off, uint16_t type, const void *value, size_t len)
{
	sys_put_le16(type, &slot1[off]);
	sys_put_le16((uint16_t)len, &slot1[off + 2]);
	memcpy(&slot1[off + 4], value, len);

	return off + 4U + len;
}

/* Write a TLV area's header at off for the TLVs that end at end. */
static void put_area_header(size_t off, uint16_t magic, size_t end)
{
	sys_put_le16(magic, &slot1[off]);
	sys_put_le16((uint16_t)(end - off), &slot1[off + 2]);
}

/*
 * Write a complete image at off: a header, the code, a protected TLV area with another vendor's TLV
 * and, if board is not NULL, the board target, then the TLV area with one SHA-256.
 */
static void put_image(size_t off, const char *board)
{
	static const uint8_t other[] = {1, 2, 3};
	uint8_t sha[32];
	size_t prot = off + IMAGE_HEADER_SIZE + CODE_SIZE;
	size_t tlv;
	size_t end;

	tlv = put_tlv(prot + 4U, OTHER_TLV, other, sizeof(other));
	if (board != NULL) {
		tlv = put_tlv(tlv, CONFIG_FUZ_BOARD_TLV, board, strlen(board));
	}
	put_area_header(prot, IMAGE_TLV_PROT_INFO_MAGIC, tlv);

	memset(sha, 0xab, sizeof(sha));
	end = put_tlv(tlv + 4U, IMAGE_TLV_SHA256, sha, sizeof(sha));
	put_area_header(tlv, IMAGE_TLV_INFO_MAGIC, end);

	sys_put_le32(IMAGE_MAGIC, &slot1[off]);
	sys_put_le16(IMAGE_HEADER_SIZE, &slot1[off + 8]);
	sys_put_le16((uint16_t)(tlv - prot), &slot1[off + 10]);
	sys_put_le32(CODE_SIZE, &slot1[off + 12]);
	memset(&slot1[off + IMAGE_HEADER_SIZE], 0, CODE_SIZE);
}

static bool sector_is_erased(size_t sector)
{
	for (size_t i = sector * SECTOR_SIZE; i < (sector + 1U) * SECTOR_SIZE; i++) {
		if (slot1[i] != 0xff) {
			return false;
		}
	}

	return true;
}

static void board_before(void *fixture)
{
	ARG_UNUSED(fixture);

	memset(slot1, 0xff, sizeof(slot1));
	flash_area_read_fake.custom_fake = read_slot1;
	flash_area_erase_fake.custom_fake = erase_slot1;
	flash_area_sectors_fake.custom_fake = slot1_sectors;
}

ZTEST_SUITE(fuz_board, NULL, NULL, board_before, NULL, NULL);

ZTEST(fuz_board, test_keeps_an_image_for_this_board)
{
	put_image(0, CONFIG_BOARD_TARGET);

	zassert_equal(fuz_check_secondary_board(&slot1_area, 0), 0);
	zassert_equal(flash_area_erase_fake.call_count, 0, "nothing erased");
}

ZTEST(fuz_board, test_erases_an_image_for_another_board)
{
	put_image(0, "other_board/other_soc");

	zassert_equal(fuz_check_secondary_board(&slot1_area, 0), 1);
	zassert_equal(flash_area_erase_fake.call_count, 1);
	zassert_equal(flash_area_erase_fake.arg1_val, 0, "the sector with the header");
	zassert_equal(flash_area_erase_fake.arg2_val, SECTOR_SIZE, "one sector");
	zassert_true(sector_is_erased(0));
}

ZTEST(fuz_board, test_erases_an_image_without_a_board_target)
{
	put_image(0, NULL);

	zassert_equal(fuz_check_secondary_board(&slot1_area, 0), 1);
	zassert_true(sector_is_erased(0));
}

ZTEST(fuz_board, test_erases_an_image_without_a_protected_tlv_area)
{
	put_image(0, CONFIG_BOARD_TARGET);
	/* No protected area: the header says so, and the hash area follows the code directly. */
	sys_put_le16(0U, &slot1[10]);

	zassert_equal(fuz_check_secondary_board(&slot1_area, 0), 1);
}

ZTEST(fuz_board, test_erases_an_image_whose_code_size_is_past_the_slot)
{
	/*
	 * A broken header: the code would end far past the slot, so there is no protected TLV area
	 * and no board target. On a 32-bit target the TLV offset must not wrap around to a negative
	 * one, which the flash read refuses with -EINVAL, so that the image is erased.
	 */
	put_image(0, CONFIG_BOARD_TARGET);
	sys_put_le32(0xfffff000U, &slot1[12]);

	zassert_equal(fuz_check_secondary_board(&slot1_area, 0), 1);
	zassert_true(sector_is_erased(0));
}

ZTEST(fuz_board, test_board_target_outside_the_protected_area_does_not_count)
{
	size_t prot = IMAGE_HEADER_SIZE + CODE_SIZE;
	size_t end;

	/* The board target in the unprotected area, which the hash and signature do not cover. */
	put_image(0, NULL);
	end = put_tlv(prot + 4U, IMAGE_TLV_SHA256, &slot1[0], 32);
	end = put_tlv(end, CONFIG_FUZ_BOARD_TLV, CONFIG_BOARD_TARGET, strlen(CONFIG_BOARD_TARGET));
	put_area_header(prot, IMAGE_TLV_INFO_MAGIC, end);
	sys_put_le16(0U, &slot1[10]);

	zassert_equal(fuz_check_secondary_board(&slot1_area, 0), 1);
}

ZTEST(fuz_board, test_whole_board_target_must_match)
{
	char longer[sizeof(CONFIG_BOARD_TARGET) + 1];
	char shorter[sizeof(CONFIG_BOARD_TARGET) - 1];

	/* The board target and one more character, and the board target without its last. */
	strcpy(longer, CONFIG_BOARD_TARGET);
	strcat(longer, "x");
	memcpy(shorter, CONFIG_BOARD_TARGET, sizeof(shorter) - 1);
	shorter[sizeof(shorter) - 1] = '\0';

	put_image(0, longer);
	zassert_equal(fuz_check_secondary_board(&slot1_area, 0), 1, "longer");

	put_image(0, shorter);
	zassert_equal(fuz_check_secondary_board(&slot1_area, 0), 1, "shorter");
}

ZTEST(fuz_board, test_erases_the_second_sector_when_the_image_starts_there)
{
	/* Swap using offset: the new image one sector in, the previous one at the start. */
	put_image(0, CONFIG_BOARD_TARGET);
	put_image(SECTOR_SIZE, "other_board/other_soc");

	zassert_equal(fuz_check_secondary_board(&slot1_area, SECTOR_SIZE), 1);
	zassert_equal(flash_area_erase_fake.arg1_val, SECTOR_SIZE);
	zassert_equal(flash_area_erase_fake.arg2_val, SECTOR_SIZE);
	zassert_true(sector_is_erased(1));
	zassert_false(sector_is_erased(0), "the previous image is left");
}

ZTEST(fuz_board, test_leaves_an_empty_slot_alone)
{
	zassert_equal(fuz_check_secondary_board(&slot1_area, 0), -ENOENT);
	zassert_equal(flash_area_erase_fake.call_count, 0);
}

ZTEST(fuz_board, test_passes_on_an_erase_error)
{
	put_image(0, "other_board/other_soc");
	flash_area_erase_fake.custom_fake = NULL;
	flash_area_erase_fake.return_val = -EIO;

	zassert_equal(fuz_check_secondary_board(&slot1_area, 0), -EIO);
}

/* Images signed by imgtool when the tests are built (CMakeLists.txt), in imgtool's own format. */
static const uint8_t signed_this_board[] = {
#include "signed_this_board.inc"
};

static const uint8_t signed_other_board[] = {
#include "signed_other_board.inc"
};

static const uint8_t signed_no_board[] = {
#include "signed_no_board.inc"
};

/* Copy an image signed by imgtool into slot 1 at off. */
static void put_signed_image(size_t off, const uint8_t *image, size_t len)
{
	zassert_true(off + len <= SLOT1_SIZE, "the signed image fits in slot 1");
	memcpy(&slot1[off], image, len);
}

ZTEST(fuz_board, test_keeps_an_imgtool_image_for_this_board)
{
	put_signed_image(0, signed_this_board, sizeof(signed_this_board));

	zassert_equal(fuz_check_secondary_board(&slot1_area, 0), 0);
	zassert_equal(flash_area_erase_fake.call_count, 0, "nothing erased");
}

ZTEST(fuz_board, test_erases_an_imgtool_image_for_another_board)
{
	put_signed_image(SECTOR_SIZE, signed_other_board, sizeof(signed_other_board));

	zassert_equal(fuz_check_secondary_board(&slot1_area, SECTOR_SIZE), 1);
	zassert_true(sector_is_erased(1));
}

ZTEST(fuz_board, test_erases_an_imgtool_image_without_a_board_target)
{
	put_signed_image(0, signed_no_board, sizeof(signed_no_board));

	zassert_equal(fuz_check_secondary_board(&slot1_area, 0), 1);
	zassert_true(sector_is_erased(0));
}
