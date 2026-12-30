/**
 * @file sys_power_supply_contract.h
 * @brief The power mux contract, SUPPLY: 0x08xx, where 0x08 is the contract and xx its op. Two switched sources into
 * one load (the LM73100 ideal diodes that feed an H-bridge).
 *
 * At most one source is on; a change switches the old one off first and the new one on after the device's switch
 * delay, so the two are never on together.
 *
 * - SOURCE: which source feeds the load (sys_power_supply_source_e), set and read
 *
 * No events.
 *
 * @usage ERR_TRY(SYS_DEVICE_SET(mux, CONTRACT_SUPPLY, OP_SOURCE, .source = SYS_POWER_SUPPLY_B));
 */
#pragma once

#include "sys_power_supply_id.h"
#include "sys_power_contract.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Which source feeds the power mux's load (sys_power_supply_source_e). */
//#ref-enum @alias Supply Source
typedef enum sys_power_supply_source_e : uint8_t {
  SYS_POWER_SUPPLY_OFF = 0,  //@alias Off @description Output unpowered
  SYS_POWER_SUPPLY_A = 1,    //@alias Source A @description Output fed from source A
  SYS_POWER_SUPPLY_B = 2,    //@alias Source B @description Output fed from source B
} sys_power_supply_source_e;

/** @brief SOURCE args and answer */
typedef struct __attribute__((packed)) {
  sys_power_supply_source_e source;
} supply_select_args_t;

/**
 * @brief The contract, once: X(P, OP_NAME, op number, key_t, value_t, flags). Sides: SOURCE RW.
 */
#define CONTRACT_SUPPLY_OPERATIONS(X, P)                              \
  X(P, OP_SOURCE, 0x00, cmd_none_t, supply_select_args_t, 0)

SYS_DEVICE_CONTRACT_DECLARE(CONTRACT_SUPPLY, MODULE_ID_SUPPLY)

#ifdef __cplusplus
}
#endif
