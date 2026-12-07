# Decisions

What is decided about the module, what is planned and what is still open. Update this file in the same pull
request as the change that makes or changes a decision.

## Decisions so far

| Decision | Choice |
|---|---|
| Where the module lives | Its own repository from the start, not inside a product, so it can be delivered on its own |
| Name | Repository `firmware-update-for-zephyr`; module `fuz` (Firmware Update for Zephyr), the prefix of its Kconfig options (`CONFIG_FUZ_*`), headers (`include/fuz/`), C API (`fuz_*`) and log module. Short, since it is typed in every symbol; the README says what it stands for, so it is not read as fuzz testing |
| C API | `include/fuz/fuz.h`, in C with `extern "C"` guards: setup and transport (`fuz_init()` with the product's write function, `fuz_receive_smp_frame()`), the restart handshake, confirm and revert, and MCUboot's state (confirmed, versions as Zephyr's `struct mcuboot_img_sem_ver`, a pending swap). Functions return 0 or a negative errno; `bool` for answers that cannot fail, `int` with 1, 0 or a negative errno for reads that can |
| How a product gets it | A git submodule (with `ZEPHYR_EXTRA_MODULES`) or a west project; both are documented in [setup](user/setup.md) |
| Zephyr | The module brings no Zephyr; it is built with the product's. Development uses Zephyr v4.4.2 |
| Tests | Ztest on `native_sim` (32-bit, like the boards) with the host's gcc, run by Twister |
| Language of the tracked files in the repository | English, since the module goes to other customers |
| Code style | Zephyr's: `.clang-format` copied unchanged from Zephyr v4.4.2, clang-format pinned in `tools/clang-format/version.txt` and checked in CI. The module builds on Zephyr and mcumgr, which use the same style |
| Visibility and review | Public repository; `main` only through approved pull requests |
| Who confirms a new image | A Kconfig choice (#10): `CONFIG_FUZ_CONFIRM_BY_PRODUCT` (default: the product with `fuz_confirm()` after its self-test; the client's image state writes are rejected until then), `CONFIG_FUZ_CONFIRM_BY_CLIENT` (SMP image confirm; `fuz_confirm()` returns `-EPERM`), `CONFIG_FUZ_CONFIRM_BY_ANY` (whichever comes first) or `CONFIG_FUZ_CONFIRM_AT_BOOT` (fuz confirms at startup, so an update is never reverted). The product can reject an image that is not confirmed yet with `fuz_revert()`, in every mode; with `CONFIG_FUZ_CONFIRM_AT_BOOT` the image is confirmed at startup, so `fuz_revert()` returns `-EALREADY`. The client never confirms slot 1 without running it first. Both the product and the client: not yet, it needs fuz to remember who has confirmed |
| Time limit for confirming | `CONFIG_FUZ_CONFIRM_TIMEOUT_MS` (default 0, no limit): an image not confirmed in time is not kept; fuz restarts and MCUboot reverts. Not with `CONFIG_FUZ_CONFIRM_AT_BOOT`, where the image is confirmed at once. fuz starts the limit at startup (`SYS_INIT`) if the image is not confirmed, as delayed work on the system work queue; `fuz_confirm()` stops it. When it runs out, fuz asks MCUboot whether the image is confirmed, so a confirm by the client over SMP counts without a hook in mcumgr, and otherwise calls `fuz_revert()`: a restart at once, without the restart handshake, and none if MCUboot has no image to go back to. Rejected: the handshake (the product that has not confirmed in time may be the one that hangs); a hook on mcumgr's confirm to stop the limit (the check when it runs out gives the same result) |
| Restart handshake | After the client's SMP os reset, `fuz_is_restart_requested()` is true until the product calls `fuz_set_ready_for_restart()` or `CONFIG_FUZ_RESET_READY_TIMEOUT_MS` (default 1500) passes, whichever comes first. On a call within the limit, it becomes false and the restart follows. When the limit passes, the client gets busy, there is no restart, and the product resumes. The limit is shorter than the client's timeout, so that the busy answer arrives in time (smpmgr: 2 s by default, `--timeout`). `fuz_set_ready_for_restart()` sets a state ("shut down and ready"), not an answer to one request: a late call applies to whichever request is active, and without one it returns `-ENOENT` and nothing is kept. Built on mcumgr's reset hook (`MGMT_EVT_OP_OS_MGMT_RESET`, which runs in mcumgr's thread and may wait), turned on by fuz with the os group: a flag (`atomic_t`) the product reads and a semaphore (`k_sem`) the hook waits on; when the limit and the product's call meet, `atomic_cas()` decides, so the client never gets busy while the product has been told 0. The client's `force` is ignored: the product always gets to shut down, and a product that hangs is restarted by its watchdog. Rejected: an id per request (the same outcome, a more complicated API); 5000 ms (longer than smpmgr's 2 s, so the client saw a timeout instead of busy); following `force` (the client could skip the shutdown) |
| SMP transport | `CONFIG_FUZ_SMP` (on by default with MCUboot): a transport of fuz's own in mcumgr. The product finds the frames on its serial port and passes them with `fuz_receive_smp_frame()`, always from the same thread; fuz copies the frame and does not block. Responses are written from mcumgr's thread with the function given to `fuz_init()`, one whole frame per call, so that the product's text cannot end up inside one; the product keeps the two apart on the port. A broken frame is dropped (0, as in Zephyr's UART transport) and the client times out; text gives `-EINVAL`, no free buffer `-ENOMEM`. If the write function fails, the rest of the response is left out and no error response is sent, since the request may have been carried out. Frames are at most 128 bytes, copied to an aligned buffer: mcumgr reads the start bytes as a `uint16_t`, which faults at an odd address on Cortex-M0+. Uses mcumgr's internal header `smp_internal.h` (`smp_rx_req()`), as Zephyr's own transports do; check it when Zephyr is updated. Rejected: Zephyr's UART transport (owns the port), its shell transport (needs Zephyr's shell), writing mcumgr's pieces of a few bytes as they come |
| Board check | `CONFIG_FUZ_BOARD_CHECK` (on with mcumgr's image management): when mcumgr reports a whole image in slot 1 (`MGMT_EVT_OP_IMG_MGMT_DFU_PENDING`), fuz reads a TLV of type `0xa0` with the board target from the image's protected TLV area, which the hash and the signature cover, and compares it with `CONFIG_BOARD_TARGET`, all of it, the revision included. An image for another board, or without the TLV, has the sector with its header erased (where Zephyr places the image: the second sector with swap using offset), and fuz logs it with `LOG_WRN`; the client's `image test` then finds no image. fuz makes the TLV the default of `CONFIG_MCUBOOT_EXTRA_IMGTOOL_ARGS` (`--custom-tlv 0xa0 <board target>`, from the same `$(BOARD)`, `$(BOARD_REVISION)` and `$(BOARD_QUALIFIERS)` as Zephyr's `BOARD_TARGET`), and the build stops if a product's own value leaves it out. Rejected: refusing the upload (mcumgr ignores `DFU_PENDING`'s answer, and its upload check hook runs before each chunk is written, while the TLV comes last); keeping an image without the TLV (any image without it would pass); a line through the product's write function (it takes whole SMP frames) or a new callback (a change to the C API); comparing without the revision; a TLV outside the protected area (the signature does not cover it); MCUboot's image class ID (`CONFIG_MCUBOOT_UUID_CID`, checked only at startup) |
| The image in slot 1 | `fuz_get_secondary_version()` counts an image when it is complete: a header, the TLV area after the code and exactly one hash TLV, the check mcumgr's `img_mgmt_read_info()` does for SMP image state read, so a half-written upload (TLVs come last) holds no image. fuz reads the header and TLVs itself with the flash map, as `img_mgmt_read_info()` needs all of mcumgr, which the tests on `native_sim` cannot build; the format comes from MCUboot's own `bootutil/image.h` (`CONFIG_MCUBOOT_BOOTUTIL_LIB`, which mcumgr uses too), not from copies. It looks where Zephyr places the image (`boot_get_image_start_offset()`: one sector in, or at the start while the previous image waits to be swapped back) and then at the start, where the previous image is after a confirmed swap and Zephyr does not look; there it shows more than state read. Rejected: computing the hash (reads the whole image on every call; mcumgr checks the upload and MCUboot checks again before a swap); `img_mgmt_read_info()` (needs mcumgr); copies of MCUboot's definitions in fuz (two places to keep in step); only Zephyr's place (the previous image would read as empty after a confirm) |

## Planned scope (agreed, not implemented)

These responsibilities are planned for the module. The product keeps its own drivers and application logic
and talks to the module through the C API.

| In the module | In the product |
|---|---|
| The SMP transport on the product's serial port, shared with the product's text commands | Its serial driver separates SMP frames from text and passes the frames to the module |
| Writing SMP responses through a write function the product gives at startup | Writing the responses on its serial port |
| A reset hook with a handshake: "restart requested", then "app ready", with a time limit | An orderly shutdown before the restart, then "ready" |
| Checking that a received image is for the right board (board target in a TLV), erasing it if not; how the TLV fits the signing chain is documented in [signing](user/signing.md) | – |
| Kconfig defaults for mcumgr (progressive erase, hash, size checks) | – |
| Confirm or revert as chosen in Kconfig (see *Who confirms a new image*): after the self-test result the product reports, by the client, or at startup; rejecting the client's confirm while the product's self-test runs; restarting without confirm after a time limit | The self-test, and reporting its result |
| Reading MCUboot's state: running version, confirmed or not, the image in the second slot | Showing it, if the product wants to |

MCUboot runs in **swap using offset** on products where the image fits in the internal flash. The new image
is written one sector into the second slot; after a swap, the previous image is at the start of that slot,
so whatever reads the header there must handle both places. RAM-load products are not part of the first
version.

## Open decisions

- The license (there is none yet).
- Versions and tags: when a product-facing version is tagged.
- The word *test* (MCUboot's and mcumgr's) or *trial* for the state between swap and confirm.
- The size of the buffer for SMP responses.
- Whether SMP image state read shows the previous image after a confirmed swap (mcumgr looks only where
  Zephyr places it; see *The image in slot 1*). Not checked on a board.
- A check at build time that the signed image fits where MCUboot needs it, moved from P02 into fuz
  (#32).
