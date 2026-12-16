# Adding the module to a product

The module brings no Zephyr of its own: it is built with the Zephyr the product already uses. The
module's `west.yml`, `tools/` and `deps/` are only for
[developing the module](../contributor/development.md); a product never runs `tools/setup.sh`.

Choose one of the two ways, then enable the module in the product's `prj.conf`:

```
CONFIG_FUZ=y
```

## As a git submodule

```bash
git submodule add <url of this repository> modules/fuz
```

Zephyr only looks for modules among the west projects, so tell it where the submodule is, in the
application's `CMakeLists.txt` **before** `find_package(Zephyr)`:

```cmake
list(APPEND ZEPHYR_EXTRA_MODULES ${CMAKE_CURRENT_SOURCE_DIR}/../modules/fuz)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
```

The path is relative to the application's folder. Check out the submodule wherever the product is built,
for example `submodules: recursive` in GitHub Actions' checkout.

## As a west project

If the product is a west workspace, add the module to its `west.yml`. Zephyr then finds it through
`zephyr/module.yml`, with nothing in `CMakeLists.txt`:

```yaml
manifest:
  remotes:
    - name: fuz
      url-base: <url of the owner, without the repository name>
  projects:
    - name: firmware-update-for-zephyr
      remote: fuz
      revision: <tag or commit>
      path: modules/fuz
```

Then run `west update`.

## What the product's Zephyr needs

* Zephyr v4.4.2 (the version the module is tested with).
* The modules `mcuboot` and `zcbor` in the product's workspace.
* An application built with MCUboot (`west build --sysbuild`) in one of its swap modes: swap using
  offset (the one tested on boards), swap using move or swap using scratch. In the other modes,
  Kconfig warns that `FUZ` got the value `n`, and the application is built without fuz.
* `CONFIG_MCUMGR_GRP_IMG_ALLOW_CONFIRM_NON_ACTIVE_SLOT` left at fuz's default, `n`, so that a client
  cannot confirm an update before it has run. The build stops if the product sets it to `y`.
* With mcumgr's image management (`CONFIG_MCUMGR_GRP_IMG`), fuz's board check erases an uploaded
  image for another board. `CONFIG_MCUBOOT_EXTRA_IMGTOOL_ARGS` left at fuz's default, or with
  `--custom-tlv 0xa0 <board target>` kept in it, so that every image carries its board target (see
  [signing](signing.md#the-board-check-tlv)). The build stops otherwise.
* With mcumgr's image management and progressive erase (`CONFIG_IMG_ERASE_PROGRESSIVELY`, on by
  fuz's default), fuz erases the sectors where a new upload's TLVs go at its first chunk
  (`CONFIG_FUZ_ERASE_STALE_TLVS`), so that the client's *image test* of a stopped upload is refused.
  It is not an option: the product cannot turn it off.

With `CONFIG_FUZ_CONFIRM_BY_PRODUCT` (the default), the client cannot confirm the running image before
the product's self-test has passed: while it is not confirmed, the client's image state writes (*image
test* and *image confirm*) get `MGMT_ERR_EACCESSDENIED`, so the client can neither confirm it nor start
another update until the product has called `fuz_confirm()`. Reading the image state still works. An
image programmed without MCUboot's update (for example with a debugger) counts as confirmed. For this,
fuz turns on mcumgr's command hooks (`CONFIG_MCUMGR_SMP_COMMAND_STATUS_HOOKS`).

## SMP frames

With MCUboot, fuz builds in its SMP transport (`CONFIG_FUZ_SMP=y`). Set it to `n` if the product
receives SMP in another way, for example with one of Zephyr's own transports;
`fuz_receive_smp_frame()` then returns `-ENOTSUP`, and the rest of fuz works as before.

The product does two things (threads and errors: [Writing and receiving](#writing-and-receiving)
below):

* At startup, it gives fuz the function that writes to its serial port, with `fuz_init()`. fuz calls
  it from mcumgr's thread, once for each frame.
* It passes each line that starts with `0x06 0x09` or `0x04 0x14` to `fuz_receive_smp_frame()`,
  always from the same thread. Other lines are the product's own, and are refused with `-EINVAL`.

## mcumgr's options

`CONFIG_FUZ=y` also turns on what an update over SMP needs from mcumgr, so the product sets none of
it:

| Option | What it does |
|---|---|
| `CONFIG_MCUMGR_GRP_IMG` | The image group: upload to slot 1, image test and confirm, state read |
| `CONFIG_MCUMGR_GRP_OS` | The os group: os reset, through the restart handshake below |
| `CONFIG_MCUMGR_GRP_OS_MCUMGR_PARAMS` | The client can ask for the buffer size, instead of waiting for an answer on every connection (2 s with `smpmgr`) |
| `CONFIG_IMG_ERASE_PROGRESSIVELY` | Slot 1 is erased sector by sector during the upload, not the whole image's area at the first request, which can take longer than the client's timeout |
| `CONFIG_MCUMGR_GRP_IMG_TOO_LARGE_SYSBUILD` | The size check: an upload larger than slot 1 minus MCUboot's trailer (`CONFIG_MCUBOOT_UPDATE_FOOTER_SIZE`, from sysbuild) is refused at its first request, instead of after the whole upload |

They are defaults: the product can set any of them to `n` in its `prj.conf`. The size check is one
choice of several (`CONFIG_MCUMGR_GRP_IMG_TOO_LARGE_CHECK`): the product picks another, for example
`CONFIG_MCUMGR_GRP_IMG_TOO_LARGE_DISABLED=y`. Other groups and commands are the product's choice, for
example `CONFIG_MCUMGR_GRP_OS_ECHO` to try the transport with an *os echo* from an SMP client.

The size check is coarse. mcumgr skips it when slot 1 is at least the trailer smaller than slot 0,
and does not count the trailer in slot 0. With swap using offset, where slot 1 is one sector larger
than slot 0, its limit is slot 0's size, one sector more than MCUboot can swap in. fuz closes that
gap (`CONFIG_FUZ_UPLOAD_SIZE_CHECK`, always on with swap using offset, not an option): at the first request it refuses an
image larger than MCUboot's own limit, the smaller of slot 0 minus the trailer and slot 1 minus the
trailer and one sector, with `MGMT_ERR_EINVAL` (`rc 3`; mcumgr's own check answers `group 1, rc 30`,
see `docs/decisions.md`). Without it, such an image
passes the upload and MCUboot refuses it at the restart. Both checks also refuse images padded with
a trailer before the upload (`imgtool --pad`), as their size is the whole slot.

## Restart

With the os group, fuz also turns on mcumgr's reset hook. A client's *os reset* then waits until the
product is ready for the restart, at most `CONFIG_FUZ_RESET_READY_TIMEOUT_MS` (1500 ms by default):

* The product calls `fuz_is_restart_requested()` often, for example in every pass of its main loop.
* When it returns true, the product prepares for the restart (for example saves its state) and calls
  `fuz_set_ready_for_restart()`. mcumgr then answers the client and restarts after
  `CONFIG_MCUMGR_GRP_OS_RESET_MS`.
* If the product does not, the client gets *busy*, there is no restart, and
  `fuz_is_restart_requested()` returns false again: the product resumes. A product that never calls
  `fuz_is_restart_requested()` gets every os reset declined.
* Keep the main loop running after `fuz_set_ready_for_restart()` until the restart, so that the
  answer is written out.

`fuz_is_restart_requested()` returns false again once `fuz_set_ready_for_restart()` has been called,
whatever its result, so each true is one new request. `fuz_set_ready_for_restart()` applies to the
request active when it is called: a late call after a timeout restarts for the client's next request
if one has come, and without an active request nothing is kept. Without mcumgr's os group,
`fuz_is_restart_requested()` is always false. The client's `force` is ignored.

## Writing and receiving

The write function given to `fuz_init()` (`fuz_write_fn`):

* is called from mcumgr's thread, once for each frame: a whole line of at most 127 bytes that ends
  with a newline. Write it in one piece, so that the product's own text cannot end up inside it.
* may run while the product writes to the same port, so the product keeps the two apart, for example
  by copying the frame to an output buffer that its own thread writes out.
* should return well within the client's timeout (smpmgr: 2 s for the whole response), since mcumgr
  handles no other request meanwhile. Writing a whole frame takes about 11 ms at 115200 baud.
* on failure: fuz leaves out the rest of the response and sends no error response, since the request
  may have been carried out. The client times out and can send it again.

`fuz_receive_smp_frame()`:

* takes the newline at the end or not, and copies the frame, so it does not block.
* is always called from the same thread, not from an interrupt: fuz keeps the packet between calls.
* hands a whole packet to mcumgr's thread, whose priority is
  `CONFIG_MCUMGR_TRANSPORT_WORKQUEUE_THREAD_PRIO`: if the product's threads have a higher priority,
  mcumgr only runs while they sleep.
* drops a broken frame, for example with a wrong checksum, without an error. The client times out
  and can send the request again.

## Confirm and revert

* `fuz_confirm()`: when the self-test has passed. It also stops the time limit
  `CONFIG_FUZ_CONFIRM_TIMEOUT_MS`.
* `fuz_revert()`: when the self-test has failed, after an orderly shutdown as before a restart.
  Allowed in every confirm mode. It restarts only if MCUboot will start the image in slot 1:
  normally the previous image, or one the client has marked with SMP *image test* or *confirm*.
  `-ENOENT` means there is none, for example when the image was flashed with a trailer
  (`imgtool --pad`) or slot 1 has been erased.

## Refusing an older image

With `CONFIG_FUZ_REFUSE_DOWNGRADE=y` (off by default), fuz refuses to install an image older than the
running one, with MGMT_ERR_EACCESSDENIED. This is checked at two points:

* an upload, at its first request, before anything is written;
* the client's SMP *image test* and *image confirm* while the running image is confirmed and slot 1
  holds an older image where mcumgr looks for it: with swap using move or scratch, the previous one
  after an update. fuz does not see which image a write names, so confirming the running image
  again is refused too then. With swap using offset, the previous image is where mcumgr does not
  look (it cannot be marked for test anyway), so these writes are not refused.

Versions are compared on major, minor and revision, as MCUboot does by default; the build number is
left out, so the same version can be installed again. A revert is not affected: while a new image
runs on trial, MCUboot still goes back to the previous one. It protects against a careless
downgrade, not an attacker, who could write an older signed image to slot 1 with a debugger.

## Reading the images

* `fuz_get_secondary_version()`: slot 1 holds an update waiting to be swapped in, or, after a swap,
  the previous image. An image counts only when it is complete (a header, the TLV area after the
  code and exactly one hash TLV), the same check as SMP *image state read*. With swap using offset,
  fuz looks both one sector in and at the start of the slot.
* `fuz_is_secondary_pending()`: true after the client has marked the image in slot 1 with SMP *image
  test* or *confirm*, until the restart, as the pending flag in *image state read*. Not while the
  running image is not confirmed: MCUboot then goes back at the next restart, which
  `fuz_is_confirmed()` shows.

## Log level

fuz logs through Zephyr's logging, as the log module `fuz`. Its level, `CONFIG_FUZ_LOG_LEVEL`, is
the most detailed level built into the image; messages above it are left out and cost no flash.

By default (*Default* in menuconfig), it follows Zephyr's `CONFIG_LOG_DEFAULT_LEVEL`, which is 3
(Info) unless the product sets it: `LOG_ERR`, `LOG_WRN` and `LOG_INF` are built in, `LOG_DBG` is
not. To set fuz alone, choose a level in the product's `prj.conf`, for example:

```
CONFIG_FUZ_LOG_LEVEL_DBG=y
```

The other choices are `_OFF`, `_ERR`, `_WRN` and `_INF`. In menuconfig, the option is *Max
compiled-in log level for fuz* under the module. Kconfig files and menuconfig name the symbols
without the `CONFIG_` prefix (`LOG_DEFAULT_LEVEL`); `prj.conf`, `.config` and C code use it.

## If the build stops

If the build stops with `attempt to assign the value 'y' to the undefined symbol FUZ`, Zephyr did
not find the module: check the path in `ZEPHYR_EXTRA_MODULES`, or that `west update` has fetched it.
