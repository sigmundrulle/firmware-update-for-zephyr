# Project Overview

`firmware-update-for-zephyr` is a Zephyr module for firmware update over SMP (mcumgr) through
MCUboot: a new image is received on the same serial port as the product's own commands, test-run,
and then confirmed or reverted. It knows no product. A product adds it to its build, as a git
submodule or a west project, and enables it with `CONFIG_FUZ=y`.

This file is for AI tools (and people) that open the repository without earlier context: how to
work here, and where the rest is documented.

Goals and status are in [README.md](README.md). The decisions so far, the scope and the
open decisions are in [docs/decisions.md](docs/decisions.md): read it before changing anything. How
we work (branches, pull requests, review, commits, tests) is in
[docs/contributor/contributing.md](docs/contributor/contributing.md).

## Repository Structure

- `zephyr/module.yml` – tells Zephyr where the module's CMake and Kconfig are (module name
  `fuz`).
- `Kconfig` – `CONFIG_FUZ`, the SMP transport, who confirms a new image, the time limits, the board
  check and the module's log level; fuz's defaults for two mcumgr options (confirming slot 1, the
  upload's size check) and for MCUboot's signing (the board target TLV); and the mcumgr options fuz
  implies.
- `CMakeLists.txt` – builds `src/` into the application and adds `include/` when
  `CONFIG_FUZ=y`; stops the build if the board check is on and the board target TLV is not signed
  into the image.
- `include/fuz/` – the public C API (`fuz.h`).
- `src/` – the implementation: `fuz.c` (setup, confirming and reverting), `image.c` (reading
  the images: the running version, slot 1 and the protected TLVs), `board_check.c` (the board
  check), `upload_start.c` (at an upload's first chunk: the size check for swap using offset, and
  erasing where the new TLVs go), `smp.c` (the SMP transport, built with `CONFIG_FUZ_SMP`), `restart.c` (the restart
  handshake), `image_state.c` (rejecting the client's image state writes until the product
  confirms) and `fuz_internal.h` (what they share; not part of the C API). What is implemented so
  far is under *Architecture Notes*.
- `tests/` – Ztest apps, one folder each, run by Twister on `native_sim` (`tests/api/`,
  `tests/confirm_timeout/`, `tests/smp/`, `tests/upload/`).
- `docs/` – `user/` for products (setup, the SMP buffer size, image signing), `contributor/` for
  work on the module (development, contributing), and the decisions (`decisions.md`) for both.
- `west.yml`, `tools/` – the west workspace for developing the module on its own; not used by a
  product.
- `.github/workflows/` – CI.
- `AGENTS.md` (this file), `CLAUDE.md` – context for people and AI tools; `CLAUDE.md` only loads
  this file.

Not committed: `.venv/`, `.west/`, `deps/` (fetched by `tools/setup.sh`), `build*/`,
`twister-out*/`, `flash.bin`.

## Build & Development Commands

Set up the workspace (first time only) and activate it (every new terminal):

```bash
tools/setup.sh
source tools/env.sh
```

Build and run all tests:

```bash
west twister -T tests -p native_sim
```

Build and run one test app by hand (it writes native_sim's simulated flash to `flash.bin`, which is
ignored):

```bash
west build -p always -b native_sim -s tests/api -d build/api
build/api/zephyr/zephyr.exe
```

`tools/env.sh` sets the environment for the module's own workspace (not used by a product):

- `FUZ_ROOT` – the repository root.
- `ZEPHYR_BASE` – `deps/zephyr`.
- `ZEPHYR_TOOLCHAIN_VARIANT=host` – builds with the host's gcc (native_sim only).

Host packages: `git`, `cmake`, `python3` with `venv`, `gcc` and `gcc-multilib` (native_sim is
32-bit). CI also installs `ninja-build`, `gperf` and `device-tree-compiler`.

Format the C code before committing with `tools/clang-format/fix.sh` (see
`docs/contributor/development.md`).

> TODO: building for real boards (needs the Zephyr SDK; `tools/env.sh` uses the host's gcc only).

> TODO: release / tagging procedure (no versions or tags yet).

## Code Style & Conventions

- Language: C for the module; the header has `extern "C"` guards so C++ products can include it.
- Names: module `fuz` (Firmware Update for Zephyr), Kconfig symbols `FUZ_*`, public headers under
  `include/fuz/`, C functions and types `fuz_*`, log module `fuz`. The repository is
  `firmware-update-for-zephyr`.
- Kconfig files are indented with tabs, as in Zephyr.
- C code: Zephyr's style, from `.clang-format` (a copy of Zephyr v4.4.2's), checked in CI.
- Includes: each file includes the headers for what it uses itself, the C standard headers too
  (`<stddef.h>` for `size_t` and `NULL`, `<stdint.h>`, `<sys/types.h>` for `off_t`), rather than
  getting them through another header.
- Commits: see `docs/contributor/contributing.md`.

- The C API (`include/fuz/fuz.h`): functions usually return 0 or a negative errno. Two kinds of
  functions return something else: `bool` for yes/no answers that cannot fail, and `int` with 1, 0
  or a negative errno for reads that can. Doc comments in Zephyr's style: `@retval` for each value
  a function returns, `@return` for a one-sentence answer (a `bool`, or a callback whose errno the
  product chooses), `@param[out]` for out-parameters, `@p` for a parameter in the text; `(void)`
  for functions without arguments. Every file starts with `@file` on a line of its own and then
  `@brief`: a word after `@file` is read as the file's name. Keep the API's comments short, as in
  Zephyr's headers: a `@brief`, at most a sentence or two that a caller cannot do without (when to
  call it, `@note` for a thread rule), and the parameters and return values. The rest (threads,
  time limits, background) goes in `docs/user/setup.md`, and the reasons in `docs/decisions.md`.

## Architecture Notes

```mermaid
flowchart LR
    P["Product's application"] -->|"CONFIG_FUZ=y"| Z["Product's Zephyr build"]
    S["firmware-update-for-zephyr (submodule or west project)"] -->|"zephyr/module.yml"| Z
    Z --> L["libfuz (src/, include/)"]
```

- The module has no Zephyr of its own. It is built with the product's Zephyr: Zephyr finds it
  through `zephyr/module.yml` (west project) or `ZEPHYR_EXTRA_MODULES` (submodule), reads `Kconfig`,
  and builds `CMakeLists.txt` when `CONFIG_FUZ=y`.
- The repository's own `west.yml` (Zephyr v4.4.2, `mcuboot`, `zcbor`) exists only to build and test
  the module without a product.
- Data flow (see the scope in `docs/decisions.md`): the product passes SMP frames
  from its serial port to the module; the module receives the image through mcumgr into the second
  slot and has MCUboot test-run it after a restart; the product reports its self-test result, and
  the module confirms the image or resets so that MCUboot reverts it. Implemented: the setup
  (`fuz_init()`), reading whether the image is confirmed, confirming it (`fuz_confirm()`),
  confirming it at startup (`CONFIG_FUZ_CONFIRM_AT_BOOT`, a `SYS_INIT` in `src/fuz.c`), reverting it
  with a restart (`fuz_revert()`), the time limit for confirming (`CONFIG_FUZ_CONFIRM_TIMEOUT_MS`,
  delayed work started by a `SYS_INIT`), reading the running image's version from its header
  (`fuz_get_running_version()`), the version of a complete image in slot 1
  (`fuz_get_secondary_version()`), whether a new image waits in slot 1
  (`fuz_is_secondary_pending()`), the Kconfig default that stops the client from confirming slot 1
  before it has run, and the SMP transport (`CONFIG_FUZ_SMP`): `fuz_receive_smp_frame()` passes
  complete packets to mcumgr's thread, which writes the responses with the product's function, one
  frame per call; and the restart handshake (`src/restart.c`): mcumgr's reset hook waits for
  `fuz_set_ready_for_restart()`, at most `CONFIG_FUZ_RESET_READY_TIMEOUT_MS`; with
  `CONFIG_FUZ_CONFIRM_BY_PRODUCT`, rejecting the client's image state writes until the image is
  confirmed (`src/image_state.c`, on mcumgr's command hook `MGMT_EVT_OP_CMD_RECV`); and the board
  check (`src/board_check.c`, `CONFIG_FUZ_BOARD_CHECK`): on mcumgr's `DFU_PENDING`, an image in
  slot 1 for another board, or without the board target TLV, has its header's sector erased; and
  erasing stale TLVs (`src/upload_start.c`, `CONFIG_FUZ_ERASE_STALE_TLVS`): on mcumgr's `DFU_CHUNK`
  at offset 0, the sectors where the new image's TLVs go are erased, so that a stopped upload over an
  earlier copy of the same image is not taken for a whole image; and, on the same hook, the size
  check for swap using offset (`CONFIG_FUZ_UPLOAD_SIZE_CHECK`): an upload larger than MCUboot's
  `app_max_size()` is refused with `MGMT_ERR_EINVAL` (`rc 3`) before anything is written (not
  mcumgr's `group 1, rc 30`: see `docs/decisions.md`, *Upload size with swap using offset*);
  and refusing a downgrade (`CONFIG_FUZ_REFUSE_DOWNGRADE`, off by default): on the same hook, an
  upload older than the running image, and on the command hook (`src/image_state.c`), an image
  state write while the running image is confirmed and slot 1 holds an older one, with
  `MGMT_ERR_EACCESSDENIED` (`rc 11`).

## Testing Strategy

- Framework: Zephyr's Ztest, one app per folder in `tests/`, run by Twister on `native_sim` (Zephyr
  built as a Linux program) with the host's gcc. No board or Zephyr SDK is needed.
- `tests/api/`: the C API on `native_sim`, once per confirm mode and with the time limits set
  (`testcase.yaml`), so each Kconfig combination builds. The MCUboot, flash map and `sys_reboot()`
  functions fuz calls are FFF fakes (`src/fakes.h`, `src/fakes.c`; native_sim has no MCUboot, and
  the `sys_reboot()` fake `longjmp()`s back to the test, since `sys_reboot()` never returns), reset
  before every test by a `ZTEST_RULE` in `src/fakes.c` (the calls fuz made at startup are saved
  there first, in `startup_*_calls`); one file and one test suite per area (`src/test_api.c`,
  `src/test_board.c`, `src/test_confirm.c`, `src/test_pending.c`, `src/test_revert.c`, `src/test_version.c`). A function
  not implemented yet is checked in `test_stubs`; when it is implemented, its line goes and it gets
  a test of its own. The build fails if Zephyr does not find the module (`undefined symbol FUZ`).
  The board check's hook on mcumgr's `DFU_PENDING` needs mcumgr's image management, which needs
  MCUboot, so only `fuz_check_secondary_board()` is tested here; the hook, the signing default and
  the build check were checked by building a product for a board, as was fuz's default for mcumgr's
  size check (`CONFIG_MCUMGR_GRP_IMG_TOO_LARGE_SYSBUILD`), which needs the image group too. Besides
  images the tests write themselves, it gets images signed by MCUboot's imgtool when the app is
  built (`CMakeLists.txt`, without a key), so that it is checked against imgtool's format too.
- `tests/confirm_timeout/`: `CONFIG_FUZ_CONFIRM_TIMEOUT_MS`. The limit starts once, at startup, so
  each case is a build of its own (`CONFIG_TEST_CASE_*` in the app's `Kconfig`, set in
  `testcase.yaml`). It uses `tests/api`'s fakes, but its `sys_reboot()` fake stops the thread
  instead of `longjmp()`ing: fuz restarts from the system work queue, not the test's thread.
  native_sim's time is simulated in tests, so the sleeps take no real time.
- `tests/smp/`: the SMP transport, the restart handshake and the rejected image state writes with
  the real mcumgr (its os echo and os reset); an accepted reset would restart after
  `CONFIG_MCUMGR_GRP_OS_RESET_MS`, set longer than the tests take. mcumgr's image management needs
  MCUboot, so a fake image group with only the state command takes its place, and
  `boot_is_img_confirmed()` is an FFF fake (not `tests/api`'s fakes: this app has the real
  `sys_reboot()`). Built once per confirm mode that matters (`testcase.yaml`). `src/client.c` is a
  small SMP client that makes requests and checks the responses; `src/test_smp.c` has the suite.
  `fuz_init()` succeeds once per program, so what comes before it is tried in the suite's setup.
- `tests/upload/`: `fuz_erase_stale_tlvs()` on native_sim's simulated flash (4 KB sectors) and its
  `slot1_partition`, through the real flash map, as mcumgr's progressive erase writes it: a stopped
  upload over an earlier copy of the same image holds no image, and only the TLVs' sectors are
  erased; and `fuz_max_upload_size()` with slots built on the same flash device. The hook on
  mcumgr's `DFU_CHUNK` needs mcumgr's image management, which needs MCUboot, so it is not run here;
  it has been run on a Nucleo with P02's hardware test (case 2.1: *image test* after a stopped upload
  refused with `rc 8`; case 3.6: an upload over MCUboot's limit refused at its first request with
  `rc 3`). `boot_is_img_confirmed()` is an FFF fake.
- CI (`.github/workflows/ci.yml`), on every push, two jobs: `format-check` runs
  `tools/clang-format/check.sh`; `tests` runs `tools/setup.sh`, then `west twister -T tests -p
  native_sim --outdir twister-out --inline-logs`, and uploads the report `twister-out/twister.xml`
  as an artifact (kept 3 days).
- Which changes need tests, and when to run them: see `docs/contributor/contributing.md`.

> TODO: tests on real boards (hardware-in-the-loop), and tests that build for board targets.

## Security & Compliance

- No secrets in the repository, and none are needed to build or test.
- License: MIT ([LICENSE](LICENSE)), copyright the fuz contributors. Every source file starts with
  `SPDX-License-Identifier: MIT` in a comment, and so does a new one.
- Signing keys for MCUboot images: the product's own choice and custody, not fuz's; see
  [docs/user/signing.md](docs/user/signing.md).

> TODO: dependency scanning (none set up; dependencies are pinned in `west.yml`).

## Agent Guardrails

- **Keep the documentation current, in one place.** Whenever a change affects what this file
  describes (structure, commands, conventions), update `AGENTS.md` in the same pull request;
  decisions, scope and open questions go in `docs/decisions.md`, status and goals in `README.md`,
  how we work in `docs/contributor/contributing.md`. Write each rule in one file only and link to
  it from the others. Keep it short: replace outdated text instead of adding history.
- Follow `docs/contributor/contributing.md` for branches, pull requests, commits and tests.
- Never commit or edit generated or fetched files: `.venv/`, `.west/`, `deps/`, `build*/`,
  `twister-out*/`, `flash.bin`.
- Keep the module product-neutral: no product, board or customer names in code or commits; in the
  documentation, only non-secret products, as examples.
- Do not add functions to the public C API without agreement in a reviewed pull request: the API is
- Do not add functions to the public C API without agreement in a reviewed pull request.
- Do not invent facts: if something is not in the repository or was not tested, say so.

## Extensibility Hooks

What a product can set or connect to change how the module works.

| Hook | Where | Effect |
|---|---|---|
| `CONFIG_FUZ` | `Kconfig` | Builds the module into the application |
| `CONFIG_FUZ_SMP` | `Kconfig` | Builds in the SMP transport; on by default with MCUboot |
| `fuz_init()`'s write function | `include/fuz/fuz.h` (`fuz_write_fn`) | Where fuz writes SMP responses |
| `CONFIG_FUZ_LOG_LEVEL` | `Kconfig` (Zephyr's log template) | The module's log level; *Default* follows `CONFIG_LOG_DEFAULT_LEVEL` (see `docs/user/setup.md`) |
| `CONFIG_FUZ_CONFIRM_AT_BOOT`, `_BY_PRODUCT`, `_BY_CLIENT`, `_BY_ANY` | `Kconfig` (a choice) | Who confirms a new image (see `docs/decisions.md`) |
| `CONFIG_FUZ_CONFIRM_TIMEOUT_MS` | `Kconfig` | Restart without confirm, so MCUboot reverts, if nothing confirms in time |
| `CONFIG_FUZ_RESET_READY_TIMEOUT_MS` | `Kconfig` | The product's time to get ready for a restart |
| `CONFIG_FUZ_BOARD_CHECK` | `Kconfig` | Erase an uploaded image for another board; on with mcumgr's image management |
| `CONFIG_FUZ_REFUSE_DOWNGRADE` | `Kconfig` | Refuse to install an image older than the running one; off by default |
| `CONFIG_MCUBOOT_EXTRA_IMGTOOL_ARGS` | The product's `prj.conf` (Zephyr's option, fuz's default) | Must keep `--custom-tlv 0xa0 <board target>` with the board check (see `docs/user/signing.md`) |
| `CONFIG_MCUMGR_GRP_IMG_TOO_LARGE_CHECK` | The product's `prj.conf` (Zephyr's choice, fuz's default `_SYSBUILD`) | How mcumgr checks an upload's size at its first request (see `docs/user/setup.md`) |
| `ZEPHYR_EXTRA_MODULES` | The product's `CMakeLists.txt` | How a product finds the module as a git submodule |

## Further Reading

- [README.md](README.md) – what the module is, and the folder layout.
- [docs/user/setup.md](docs/user/setup.md) – adding the module to a product.
- [docs/user/smp-buffer.md](docs/user/smp-buffer.md) – choosing the SMP buffer size.
- [docs/user/signing.md](docs/user/signing.md) – choosing a signature type, the key and the
  board-check TLV.
- [docs/contributor/development.md](docs/contributor/development.md) – building and testing the
  module on its own.
- [docs/contributor/contributing.md](docs/contributor/contributing.md) – branches, pull requests,
  review, commits and tests.
- [docs/decisions.md](docs/decisions.md) – decisions so far, the scope and open decisions.
