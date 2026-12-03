/**
 * @file
 * @brief The fuz module's C API.
 *
 * Firmware update over SMP (mcumgr) through MCUboot.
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
 * @brief Callback that writes fuz's SMP responses to the product's serial port.
 *
 * Called from mcumgr's thread, once for each frame: a whole line, at most 127 bytes, that ends with
 * a newline. Write it in one piece, so that the product's own text cannot end up inside it. @p data
 * is only valid during the call.
 *
 * Return well within the client's timeout (smpmgr: 2 s by default, for the whole response): mcumgr
 * handles no other request meanwhile. Writing out a whole frame takes about 11 ms at 115200 baud.
 * The frame may also be copied to an output buffer and written out after the return.
 *
 * It may run while the product writes to the same port, so the product has to keep the two apart,
 * for example with that buffer.
 *
 * If it fails, fuz leaves out the rest of the response and sends no error response: the request may
 * have been carried out. The client times out and can send it again.
 *
 * @param data Bytes to write.
 * @param len Number of bytes in @p data.
 * @param user Pointer given to fuz_init().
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
 * @brief Pass one SMP frame from the product's serial port to fuz.
 *
 * Call it for each received SMP frame, that is a line starting with 0x06 0x09 (first frame of an
 * SMP packet) or 0x04 0x14 (continuation); the newline at the end may be included or left out. At
 * most 128 bytes. fuz copies the frame, so @p data is only needed during the call.
 *
 * Always call it from the same thread, not from an interrupt: fuz keeps the packet between calls.
 * Does not block. Once the whole SMP packet has arrived, mcumgr's thread handles it and the
 * response is written through the fuz_write_fn given to fuz_init(). That thread's priority is
 * CONFIG_MCUMGR_TRANSPORT_WORKQUEUE_THREAD_PRIO: if the product's threads have a higher priority,
 * it only runs while they sleep.
 *
 * A broken frame, for example with a wrong checksum, is dropped without an error. The client times
 * out and can send the request again.
 *
 * @param data The frame, from its start bytes.
 * @param len Number of bytes in @p data.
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
 * Call it often, for example in every pass of the product's main loop. When it returns true, shut
 * down in an orderly way and then call fuz_set_ready_for_restart(). A product that never calls it
 * gets every os reset declined with busy.
 *
 * Only with mcumgr's os group (CONFIG_MCUMGR_GRP_OS); without it, this always returns false. fuz
 * ignores the client's "force": every os reset waits for fuz_set_ready_for_restart().
 *
 * It returns false again once fuz_set_ready_for_restart() has been called, whatever its result, so
 * each true is one new request. It also returns false again if the product does not call
 * fuz_set_ready_for_restart() within CONFIG_FUZ_RESET_READY_TIMEOUT_MS: from the moment fuz
 * answers the client with busy, there is no restart. The product should then resume normal
 * operation.
 *
 * @return true if a restart has been requested, false otherwise.
 */
bool fuz_is_restart_requested(void);

/**
 * @brief Tell fuz that the product has shut down and may be restarted.
 *
 * fuz then lets mcumgr answer the client's os reset and restart shortly after. Keep the main loop
 * running after this call until the restart, so that the answer can be written out through the
 * fuz_write_fn. If the product does not call this within CONFIG_FUZ_RESET_READY_TIMEOUT_MS of the
 * request, fuz answers the client with busy and does not restart.
 *
 * The call sets a state, "shut down and ready", and is not tied to a particular request: it
 * applies to the request active when it is made. If an earlier request timed out and the client
 * has sent a new one, a late call restarts for the new one. Without an active request, nothing is
 * kept for a later one.
 *
 * @retval 0 The restart may go ahead.
 * @retval -ENOENT No restart has been requested, or the time limit has already passed.
 */
int fuz_set_ready_for_restart(void);

/**
 * @brief Check whether the running image is confirmed.
 *
 * A confirmed image stays in slot 0 after a restart. An image that is not confirmed is being
 * tested, and MCUboot swaps back to the previous image at the next restart.
 *
 * @return true if the running image is confirmed, false otherwise.
 */
bool fuz_is_confirmed(void);

/**
 * @brief Confirm the running image, so that MCUboot keeps it after the next restart.
 *
 * Call it when the product's self-test after an update has passed. It also stops the
 * CONFIG_FUZ_CONFIRM_TIMEOUT_MS time limit.
 *
 * @retval 0 Success.
 * @retval -EALREADY The running image is already confirmed.
 * @retval -EPERM CONFIG_FUZ_CONFIRM_BY_CLIENT is selected, so only the client may confirm.
 * @retval -EIO The confirmation could not be written to flash.
 */
int fuz_confirm(void);

/**
 * @brief Reject the running image and restart, so that MCUboot goes back to the previous image.
 *
 * Call it when the product's self-test after an update has failed. Shut down in an orderly way
 * first, as before fuz_set_ready_for_restart(). Allowed in every confirm mode.
 *
 * Restarts only if MCUboot will start the image in slot 1: normally the previous image, or the one
 * the client has marked with SMP image test or confirm. Does not return then: the board restarts.
 *
 * @retval -EALREADY The running image is already confirmed, so there is nothing to go back to.
 * @retval -ENOENT The running image is not confirmed, but MCUboot has no image to go back to, for
 *         example when the image was flashed with a trailer (imgtool --pad) or slot 1 has been
 *         erased. Nothing is restarted.
 * @retval -EIO MCUboot's swap state could not be read, or the image to start is not valid. Nothing
 *         is restarted.
 */
int fuz_revert(void);

/**
 * @brief Read the version of the running image (slot 0).
 *
 * @p version is left unchanged on failure.
 *
 * @param[out] version Filled in with the version from the image header.
 *
 * @retval 0 Success.
 * @retval -EINVAL @p version is NULL.
 * @retval -errno Other negative errno if the image header could not be read.
 */
int fuz_get_running_version(struct mcuboot_img_sem_ver *version);

/**
 * @brief Read the version of the image in slot 1.
 *
 * Slot 1 holds an update waiting to be swapped in, or, after a swap, the previous image. An image
 * counts only when it is complete: a header, the TLV area after the code and exactly one hash TLV,
 * the same check as SMP image state read, so a half-written upload holds no image. With swap using
 * offset, fuz looks both one sector in and at the start of the slot. @p version is left unchanged
 * on failure.
 *
 * @param[out] version Filled in with the version from the image header.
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
 * This is the case after the client has marked the image with SMP image test or confirm, until
 * the restart: the same as the pending flag of slot 1 in SMP image state read. Not while the
 * running image is not confirmed: MCUboot then swaps the previous image back at the next restart,
 * which fuz_is_confirmed() shows.
 *
 * @retval 1 A swap is pending.
 * @retval 0 No swap is pending.
 * @retval -EIO MCUboot's swap state could not be read, or the image to start is not valid.
 */
int fuz_is_secondary_pending(void);

#ifdef __cplusplus
} // extern "C"
#endif
