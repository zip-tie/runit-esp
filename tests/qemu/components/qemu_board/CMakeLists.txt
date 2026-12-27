# What QEMU lacks of the board, replaced at link time (qemu_board.c, qemu_cache.c), and the heap's numbers for the tests
# (qemu_heap.c): the firmware's own sources are built as they are.
# WHOLE_ARCHIVE: qemu_heap.c registers its router (ROUTER_MODULE_REGISTER) and nothing references it.
idf_component_register(
    SRCS "qemu_board.c" "qemu_cache.c" "qemu_heap.c"
    PRIV_REQUIRES errors cmd router utils sys_ble bt esp_hal_ana_conv esp_wifi heap esp_mm soc
    WHOLE_ARCHIVE
)
foreach(f adc_hal_self_calibration sys_ble_stack_init sys_ble_stack_add_boot sys_ble_stack_run sys_ble_stack_add
          sys_ble_stack_delete sys_ble_stack_notify sys_ble_stack_terminate esp_wifi_init)
    target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=${f}")
endforeach()
if(IDF_TARGET STREQUAL "esp32s3")
    target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_cache_msync")
endif()
