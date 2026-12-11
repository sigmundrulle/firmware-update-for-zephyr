/* SPDX-License-Identifier: MIT */
/**
 * @file
 * @brief The restart handshake: the client's SMP os reset waits until the product is ready.
 */
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>
#include <zephyr/toolchain.h>

#if defined(CONFIG_MCUMGR_GRP_OS_RESET_HOOK)
#include <zephyr/mgmt/mcumgr/mgmt/callbacks.h>
#include <zephyr/mgmt/mcumgr/mgmt/mgmt.h>
#endif

#include "fuz/fuz.h"

LOG_MODULE_DECLARE(fuz, CONFIG_FUZ_LOG_LEVEL);

/* 1 while the client's os reset waits for the product, otherwise 0. */
static atomic_t requested;

/* Given by the product when it is ready for the restart. */
static K_SEM_DEFINE(product_ready, 0, 1);

bool fuz_is_restart_requested(void)
{
	return atomic_get(&requested) == 1;
}

int fuz_set_ready_for_restart(void)
{
	if (!atomic_cas(&requested, 1, 0)) {
		return -ENOENT;
	}

	k_sem_give(&product_ready);

	return 0;
}

#if defined(CONFIG_MCUMGR_GRP_OS_RESET_HOOK)

/* Called by mcumgr in its own thread on os reset; mcumgr waits for the answer. */
static enum mgmt_cb_return reset_requested(uint32_t event, enum mgmt_cb_return prev_status,
					   int32_t *rc, uint16_t *group, bool *abort_more,
					   void *data, size_t data_size)
{
	ARG_UNUSED(event);
	ARG_UNUSED(group);
	ARG_UNUSED(abort_more);
	ARG_UNUSED(data);
	ARG_UNUSED(data_size);

	if (prev_status != MGMT_CB_OK) {
		return MGMT_CB_OK;
	}

	k_sem_reset(&product_ready);
	atomic_set(&requested, 1);

	if (k_sem_take(&product_ready, K_MSEC(CONFIG_FUZ_RESET_READY_TIMEOUT_MS)) == 0) {
		return MGMT_CB_OK;
	}

	if (atomic_cas(&requested, 1, 0)) {
		LOG_WRN("Product not ready within %d ms: not restarting",
			CONFIG_FUZ_RESET_READY_TIMEOUT_MS);
		*rc = MGMT_ERR_EBUSY;
		return MGMT_CB_ERROR_RC;
	}

	/* The product got in at the last moment, and was told that the restart goes ahead. */
	(void)k_sem_take(&product_ready, K_FOREVER);

	return MGMT_CB_OK;
}

static struct mgmt_callback reset_callback = {
	.callback = reset_requested,
	.event_id = MGMT_EVT_OP_OS_MGMT_RESET,
};

static int fuz_restart_init(void)
{
	mgmt_callback_register(&reset_callback);

	return 0;
}

SYS_INIT(fuz_restart_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);

#endif /* CONFIG_MCUMGR_GRP_OS_RESET_HOOK */
