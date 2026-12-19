include("${CMAKE_CURRENT_LIST_DIR}/../../device.cmake")
runit_device(
    SRCS "device_power_mux.c"
    PRIV_REQUIRES errors cmd time sys_device sys_io_contract sys_power_contract
)
