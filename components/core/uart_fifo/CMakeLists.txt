# The repair of a UART's receive FIFO (uart_fifo.md): uart_fifo.h, this chip's implementation in esp/ (the registers).
idf_component_register(
    SRCS "esp/uart_fifo_esp.c"
    INCLUDE_DIRS "."
    PRIV_REQUIRES esp_driver_uart esp_hal_uart utils
)
