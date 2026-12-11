# SPDX-License-Identifier: MIT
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

# Images signed by MCUboot's imgtool, as a product's build signs them, so that the board check is
# tested against imgtool's format and not only the tests' own (src/test_board.c). Unsigned (no key):
# the TLVs are the same, with a SHA-256 instead of a signature.
set(fuz_imgtool ${ZEPHYR_MCUBOOT_MODULE_DIR}/scripts/imgtool.py)
set(fuz_signed_dir ${CMAKE_CURRENT_BINARY_DIR}/signed)
set(fuz_code ${fuz_signed_dir}/code.bin)
file(WRITE ${fuz_code} "Code of a test image for fuz's board check.\n")

function(fuz_signed_image name)
  set(image ${fuz_signed_dir}/${name}.bin)
  # As the tests' slot 1: four sectors of 512 bytes, a header of IMAGE_HEADER_SIZE (0x20) bytes.
  add_custom_command(OUTPUT ${image}
    COMMAND ${PYTHON_EXECUTABLE} ${fuz_imgtool} sign --header-size 0x20 --pad-header
            --slot-size 2048 --max-sectors 4 --align 4 --version 1.2.3 ${ARGN} ${fuz_code} ${image}
    DEPENDS ${fuz_code} ${fuz_imgtool}
    COMMENT "imgtool: signing ${name}.bin")
  generate_inc_file_for_target(app ${image} ${ZEPHYR_BINARY_DIR}/include/generated/${name}.inc)
endfunction()

fuz_signed_image(signed_this_board --custom-tlv ${CONFIG_FUZ_BOARD_TLV} ${CONFIG_BOARD_TARGET})
fuz_signed_image(signed_other_board --custom-tlv ${CONFIG_FUZ_BOARD_TLV} other_board/other_soc)
fuz_signed_image(signed_no_board)
