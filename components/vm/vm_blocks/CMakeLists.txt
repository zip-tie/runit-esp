# The VM palette: the block types (VM_BLOCKS.MD). A block is one source, as a device driver: its number
# (VM_BLOCK_TYPE_DEFINE, an entry of a linker set), its state; nothing references a
# block, so the component is linked WHOLE_ARCHIVE. Only the parts blocks share have headers (the include dirs).
#
#   core/                 logic blocks (expressions, flow, state, actions, events)
#   device-contract/      one block per device contract, on one engine (vm_block_device.c)
#   device-custom-block/  a block for the own ops of one device type (device_<name>_ops.h), on the same engine
# Every source of the three folders is a part of the palette (a new one: .\build.ps1 reconfigure).
file(GLOB_RECURSE srcs RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}" "core/*.c" "device-contract/*.c" "device-custom-block/*.c")

idf_component_register(
    SRCS ${srcs}
    INCLUDE_DIRS "core/expr_core" "core/branch_core" "core/time_core" "core/message_core" "core/value_core" "device-contract"
                 "device-custom-block/led_strip"
    REQUIRES vm_core errors crc utils time random sys_event sys_device sys_session sys_watch sys_mqtt sys_ble vm_screen_adapter
             sys_io_contract sys_hbridge_contract sys_power_contract
    PRIV_REQUIRES device_dc_motor device_drv8962 device_esp_led_strip device_servo device_tps55289
    WHOLE_ARCHIVE
)

# Same reason as the core: the blocks are the hot path.
target_compile_options(${COMPONENT_LIB} PRIVATE -O2)
