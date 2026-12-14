/* SPDX-License-Identifier: MIT */
/**
 * @file
 * @brief With CONFIG_FUZ_CONFIRM_BY_PRODUCT, the client's image state writes (SMP image test and
 * image confirm) are rejected until the product has confirmed the running image.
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

LOG_MODULE_DECLARE(fuz, CONFIG_FUZ_LOG_LEVEL);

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

	if (fuz_is_confirmed()) {
		return MGMT_CB_OK;
	}

	LOG_WRN("Image state write rejected: the product has not confirmed the running image");
	*rc = MGMT_ERR_EACCESSDENIED;

	return MGMT_CB_ERROR_RC;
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
