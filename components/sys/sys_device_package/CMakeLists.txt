# The devices' interface for packages (package.md): what a driver that is not in the firmware may use. REQUIRES are what it
# opens to one. WHOLE_ARCHIVE: nothing references an interface.
idf_component_register(
    SRCS "sys_device_package.c"
    INCLUDE_DIRS "."
    REQUIRES package sys_device sys_device_event_contract sys_device_timer sys_event timer
             sys_io_contract sys_i2c_contract sys_spi_contract sys_uart_contract sys_hbridge_contract
             sys_power_contract sys_display_contract sys_sensor_contract
    WHOLE_ARCHIVE
)
