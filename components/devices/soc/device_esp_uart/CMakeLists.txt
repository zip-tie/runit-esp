include("${CMAKE_CURRENT_LIST_DIR}/../../device.cmake")
runit_device(
    SRCS "device_esp_uart.c"
    PRIV_REQUIRES errors time mem utils cmd link_txq link_frame sys_device sys_io_contract sys_event sys_uart_contract uart_fifo esp_driver_uart esp_driver_gpio esp_ringbuf
)
