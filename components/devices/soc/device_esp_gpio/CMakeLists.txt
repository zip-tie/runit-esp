include("${CMAKE_CURRENT_LIST_DIR}/../../device.cmake")
runit_device(
    SRCS "device_esp_gpio.c" "esp_gpio_pwm.c" "esp_gpio_adc.c" "esp_gpio_fast.c" "esp_gpio_frame.c"
    PRIV_REQUIRES errors time utils cmd sys_device sys_event sys_io_contract esp_driver_gpio esp_driver_ledc esp_driver_rmt esp_adc esp_timer esp_rom esp_hw_support spi_flash
)
