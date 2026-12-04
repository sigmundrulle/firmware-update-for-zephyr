# The fuz module: built into the application when CONFIG_FUZ is enabled.

if(CONFIG_FUZ)
  zephyr_include_directories(include)

  zephyr_library()
  zephyr_library_sources(src/fuz.c src/image.c src/restart.c)
  zephyr_library_sources_ifdef(CONFIG_FUZ_SMP src/smp.c)
  if(CONFIG_FUZ_CONFIRM_BY_PRODUCT AND CONFIG_MCUMGR_SMP_COMMAND_STATUS_HOOKS)
    zephyr_library_sources(src/image_state.c)
  endif()
  # MCUboot's image format (bootutil/image.h)
  zephyr_library_link_libraries(MCUBOOT_BOOTUTIL)
endif()
