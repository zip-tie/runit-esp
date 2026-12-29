# What QEMU lacks of the board, replaced at link time (qemu_board.c, qemu_cache.c): the firmware's own sources are built as
# they are.
idf_component_register(
    SRCS "qemu_board.c" "qemu_cache.c"
    PRIV_REQUIRES errors sys_ble bt esp_hal_ana_conv esp_wifi esp_mm soc spi_flash
    WHOLE_ARCHIVE
)
foreach(f adc_hal_self_calibration sys_ble_stack_init sys_ble_stack_add_boot sys_ble_stack_run sys_ble_stack_add
          sys_ble_stack_delete sys_ble_stack_notify sys_ble_stack_terminate esp_wifi_init)
    target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=${f}")
endforeach()
if(IDF_TARGET STREQUAL "esp32s3")
    target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_cache_msync")
elseif(IDF_TARGET STREQUAL "esp32")
    foreach(f spi_flash_disable_interrupts_caches_and_other_cpu spi_flash_enable_interrupts_caches_and_other_cpu
              esp_rom_route_intr_matrix soc_has_cache_lock_bug)
        target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=${f}")
    endforeach()
endif()
