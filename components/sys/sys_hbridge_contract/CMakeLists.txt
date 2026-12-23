# The H-bridge contract: its table, frames and events are the header; the calls are SYS_DEVICE_SET / SYS_DEVICE_GET
# of sys_device. WHOLE_ARCHIVE: sys_hbridge_contract.c registers the error tags by a constructor; no driver calls into
# it, and the linker would drop it.
idf_component_register(
    SRCS "sys_hbridge_contract.c"
    INCLUDE_DIRS "." "errors"
    REQUIRES errors sys_device sys_event
    WHOLE_ARCHIVE
)
