/**
 * @file tgpio.c
 * @brief tgpio, the suite's device with pins (iotest.h; its ops: tgpio_impl.h), and the pin state and trace of
 *        tgpio and tfixed.
 */
#include "tgpio_impl.h"

SYS_DEVICE_TYPE_DECLARE(TGPIO, 0x7F41)
_Static_assert(TGPIO_TYPE == TGPIO_TYPE_ID, "iotest.h names the type");

tgpio_pin_t tgpio_pins[SYS_DEVICE_COUNT][8];
char tgpio_trace[512];
bool tgpio_fast_half;
bool (*tgpio_pulse)(uint8_t pin, const io_pulse_args_t* pulse);
sys_io_edges_t* tgpio_edges[8];
bool tgpio_fail_level;
bool tgpio_fail_voltage;

void tgpio_fast_low(void* ctx) {
  (void)ctx;
}

void tgpio_fast_high(void* ctx) {
  (void)ctx;
}

static const sys_device_op_t k_ops[] = {
    OP_ENTRY(CONTRACT_IO, OP_LEVEL),       OP_ENTRY_W(CONTRACT_IO, OP_MODE),     OP_ENTRY_W(CONTRACT_IO, OP_RESET),
    OP_ENTRY_W(CONTRACT_IO, OP_INTR),      OP_ENTRY(CONTRACT_IO, OP_VOLTAGE),    OP_ENTRY_R(CONTRACT_IO, OP_LEVELS),
    OP_ENTRY_W(CONTRACT_IO, OP_PWM_DUTY),  OP_ENTRY_W(CONTRACT_IO, OP_PWM_FREQ),
    OP_ENTRY_R(CONTRACT_IO, OP_VOLTAGES),  OP_ENTRY_R(CONTRACT_IO, OP_FAST_DRIVE),
    OP_ENTRY_R(CONTRACT_IO, OP_PULSE),     OP_ENTRY_W(CONTRACT_IO, OP_EDGES),
    SYS_IO_PINS_ENTRIES,
};

SYS_DEVICE_TYPE_DEFINE(TGPIO, tgpio_cfg_t, create, suspend, resume, k_ops)
