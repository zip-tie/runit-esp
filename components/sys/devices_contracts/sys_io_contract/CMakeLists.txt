# The IO contract: the caller's side (sys_io_contract.h: the ops, the frames, the events, the wrappers) and the driver's side
# (driver/sys_io_driver.h: pin state/checks/lock ops for a device with pins, and sys_io_claim_* for a device that uses
# another device's pin; sys_io_onewire: a 1-Wire bus on a pin).
idf_component_register(
    SRCS "sys_io_contract.c" "driver/sys_io_driver.c" "driver/sys_io_onewire.c"
    INCLUDE_DIRS "." "driver" "errors"
    REQUIRES errors cmd sys_device sys_event
    PRIV_REQUIRES utils time sys_device_event_contract
)
