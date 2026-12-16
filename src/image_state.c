/* SPDX-License-Identifier: MIT */
/**
 * @file
 * @brief The client's image state writes (SMP image test and image confirm) are rejected: with
 * CONFIG_FUZ_CONFIRM_BY_PRODUCT until the product has confirmed the running image, and with
 * CONFIG_FUZ_REFUSE_DOWNGRADE while slot 1 holds an image older than the confirmed running one.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/init.h>
#include <zephyr/logging/log.h>
#include <zephyr/mgmt/mcumgr/grp/img_mgmt/img_mgmt.h>
#include <zephyr/mgmt/mcumgr/mgmt/callbacks.h>
#include <zephyr/mgmt/mcumgr/mgmt/mgmt.h>
#include <zephyr/mgmt/mcumgr/mgmt/mgmt_defines.h>
#include <zephyr/sys/util.h>
#include <zephyr/toolchain.h>

#include "fuz/fuz.h"
#include "fuz_internal.h"

LOG_MODULE_DECLARE(fuz, CONFIG_FUZ_LOG_LEVEL);

#if defined(CONFIG_FUZ_REFUSE_DOWNGRADE)
/*
 * Whether an image state write could install an older image: the running image is confirmed and
 * slot 1 holds an older one where mcumgr looks for it. While the running image is on trial, slot 1
 * holds the image MCUboot goes back to, so nothing is refused then. With swap using offset, the
 * previous image after a confirmed swap is where mcumgr does not look, so it cannot be marked for
 * test and nothing is refused either.
 */
static bool secondary_is_downgrade(void)
{
	struct mcuboot_img_sem_ver version;

	if (!fuz_is_confirmed() || fuz_get_mcumgr_secondary_version(&version) != 0) {
		return false;
	}

	return fuz_is_downgrade(&version);
}
#endif /* CONFIG_FUZ_REFUSE_DOWNGRADE */

/* Called by mcumgr in its own thread before each SMP command; an error stops the command. */
static enum mgmt_cb_return smp_command_received(uint32_t event, enum mgmt_cb_return prev_status,
						int32_t *rc, uint16_t *group, bool *abort_more,
						void *data, size_t data_size)
{
	const struct mgmt_evt_op_cmd_arg *cmd = data;

	ARG_UNUSED(event);
	ARG_UNUSED(group);
	ARG_UNUSED(abort_more);

	if ((prev_status != MGMT_CB_OK) || (data_size != sizeof(*cmd))) {
		return MGMT_CB_OK;
	}

	if ((cmd->group != MGMT_GROUP_ID_IMAGE) || (cmd->id != IMG_MGMT_ID_STATE) ||
	    (cmd->op != MGMT_OP_WRITE)) {
		return MGMT_CB_OK;
	}

	/*
	 * From here on, the command is an image test or an image confirm; the hook does not say
	 * which, nor which image it names.
	 */

#if defined(CONFIG_FUZ_CONFIRM_BY_PRODUCT)
	if (!fuz_is_confirmed()) {
		LOG_WRN("Image state write rejected: the product has not confirmed the "
			"running image");
		*rc = MGMT_ERR_EACCESSDENIED;
		return MGMT_CB_ERROR_RC;
	}
#endif

#if defined(CONFIG_FUZ_REFUSE_DOWNGRADE)
	/* Any write is refused, a confirm of the running image too. */
	if (secondary_is_downgrade()) {
		LOG_WRN("Image state write rejected: slot 1 holds an image older than the "
			"running one");
		*rc = MGMT_ERR_EACCESSDENIED;
		return MGMT_CB_ERROR_RC;
	}
#endif

	return MGMT_CB_OK;
}

static struct mgmt_callback smp_command_callback = {
	.callback = smp_command_received,
	.event_id = MGMT_EVT_OP_CMD_RECV,
};

static int fuz_image_state_init(void)
{
	mgmt_callback_register(&smp_command_callback);

	return 0;
}

SYS_INIT(fuz_image_state_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);
