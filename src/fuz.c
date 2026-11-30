/**
 * @file The fuz module's implementation.
 */
#include <errno.h>
#include <stdbool.h>

#include <zephyr/dfu/mcuboot.h>
#include <zephyr/init.h>
#include <zephyr/logging/log.h>
#include <zephyr/logging/log_ctrl.h>
#include <zephyr/sys/reboot.h>
#include <zephyr/sys/util.h>
#include <zephyr/toolchain.h>

#include "fuz/fuz.h"

LOG_MODULE_REGISTER(fuz, CONFIG_FUZ_LOG_LEVEL);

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

int fuz_receive_smp_frame(const uint8_t *data, size_t len)
{
	/* Not implemented yet: SMP transport. */
	ARG_UNUSED(data);
	ARG_UNUSED(len);

	return -ENOTSUP;
}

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

	/*
	 * Not implemented yet: stopping the CONFIG_FUZ_CONFIRM_TIMEOUT_MS time limit. Only after a
	 * successful write, so that MCUboot still goes back if the write failed.
	 */
	return 0;
}

int fuz_revert(void)
{
	int swap_type;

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
	default:
		LOG_ERR("Cannot revert: could not read MCUboot's swap state: %d", swap_type);
		return -EIO;
	}

	LOG_INF("Restarting without confirming, MCUboot starts the image in slot 1");
	/* Deferred logging would lose the line above at the restart: write it out now. */
	LOG_PANIC();

	/* Never returns (FUNC_NORETURN): the board restarts, or hangs if it cannot. */
	sys_reboot(SYS_REBOOT_WARM);
}

int fuz_get_running_version(struct mcuboot_img_sem_ver *version)
{
	struct mcuboot_img_header header;
	int rc;

	if (version == NULL) {
		return -EINVAL;
	}

	rc = boot_read_bank_header(boot_fetch_active_slot(), &header, sizeof(header));
	if (rc != 0) {
		LOG_ERR("Could not read the running image's header: %d", rc);
		return rc;
	}

	*version = header.h.v1.sem_ver;

	return 0;
}

int fuz_get_secondary_version(struct mcuboot_img_sem_ver *version)
{
	/* Not implemented yet: read the image header in slot 1, one sector in or at its start. */
	ARG_UNUSED(version);

	return -ENOTSUP;
}

int fuz_is_secondary_pending(void)
{
	int swap_type = mcuboot_swap_type();

	switch (swap_type) {
	case BOOT_SWAP_TYPE_TEST:
	case BOOT_SWAP_TYPE_PERM:
		return 1;
	case BOOT_SWAP_TYPE_NONE:
	/*
	 * The previous image comes back, nothing new waits: smpmgr image state-read does not
	 * show slot 1 as pending either.
	 */
	case BOOT_SWAP_TYPE_REVERT:
		return 0;
	default:
		/* BOOT_SWAP_TYPE_PANIC (0xff, not an errno): a trailer could not be read. */
		LOG_ERR("Could not read MCUboot's swap state: %d", swap_type);
		return -EIO;
	}
}
