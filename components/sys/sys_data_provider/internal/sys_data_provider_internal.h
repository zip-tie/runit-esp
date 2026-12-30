/**
 * @file sys_data_provider_internal.h
 * @brief The seam between the registry (sys_data_provider.c: the slots, the locks, the lifecycle) and its router
 * (router/sys_data_provider_router.c: the wire format). Not on the component's public include path.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "cmd.h"
#include "errors.h"
#include "sys_data_provider_driver.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief One provider as the registry has it now. */
typedef struct {
  uint8_t id;     /**< Provider ID */
  sys_data_provider_type_e type;
  sys_data_provider_state_e state;
} sys_data_provider_row_t;

/**
 * @brief The providers now.
 * @param rows  Room for CONFIG_SYS_DATA_PROVIDER_MAX rows.
 * @return How many rows are written.
 */
uint32_t sys_data_provider_list(sys_data_provider_row_t* rows);

/**
 * @brief Runs a driver's own op on provider `id`, one call into the driver at a time.
 * @param id   The provider ID.
 * @param dir  CMD_DIR_READ or CMD_DIR_WRITE.
 * @param op   SYS_DATA_PROVIDER_OWN_OP(n).
 * @param in   Its args.
 * @param out  Its answer.
 * @return The op's; ERR_PROV_NOT_FOUND, ERR_PROV_UNKNOWN_OP (no such op or side)
 */
MUST_USE err_h sys_data_provider_own_op(uint8_t id, cmd_dir_e dir, uint16_t op, cmd_in_t in, cmd_out_t* out);

#ifdef __cplusplus
}
#endif
