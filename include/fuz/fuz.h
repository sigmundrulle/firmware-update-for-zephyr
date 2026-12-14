/* SPDX-License-Identifier: MIT */
/**
 * @file
 * @brief The fuz module's C API.
 *
 * Firmware update over SMP (mcumgr) through MCUboot. How a product uses it, with threads and time
 * limits: docs/user/setup.md.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/dfu/mcuboot.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @typedef fuz_write_fn
 * @brief Write one SMP response frame to the product's serial port.
 *
 * Called from mcumgr's thread. Write the frame in one piece and return quickly.
 *
 * @param data Frame to write, valid only during the call.
 * @param len Number of bytes in @p data.
 * @param user Pointer given to fuz_init(), unchanged.
 *
 * @return 0 on success, negative errno on failure.
 */
typedef int (*fuz_write_fn)(const uint8_t *data, size_t len, void *user);

/**
 * @brief Give fuz the function that writes its SMP responses.
 *
 * Call once at startup, before the first frame is passed to fuz_receive_smp_frame().
 *
 * @param write Function that writes the responses, see fuz_write_fn.
 * @param user Pointer passed unchanged to @p write.
 *
 * @retval 0 Success.
 * @retval -EINVAL @p write is NULL.
 * @retval -EALREADY fuz_init() has already been called.
 */
int fuz_init(fuz_write_fn write, void *user);

/**
 * @brief Pass one SMP frame (a line starting with 0x06 0x09 or 0x04 0x14) to fuz.
 *
 * @note Always call from the same thread, not from an ISR.
 *
 * @param data The frame, from its start bytes, valid only during the call.
 * @param len Number of bytes in @p data, at most 128.
 *
 * @retval 0 The frame was taken.
 * @retval -ENOTSUP fuz is built without CONFIG_FUZ_SMP.
 * @retval -EPERM fuz_init() has not been called.
 * @retval -EINVAL @p data is NULL, is not an SMP frame or is too long.
 * @retval -ENOMEM No buffer is free, fuz is still handling earlier packets. The frame is lost.
 */
int fuz_receive_smp_frame(const uint8_t *data, size_t len);

/**
 * @brief Check whether the client has requested a restart (SMP os reset).
 *
 * Call it in every pass of the main loop. When true, prepare for the restart and call
 * fuz_set_ready_for_restart(), or the client gets busy.
 *
 * @return true if a restart is requested, false otherwise.
 */
bool fuz_is_restart_requested(void);

/**
 * @brief Tell fuz that the product is ready to be restarted.
 *
 * Keep the main loop running until the restart, so that the answer is written out.
 *
 * @retval 0 The restart may go ahead.
 * @retval -ENOENT No restart is requested, or the time limit has passed.
 */
int fuz_set_ready_for_restart(void);

/**
 * @brief Check whether the running image is confirmed.
 *
 * An image that is not confirmed is being tested: MCUboot goes back to the previous image at the
 * next restart. With CONFIG_FUZ_CONFIRM_BY_PRODUCT or _BY_ANY, confirm it with fuz_confirm() when
 * the self-test has passed.
 *
 * @return true if the running image is confirmed, false otherwise.
 */
bool fuz_is_confirmed(void);

/**
 * @brief Confirm the running image, so that MCUboot keeps it after the next restart.
 *
 * Call it when the self-test has passed.
 *
 * @retval 0 Success.
 * @retval -EALREADY The running image is already confirmed, in every confirm mode.
 * @retval -EPERM CONFIG_FUZ_CONFIRM_BY_CLIENT is selected and the image is not confirmed yet, so
 *         only the client may confirm it.
 * @retval -EIO The confirmation could not be written to flash.
 */
int fuz_confirm(void);

/**
 * @brief Reject the running image and restart into the previous one.
 *
 * Call it when the self-test has failed. Does not return if it restarts.
 *
 * @retval -EALREADY The running image is already confirmed.
 * @retval -ENOENT No image to go back to. No restart.
 * @retval -EIO MCUboot's state could not be read, or the image is not valid. No restart.
 */
int fuz_revert(void);

/**
 * @brief Read the version of the running image (slot 0).
 *
 * @param[out] version Filled in with the version from the image header, unchanged on failure.
 *
 * @retval 0 Success.
 * @retval -EINVAL @p version is NULL.
 * @retval -errno Other negative errno if the image header could not be read.
 */
int fuz_get_running_version(struct mcuboot_img_sem_ver *version);

/**
 * @brief Read the version of the image in slot 1.
 *
 * A half-written upload counts as no image.
 *
 * @param[out] version Filled in with the version from the image header, unchanged on failure.
 *
 * @retval 0 Success.
 * @retval -EINVAL @p version is NULL.
 * @retval -ENOENT Slot 1 holds no valid image.
 * @retval -errno Other negative errno if slot 1 could not be opened or read.
 */
int fuz_get_secondary_version(struct mcuboot_img_sem_ver *version);

/**
 * @brief Check whether the image in slot 1 will be swapped in at the next restart.
 *
 * @retval 1 A swap is pending.
 * @retval 0 No swap is pending.
 * @retval -EIO MCUboot's swap state could not be read, or the image to start is not valid.
 */
int fuz_is_secondary_pending(void);

#ifdef __cplusplus
} /* extern "C" */
#endif
