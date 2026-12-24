include("${CMAKE_CURRENT_LIST_DIR}/../provider.cmake")
set(_console_requires cmd errors link_txq link_frame sys_data_provider uart_fifo utils esp_driver_uart esp_hw_support)
if(NOT IDF_TARGET STREQUAL "esp32")
    list(APPEND _console_requires esp_driver_usb_serial_jtag)
endif()
runit_provider(
    SRCS "provider_console.c"
    INCLUDE_DIRS "."
    PRIV_REQUIRES ${_console_requires}
)
