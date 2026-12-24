/**
 * @file tfixed.c
 * @brief tfixed, the suite's device with fixed-function pins (iotest.h; its ops: tgpio_impl.h): no MODE, RESET,
 *        VOLTAGE, LEVELS, VOLTAGES or FAST_DRIVE.
 */
#define TGPIO_FIXED 1
#include "tgpio_impl.h"

SYS_DEVICE_TYPE_DECLARE(TFIXED, 0x7F42)
_Static_assert(TFIXED_TYPE == TFIXED_TYPE_ID, "iotest.h names the type");

static const sys_device_op_t k_ops[] = {
    OP_ENTRY(CONTRACT_IO, OP_LEVEL),
    OP_ENTRY_W(CONTRACT_IO, OP_INTR),
    SYS_IO_PINS_ENTRIES,
};

SYS_DEVICE_TYPE_DEFINE(TFIXED, tgpio_cfg_t, create, suspend, resume, k_ops)
