/**
 * @file ti2c_bus.h
 * @brief ti2c, the suite's I2C bus (ti2c_bus.c): one chip with registers, whatever its address. Suites of drivers with
 *        a chip on I2C use it as well.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "sys_i2c_contract.h"

/** @brief Its type; it has no create struct. */
#define TI2C_BUS_TYPE_ID 0x7F24u

extern uint32_t ti2c_attach_calls;
extern uint32_t ti2c_detach_calls;
extern uint32_t ti2c_xfer_calls;
extern uint8_t ti2c_last_addr;
extern uint32_t ti2c_last_speed;
/** @brief ATTACH / XFER fail with ERR_I2C_NO_ACK and change nothing. */
extern bool ti2c_attach_fail;
extern bool ti2c_xfer_fail;
/** @brief A write of this register fails (ERR_I2C_NO_ACK) and changes nothing, once `ti2c_fail_skip` more have worked;
 *         -1: none. */
extern int32_t ti2c_fail_reg;
extern uint32_t ti2c_fail_skip;
/** @brief The chip's registers, `ti2c_reg_size` bytes each (1; 2 for a chip with 16-bit registers). */
extern uint8_t ti2c_regs[512];
extern uint8_t ti2c_reg_size;
/** @brief Called after each register write, with the first register: a test gives a register the chip's own behaviour
 *         here (a bit that a 0 does not clear). NULL: plain registers. */
extern void (*ti2c_after_write)(uint8_t reg);
/** @brief The same after each register read (a flag that a read clears). */
extern void (*ti2c_after_read)(uint8_t reg);
/** @brief The registers written, in order, one byte each (the first of a burst); kept up to its size. */
extern uint8_t ti2c_written[64];
extern uint32_t ti2c_writes;
extern uint8_t ti2c_last_tx[80];
extern size_t ti2c_last_tx_len;
/** @brief A chip with frames of its own (an opcode before the register): the test's model takes every transfer, what is
 *         written in `tx` and the read in `rx`, in place of the registers above. NULL: the registers. */
extern err_h (*ti2c_chip)(const uint8_t* tx, size_t n, uint8_t* rx, size_t rn);
/** @brief What a read without a register answers. */
extern uint8_t ti2c_rx_fill[32];

/** @brief Clears the calls, the failures and the registers (1 byte each again). */
void ti2c_reset(void);
