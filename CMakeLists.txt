# SPDX-License-Identifier: MIT
# The fuz module: built into the application when CONFIG_FUZ is enabled.

if(CONFIG_FUZ)
  zephyr_include_directories(include)

  zephyr_library()
  zephyr_library_sources(src/board_check.c src/fuz.c src/image.c src/restart.c src/upload_start.c)
  zephyr_library_sources_ifdef(CONFIG_FUZ_SMP src/smp.c)
  if((CONFIG_FUZ_CONFIRM_BY_PRODUCT OR CONFIG_FUZ_REFUSE_DOWNGRADE) AND
     CONFIG_MCUMGR_SMP_COMMAND_STATUS_HOOKS)
    zephyr_library_sources(src/image_state.c)
  endif()
  # The board check erases every image without the board target, so it must be signed into each.
  if(CONFIG_FUZ_BOARD_CHECK AND CONFIG_BOOTLOADER_MCUBOOT)
    set(fuz_board_tlv_arg "--custom-tlv ${CONFIG_FUZ_BOARD_TLV} ${CONFIG_BOARD_TARGET}")
    string(FIND " ${CONFIG_MCUBOOT_EXTRA_IMGTOOL_ARGS} " " ${fuz_board_tlv_arg} " fuz_board_tlv_at)
    if(fuz_board_tlv_at EQUAL -1)
      message(FATAL_ERROR
        "fuz: CONFIG_FUZ_BOARD_CHECK needs \"${fuz_board_tlv_arg}\" in "
        "CONFIG_MCUBOOT_EXTRA_IMGTOOL_ARGS, or every update is erased "
        "(see docs/user/signing.md)")
    endif()
  endif()
  # MCUboot's image format (bootutil/image.h)
  zephyr_library_link_libraries(MCUBOOT_BOOTUTIL)
endif()
