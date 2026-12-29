# The simulated hardware under the drivers (sim.h): the ESP-IDF calls that the firmware's drivers make, and nothing else of
# ESP-IDF, end here at link time. The firmware's own sources are built as they are.
# WHOLE_ARCHIVE: the simulation starts itself (ESP_SYSTEM_INIT_FN) and nothing references it.
file(GLOB srcs RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}" "sim_*.c")
idf_component_register(
    SRCS ${srcs}
    INCLUDE_DIRS "."
    REQUIRES errors utils sys_io_contract
    LDFRAGMENTS "sim_hw.lf"
    PRIV_REQUIRES time cmd sys_device sys_event sys_display_contract esp_driver_gpio esp_driver_ledc
                  esp_driver_i2c esp_driver_rmt esp_driver_spi esp_driver_uart esp_adc esp_system
    WHOLE_ARCHIVE
)
foreach(f
        sys_device_registry_create sys_device_slot_uninstall esp_gpio_fast_low esp_gpio_fast_high esp_gpio_pulse
        esp_gpio_edges lv_timer_handler
        i2c_new_master_bus i2c_del_master_bus i2c_master_bus_reset i2c_master_probe i2c_master_bus_add_device
        i2c_master_bus_rm_device i2c_master_transmit i2c_master_receive i2c_master_transmit_receive
        i2c_master_multi_buffer_transmit
        gpio_config gpio_reset_pin gpio_set_level gpio_get_level gpio_set_direction gpio_set_pull_mode gpio_set_intr_type
        gpio_install_isr_service gpio_isr_handler_add gpio_isr_handler_remove
        ledc_timer_config ledc_channel_config ledc_bind_channel_timer ledc_set_duty ledc_update_duty ledc_stop
        ledc_timer_pause
        adc_continuous_new_handle adc_continuous_config adc_continuous_start adc_continuous_stop adc_continuous_deinit
        adc_continuous_read adc_cali_create_scheme_curve_fitting adc_cali_delete_scheme_curve_fitting
        adc_cali_create_scheme_line_fitting adc_cali_delete_scheme_line_fitting
        adc_cali_raw_to_voltage
        spi_bus_initialize spi_bus_free spi_bus_add_device spi_bus_remove_device spi_device_polling_transmit
        spi_device_queue_trans spi_device_get_trans_result
        rmt_new_tx_channel rmt_del_channel rmt_enable rmt_disable rmt_tx_register_event_callbacks rmt_transmit
        rmt_tx_wait_all_done rmt_new_simple_encoder rmt_del_encoder
        uart_driver_install uart_driver_delete uart_is_driver_installed uart_param_config _uart_set_pin6
        uart_set_rx_timeout uart_set_always_rx_timeout uart_tx_chars uart_wait_tx_done uart_read_bytes uart_flush_input
        uart_set_rx_full_threshold uart_set_baudrate uart_set_hw_flow_ctrl uart_disable_rx_intr)
    target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=${f}")
endforeach()
