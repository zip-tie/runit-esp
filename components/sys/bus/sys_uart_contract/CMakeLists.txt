# The UART contract (a port is a device) and its client (a driver on a port): sys_uart_contract.h; the line's framing
# (sys_uart_codec.h) for the ports and the console. No port is made here. WHOLE_ARCHIVE: registers the
# errors of MODULE_ID_UART even when nothing calls a client function directly.
idf_component_register(
    SRCS "sys_uart_contract.c" "sys_uart_codec.c"
    INCLUDE_DIRS "." "errors"
    REQUIRES errors cmd sys_device sys_event
    WHOLE_ARCHIVE
)
