# The firmware's composition (RUNIT.MD): the boot order, the board's own devices, providers and streams, the error sink.
# The devices are linked WHOLE_ARCHIVE by their own CMake: listing them here is what puts them in the image.
idf_component_register(
    SRCS "runit.c" "connectivity/data_matrix_setup.c"
    INCLUDE_DIRS "."
    PRIV_INCLUDE_DIRS "connectivity"
    PRIV_REQUIRES errors time mem utils cmd router router_queue timer board_id nvs_store package sys_actions sys_board sys_data_provider
                  provider_console provider_uart sys_ble provider_ble sys_wifi sys_mqtt provider_mqtt sys_session sys_system sys_event sys_event_stream
                  data_matrix sys_log sys_update sys_watch sys_device_remote sys_device_package sys_device sys_device_event_contract sys_device_timer sys_device_router
                  sys_device_policy sys_io_contract sys_power_contract sys_sensor_contract sys_hbridge_contract sys_power_manager sys_i2c_contract sys_spi_contract sys_display_contract sys_render sys_screen
                  device_esp_gpio device_esp_i2c device_esp_uart device_esp_spi device_esp_led_strip device_dc_motor device_testdev
                  device_pca9685 device_tca6424a
                  vm_core vm_blocks vm_screen_adapter log
)
