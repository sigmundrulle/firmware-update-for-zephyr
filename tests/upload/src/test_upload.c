/**
 * @file
 * @brief Ztest: at the start of an upload, the sectors where the new image's TLVs go are erased, so
 * that a stopped upload over an earlier copy of the same image holds no image.
 *
 * On native_sim's simulated flash (4 KB sectors), through the real flash map. The hook on mcumgr's
 * upload needs mcumgr's image management, which needs MCUboot, so only fuz_erase_stale_tlvs() is
 * tested here, the way the hook calls it.
 */
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/types.h>

#include <zephyr/dfu/mcuboot.h>
#include <zephyr/drivers/flash.h>
#include <zephyr/fff.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>
#include <zephyr/toolchain.h>
#include <zephyr/ztest.h>

#include <bootutil/image.h>

#include "fuz_internal.h"

/* Zephyr's is built only with MCUboot. */
DEFINE_FFF_GLOBALS;
FAKE_VALUE_FUNC(bool, boot_is_img_confirmed);

/* native_sim's flash sector (erase-block-size in its devicetree). */
#define SECTOR 4096U

/* The largest image the tests write: four sectors. */
#define IMAGE_MAX (4U * SECTOR)

/* A TLV area with one SHA-256: its header and the TLV. */
#define TLVS_SIZE (4U + 4U + 32U)

static const struct flash_area *fa;
static uint8_t image[IMAGE_MAX];
static uint8_t readback[IMAGE_MAX];

/* Build an image in image[] with code_size bytes of code; return its size. */
static size_t make_image(size_t code_size, uint8_t fill)
{
	size_t tlvs = IMAGE_HEADER_SIZE + code_size;

	zassert_true(tlvs + TLVS_SIZE <= IMAGE_MAX);
	memset(image, 0, sizeof(image));

	sys_put_le32(IMAGE_MAGIC, &image[0]);
	sys_put_le16(IMAGE_HEADER_SIZE, &image[8]);
	sys_put_le32((uint32_t)code_size, &image[12]);
	image[20] = 2U; /* version 2.0.0+0 */
	memset(&image[IMAGE_HEADER_SIZE], fill, code_size);

	sys_put_le16(IMAGE_TLV_INFO_MAGIC, &image[tlvs]);
	sys_put_le16(TLVS_SIZE, &image[tlvs + 2]);
	sys_put_le16(IMAGE_TLV_SHA256, &image[tlvs + 4]);
	sys_put_le16(32U, &image[tlvs + 6]);
	memset(&image[tlvs + 8], 0xab, 32);

	return tlvs + TLVS_SIZE;
}

/*
 * Write the first len bytes of image[] to slot 1 as mcumgr does with
 * CONFIG_IMG_ERASE_PROGRESSIVELY: each sector is erased just before it is first written, and
 * nothing past the last one.
 */
static void upload(size_t len)
{
	size_t erased = ROUND_UP(len, SECTOR);

	zassert_ok(flash_area_erase(fa, 0, erased));
	zassert_ok(flash_area_write(fa, 0, image, len));
}

/* What the hook does at the first chunk: the first chunk's bytes and the image's size. */
static int start_upload(size_t size)
{
	return fuz_erase_stale_tlvs(fa, 0, image, MIN(size, 256U), size);
}

static bool erased(off_t off, size_t len)
{
	zassert_ok(flash_area_read(fa, off, readback, len));
	for (size_t i = 0; i < len; i++) {
		if (readback[i] != 0xff) {
			return false;
		}
	}

	return true;
}

static bool holds_image(void)
{
	struct mcuboot_img_sem_ver version;

	return fuz_read_secondary_version(fa, 0, &version) == 0;
}

static void *setup(void)
{
	zassert_ok(flash_area_open(PARTITION_ID(slot1_partition), &fa));

	return NULL;
}

static void before(void *fixture)
{
	ARG_UNUSED(fixture);

	/* The simulated flash is kept in a file between runs: start from an erased slot 1. */
	zassert_ok(flash_area_erase(fa, 0, IMAGE_MAX + SECTOR));
}

ZTEST_SUITE(fuz_upload_start, NULL, setup, before, NULL, NULL);

ZTEST(fuz_upload_start, test_stopped_upload_of_the_same_image_holds_no_image)
{
	/* TLVs in the third sector, the first half in the first two. */
	size_t size = make_image(9000U, 0x11);

	upload(size);
	zassert_true(holds_image(), "a whole upload is an image");

	/* The same image again, stopped halfway: its TLVs are where the earlier copy left them. */
	zassert_ok(start_upload(size));
	upload(size / 2U);

	zassert_false(holds_image(), "the earlier copy's TLVs must not make the half image whole");
}

ZTEST(fuz_upload_start, test_whole_upload_after_the_erase_is_an_image)
{
	size_t size = make_image(9000U, 0x11);

	upload(size);
	zassert_ok(start_upload(size));
	upload(size);

	zassert_true(holds_image());
}

ZTEST(fuz_upload_start, test_erases_only_the_sectors_of_the_tlvs)
{
	size_t size = make_image(9000U, 0x11);

	upload(size);
	zassert_ok(start_upload(size));

	zassert_false(erased(0, 2U * SECTOR), "the header and code sectors are left");
	zassert_true(erased(2U * SECTOR, SECTOR), "the sector with the TLVs is erased");
}

ZTEST(fuz_upload_start, test_tlvs_across_two_sectors_are_erased_in_both)
{
	/* TLVs from 8 bytes before the end of the third sector into the fourth. */
	size_t size = make_image(3U * SECTOR - 8U - IMAGE_HEADER_SIZE, 0x22);

	upload(size);
	zassert_ok(start_upload(size));

	zassert_false(erased(0, 2U * SECTOR), "the code sectors are left");
	zassert_true(erased(2U * SECTOR, 2U * SECTOR), "both sectors with TLVs are erased");
}

ZTEST(fuz_upload_start, test_not_an_image_erases_nothing)
{
	size_t size = make_image(9000U, 0x11);

	upload(size);
	sys_put_le32(0x12345678U, &image[0]); /* not MCUboot's magic */

	zassert_equal(start_upload(size), -ENOENT);
	zassert_false(erased(2U * SECTOR, SECTOR), "nothing erased");
}

ZTEST(fuz_upload_start, test_first_chunk_shorter_than_a_header_erases_nothing)
{
	size_t size = make_image(9000U, 0x11);

	upload(size);

	zassert_equal(fuz_erase_stale_tlvs(fa, 0, image, IMAGE_HEADER_SIZE - 1U, size), -ENOENT);
	zassert_false(erased(2U * SECTOR, SECTOR), "nothing erased");
}

ZTEST(fuz_upload_start, test_image_past_the_slot_erases_nothing)
{
	size_t size = make_image(9000U, 0x11);

	upload(size);

	zassert_equal(fuz_erase_stale_tlvs(fa, 0, image, 256U, (uint64_t)fa->fa_size + 1U),
		      -ENOENT);
	zassert_false(erased(2U * SECTOR, SECTOR), "nothing erased");
}

ZTEST(fuz_upload_start, test_code_size_past_the_image_erases_nothing)
{
	size_t size = make_image(9000U, 0x11);

	upload(size);
	/* A broken header: the code would end past the image's size, and far past the slot. */
	sys_put_le32(0xfffff000U, &image[12]);

	zassert_equal(start_upload(size), -ENOENT);
	zassert_false(erased(2U * SECTOR, SECTOR), "nothing erased");
}
