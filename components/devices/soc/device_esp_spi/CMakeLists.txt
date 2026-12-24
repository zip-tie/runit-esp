include("${CMAKE_CURRENT_LIST_DIR}/../../device.cmake")
runit_device(
    SRCS "device_esp_spi.c"
    PRIV_REQUIRES errors utils cmd sys_device sys_spi_contract sys_io_contract esp_driver_spi
)
