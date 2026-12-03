/**
 * @file Setup, confirming and reverting the running image.
 */
#include <errno.h>
#include <stdbool.h>

#include <zephyr/dfu/mcuboot.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/logging/log_ctrl.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/sys/reboot.h>
#include <zephyr/sys/util.h>
#include <zephyr/toolchain.h>

#include <bootutil/bootutil_public.h>

#include "fuz/fuz.h"
#include "fuz_internal.h"

LOG_MODULE_REGISTER(fuz, CONFIG_FUZ_LOG_LEVEL);

/* CONFIG_FUZ_CONFIRM_TIMEOUT_MS does not exist with CONFIG_FUZ_CONFIRM_AT_BOOT. */
#if defined(CONFIG_FUZ_CONFIRM_TIMEOUT_MS) && (CONFIG_FUZ_CONFIRM_TIMEOUT_MS > 0)
#define FUZ_HAS_CONFIRM_TIMEOUT 1
#endif

/* The client must not confirm slot 1 before it has run (see docs/decisions.md and Kconfig). */
BUILD_ASSERT(
	!IS_ENABLED(CONFIG_MCUMGR_GRP_IMG_ALLOW_CONFIRM_NON_ACTIVE_SLOT),
	"fuz: CONFIG_MCUMGR_GRP_IMG_ALLOW_CONFIRM_NON_ACTIVE_SLOT must be n, so that the client "
	"cannot confirm an update before it has run");

/* The product's write function and its pointer, from fuz_init(); NULL until then. */
static fuz_write_fn fuz_write;
static void *fuz_user;

int fuz_init(fuz_write_fn write, void *user)
{
	if (write == NULL) {
		return -EINVAL;
	}

	if (fuz_write != NULL) {
		return -EALREADY;
	}

	/* fuz_write last: it tells whether fuz_init() has been called. */
	fuz_user = user;
	fuz_write = write;

	return 0;
}

bool fuz_is_initialized(void)
{
	return fuz_write != NULL;
}

int fuz_write_out(const uint8_t *data, size_t len)
{
	if (!fuz_is_initialized()) {
		return -EPERM;
	}

	return fuz_write(data, len, fuz_user);
}

#if !defined(CONFIG_FUZ_SMP)

/* With CONFIG_FUZ_SMP, smp.c has the real one. */
int fuz_receive_smp_frame(const uint8_t *data, size_t len)
{
	ARG_UNUSED(data);
	ARG_UNUSED(len);

	return -ENOTSUP;
}

#endif /* !CONFIG_FUZ_SMP */

bool fuz_is_restart_requested(void)
{
	/* Not implemented yet: nothing receives SMP, so no client can request a restart. */
	return false;
}

int fuz_set_ready_for_restart(void)
{
	/* Not implemented yet: no restart can have been requested. */
	return -ENOENT;
}

bool fuz_is_confirmed(void)
{
	return boot_is_img_confirmed();
}

/* Returns 0, -EALREADY, or -EIO if the confirmation could not be written. */
static int confirm_running_image(void)
{
	int rc;

	if (fuz_is_confirmed()) {
		return -EALREADY;
	}

	rc = boot_write_img_confirmed();
	if (rc != 0) {
		/*
		 * Not passed on: Zephyr documents a negative errno, but it can be one of MCUboot's
		 * own codes, which are positive (BOOT_EFLASH is 1), or -1, the same as -EPERM.
		 */
		LOG_ERR("Could not confirm the running image: %d", rc);
		return -EIO;
	}

	LOG_INF("Running image confirmed");

	return 0;
}

#if defined(CONFIG_FUZ_CONFIRM_AT_BOOT)

static int fuz_confirm_at_boot(void)
{
	int rc = confirm_running_image();

	return (rc == -EALREADY) ? 0 : rc;
}

SYS_INIT(fuz_confirm_at_boot, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);

#endif /* CONFIG_FUZ_CONFIRM_AT_BOOT */

#if defined(FUZ_HAS_CONFIRM_TIMEOUT)

static void fuz_confirm_timeout_expired(struct k_work *work)
{
	ARG_UNUSED(work);

	/* The product or the client confirmed in time. */
	if (fuz_is_confirmed()) {
		return;
	}

	LOG_WRN("Running image not confirmed within %d ms", CONFIG_FUZ_CONFIRM_TIMEOUT_MS);
	(void)fuz_revert();
}

static K_WORK_DELAYABLE_DEFINE(fuz_confirm_timeout, fuz_confirm_timeout_expired);

static int fuz_start_confirm_timeout(void)
{
	if (fuz_is_confirmed()) {
		return 0;
	}

	(void)k_work_schedule(&fuz_confirm_timeout, K_MSEC(CONFIG_FUZ_CONFIRM_TIMEOUT_MS));
	LOG_INF("Running image not confirmed: restarting in %d ms unless it is",
		CONFIG_FUZ_CONFIRM_TIMEOUT_MS);

	return 0;
}

SYS_INIT(fuz_start_confirm_timeout, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);

#endif /* FUZ_HAS_CONFIRM_TIMEOUT */

int fuz_confirm(void)
{
	int rc;

	if (IS_ENABLED(CONFIG_FUZ_CONFIRM_BY_CLIENT)) {
		return -EPERM;
	}

	/*
	 * With CONFIG_FUZ_CONFIRM_AT_BOOT, fuz_confirm_at_boot() has confirmed already, so this
	 * returns -EALREADY; if that write failed, this tries again.
	 */
	rc = confirm_running_image();
	if (rc != 0) {
		return rc;
	}

#if defined(FUZ_HAS_CONFIRM_TIMEOUT)
	/* Only after a successful write, so that MCUboot still goes back if the write failed. */
	(void)k_work_cancel_delayable(&fuz_confirm_timeout);
#endif

	return 0;
}

int fuz_revert(void)
{
	struct mcuboot_img_header header;
	int swap_type;
	int rc;

	if (fuz_is_confirmed()) {
		return -EALREADY;
	}

	/*
	 * Not confirmed is not enough: an image flashed with imgtool's --pad, or a trailer that
	 * could not be read, is not confirmed either, and a restart would start the same image
	 * again.
	 */
	swap_type = mcuboot_swap_type();

	switch (swap_type) {
	case BOOT_SWAP_TYPE_REVERT:
	/* The client has marked the image in slot 1, so MCUboot starts that one instead. */
	case BOOT_SWAP_TYPE_TEST:
	case BOOT_SWAP_TYPE_PERM:
		break;
	case BOOT_SWAP_TYPE_NONE:
		LOG_ERR("Cannot revert: MCUboot has no image to go back to");
		return -ENOENT;
	case BOOT_SWAP_TYPE_FAIL:
		LOG_ERR("Cannot revert: MCUboot says that the image to start is not valid");
		return -EIO;
	case BOOT_SWAP_TYPE_PANIC:
	default:
		LOG_ERR("Cannot revert: could not read MCUboot's swap state: %d", swap_type);
		return -EIO;
	}

	/*
	 * The swap type comes from the trailers and says nothing about the image. If slot 1 has
	 * been erased, MCUboot would start this image again, still not confirmed. The header is
	 * enough: MCUboot erases an image that it finds broken, so there is at most one restart too
	 * many.
	 */
	rc = boot_read_bank_header(FUZ_SLOT1_ID, &header, sizeof(header));
	if (rc != 0) {
		LOG_ERR("Cannot revert: no image header in slot 1: %d", rc);
		return -ENOENT;
	}

	LOG_INF("Restarting without confirming, MCUboot starts the image in slot 1");
	/* Deferred logging would lose the line above at the restart: write it out now. */
	LOG_PANIC();

	/* Never returns (FUNC_NORETURN): the board restarts, or hangs if it cannot. */
	sys_reboot(SYS_REBOOT_WARM);
}
