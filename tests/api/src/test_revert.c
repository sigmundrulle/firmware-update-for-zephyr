/* SPDX-License-Identifier: MIT */
/**
 * @file
 * @brief Ztest: fuz_revert() in each confirm mode (the variants in testcase.yaml); it is allowed in
 * every mode.
 */
#include <errno.h>
#include <setjmp.h>
#include <stdbool.h>
#include <stddef.h>

#include <zephyr/dfu/mcuboot.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/sys/reboot.h>
#include <zephyr/ztest.h>

#include <bootutil/bootutil_public.h>

#include "fakes.h"
#include "fuz/fuz.h"

ZTEST_SUITE(fuz_revert, NULL, NULL, NULL, NULL, NULL);

/* Expects a restart, without anything written, when MCUboot reports swap_type. */
static void expect_restart(int swap_type)
{
	boot_is_img_confirmed_fake.return_val = false;
	mcuboot_swap_type_fake.return_val = swap_type;

	/* The sys_reboot() fake jumps back here, with setjmp() returning 1. */
	if (setjmp(sys_reboot_jump) == 0) {
		(void)fuz_revert();
		zassert_unreachable("fuz_revert() returned instead of restarting");
	}

	zassert_equal(sys_reboot_fake.call_count, 1, "restarted once");
	zassert_equal(sys_reboot_fake.arg0_val, SYS_REBOOT_WARM);
	zassert_equal(boot_write_img_confirmed_fake.call_count, 0, "nothing written");
}

/*
 * Expects err and no restart when MCUboot reports swap_type. setjmp() here too: a wrong restart
 * must fail the test, not jump to an earlier test's setjmp().
 */
static void expect_no_restart(int swap_type, int err)
{
	boot_is_img_confirmed_fake.return_val = false;
	mcuboot_swap_type_fake.return_val = swap_type;

	if (setjmp(sys_reboot_jump) == 0) {
		zassert_equal(fuz_revert(), err);
	}

	zassert_equal(sys_reboot_fake.call_count, 0, "no restart");
}

ZTEST(fuz_revert, test_restarts_without_confirming)
{
	expect_restart(BOOT_SWAP_TYPE_REVERT);
}

ZTEST(fuz_revert, test_restarts_when_slot_1_is_marked_for_test)
{
	expect_restart(BOOT_SWAP_TYPE_TEST);
}

ZTEST(fuz_revert, test_restarts_when_slot_1_is_marked_permanent)
{
	expect_restart(BOOT_SWAP_TYPE_PERM);
}

ZTEST(fuz_revert, test_nothing_to_go_back_to)
{
	expect_no_restart(BOOT_SWAP_TYPE_NONE, -ENOENT);
}

ZTEST(fuz_revert, test_no_image_in_slot_1)
{
	/* What boot_read_bank_header() returns for a header without MCUboot's magic. */
	boot_read_bank_header_fake.return_val = -EIO;

	expect_no_restart(BOOT_SWAP_TYPE_REVERT, -ENOENT);
	zassert_equal(boot_read_bank_header_fake.call_count, 1);
	zassert_equal(boot_read_bank_header_fake.arg0_val, PARTITION_ID(slot1_partition));
}

ZTEST(fuz_revert, test_invalid_image)
{
	expect_no_restart(BOOT_SWAP_TYPE_FAIL, -EIO);
}

ZTEST(fuz_revert, test_unreadable_swap_state)
{
	expect_no_restart(BOOT_SWAP_TYPE_PANIC, -EIO);
}

ZTEST(fuz_revert, test_unknown_swap_type)
{
	/* Zephyr documents a negative errno too. */
	expect_no_restart(-EINVAL, -EIO);
}

ZTEST(fuz_revert, test_already_confirmed)
{
	boot_is_img_confirmed_fake.return_val = true;

	zassert_equal(fuz_revert(), -EALREADY);
	zassert_equal(sys_reboot_fake.call_count, 0, "no restart");
}
