# SPDX-License-Identifier: MIT
# Ztest: erasing where a new upload's TLVs go (src/upload_start.c), on native_sim's simulated flash
# with its real sectors (run with Twister, see docs/contributor/development.md).

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(fuz_test_upload)

target_sources(app PRIVATE src/test_upload.c)

# MCUboot's image format (bootutil/image.h), to write images into slot 1
target_link_libraries(app PRIVATE MCUBOOT_BOOTUTIL)

# fuz_internal.h, for the functions the tests call directly
target_include_directories(app PRIVATE ../../src)
