include("${CMAKE_CURRENT_LIST_DIR}/../../device.cmake")
runit_device(
    SRCS "device_esp_led_strip.c" "effects/led_effects.c" "output/led_out.c"
    INCLUDE_DIRS "."
    PRIV_REQUIRES errors mem time cmd sys_device sys_io_contract sys_device_timer esp_driver_rmt
)
