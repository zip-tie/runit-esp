/**
 * @file sys_data_provider.h
 * @brief The board's providers (sys_data_provider.md): the ways bytes leave and enter (a UART, a BLE link, the
 * console), each one a stream port of the data matrix. Its control plane is the router only (root key
 * MODULE_ID_PROVIDER 0x2B, contract_provider.json); in C code makes and removes the providers of what the board has,
 * and reads a provider's state.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "errors.h"
#include "sys_data_provider_errors.h"
#include "sys_data_provider_id.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Provider driver types (u8 wire identifier in CREATE / LIST). */
//#ref-enum @alias Provider Type
typedef enum sys_data_provider_type_e : uint8_t {
  SYS_DATA_PROVIDER_TYPE_UART        = 1,  //@alias UART @description UART bridge provider
  SYS_DATA_PROVIDER_TYPE_BLE         = 2,  //@alias Bluetooth LE @description BLE link provider
  SYS_DATA_PROVIDER_TYPE_MQTT        = 3,  //@alias MQTT @description MQTT topic provider
  SYS_DATA_PROVIDER_TYPE_CONSOLE     = 4,  //@alias Console @description Board UART/USB-JTAG console
  SYS_DATA_PROVIDER_TYPE_BLE_CENTRAL = 5,  //@alias Bluetooth LE (central) @description Outgoing BLE link to another board
} sys_data_provider_type_e;

/** @brief No provider (the id of a call that names none, e.g. LIST). */
//#ref-defines provider_id @alias Provider id @prefix SYS_DATA_PROVIDER_ID_
#define SYS_DATA_PROVIDER_ID_NONE 0xFFu  //@alias None @description The id of a call that names no provider (LIST)

/** @brief CREATE's [flags u8]. SYSTEM: the board's own provider, it can't be removed. */
#define SYS_DATA_PROVIDER_CREATE_SYSTEM 0x01u

/** @brief Provider state bits (filled by the driver inside create() and sys_data_provider_set_up()). */
//#ref-enum @alias Provider state
typedef enum sys_data_provider_state_e : uint8_t {
  SYS_DATA_PROVIDER_STATE_SYSTEM = 1u << 0,  //@alias System @description The board's own: not removed
  SYS_DATA_PROVIDER_STATE_WIRED  = 1u << 1,  //@alias Wired @description Connection realised by cable - low latency
  SYS_DATA_PROVIDER_STATE_UP     = 1u << 2,  //@alias Up @description It delivers frames now
  SYS_DATA_PROVIDER_STATE_FRAMED = 1u << 3,  //@alias Framed @description Its driver carries a whole CMD_FRAME_MAX frame; else raw
} sys_data_provider_state_e;

/**
 * @brief A provider's state bits (SYS_DATA_PROVIDER_STATE_*). Any task, no wait.
 * @param[in] id The provider's id
 * @return Its state; 0 when there is no such provider
 */
sys_data_provider_state_e sys_data_provider_state(uint8_t id);

/**
 * @brief Makes provider `id`: its slot, the driver's create, its port in the data matrix. Any task that may wait on the
 * registry's lock, not the event task of the device it follows.
 * @param id       The provider ID.
 * @param type_id  sys_data_provider_type_e.
 * @param system   true: the board's own (SYS_DATA_PROVIDER_STATE_SYSTEM), not removed.
 * @param cfg      The driver's cfg.
 * @param cfg_len  Its size, the type's cfg size.
 * @return NULL; ERR_PROV_TYPE_UNKNOWN, ERR_CMD_BAD_LEN, ERR_PROV_ID_TAKEN, ERR_FULL, the
 *         driver's create error, the data matrix's
 */
MUST_USE err_h sys_data_provider_create(uint8_t id, sys_data_provider_type_e type_id, bool system, const void* cfg,
                                        uint32_t cfg_len);

/**
 * @brief Removes provider `id`: its port out of the data matrix, then its driver, after the call into it in flight.
 * @param id  The provider ID.
 * @return NULL; ERR_PROV_NOT_FOUND, ERR_PROV_SYSTEM
 */
MUST_USE err_h sys_data_provider_remove(uint8_t id);

#ifdef __cplusplus
}
#endif
