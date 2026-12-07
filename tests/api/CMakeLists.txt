# Ztest: fuz's C API on native_sim, with FFF fakes of the MCUboot functions it calls (run with
# Twister, see docs/contributor/development.md). One file per area of the API, one test suite per
# file.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(fuz_test_api)

target_sources(app PRIVATE
    src/fakes.c
    src/test_api.c
    src/test_board.c
    src/test_confirm.c
    src/test_pending.c
    src/test_revert.c
    src/test_version.c
)

# MCUboot's image format (bootutil/image.h), to write images into the fake slot 1
target_link_libraries(app PRIVATE MCUBOOT_BOOTUTIL)

# fuz_internal.h, for the function the tests call directly
target_include_directories(app PRIVATE ../../src)
