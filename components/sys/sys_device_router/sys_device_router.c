/**
 * @file sys_device_router.c
 * @brief Router handler for MODULE_ID_SYS_DEVICE: dispatches device list, lifecycle sweeps and routed device ops.
 */

#include "sys_device_router.h"

#include <string.h>

#include "sys_device.h"
#include "sys_device_hooks.h"

/**
 * @brief Tells whether the frame is a lifecycle sweep (SUSPEND, RESUME, RESET or REMOVE written to SYS_DEVICE_ID_NONE).
 * @param[in] h Decoded device router header.
 * @return true when the frame should run as sys_device_sweep().
 */
static bool is_sweep(const sys_device_router_hdr_t* h) {
  return h->id == SYS_DEVICE_ID_NONE && h->dir == CMD_DIR_WRITE &&
         (h->op == CONTRACT_SYS_DEVICE_OP_SUSPEND || h->op == CONTRACT_SYS_DEVICE_OP_RESUME ||
          h->op == CONTRACT_SYS_DEVICE_OP_RESET || h->op == CONTRACT_SYS_DEVICE_OP_REMOVE);
}

/**
 * @brief Router entry point for MODULE_ID_SYS_DEVICE; local ops (SYS_DEVICE_OP_LOCAL) are refused by
 * sys_device_call_routed().
 */
err_h sys_device_router(CMD_F_PARAMS) {
  (void)ctx;
  const uint32_t got = in.len > 0 ? in.len - 1 : 0;  // after the key
  ERR_CHECK(got >= sizeof(sys_device_router_hdr_t), ERR_CMD_BAD_LEN, .got = (uint16_t)got,
            .need = sizeof(sys_device_router_hdr_t));
  sys_device_router_hdr_t h;
  memcpy(&h, in.data + 1, sizeof(h));  // little-endian target
  ERR_CHECK(h.dir == CMD_DIR_READ || h.dir == CMD_DIR_WRITE, ERR_CMD_DIRECTION, .dir = h.dir);
  const cmd_in_t args = {.data = in.data + 1 + sizeof(h), .len = got - sizeof(h)};
  if (is_sweep(&h)) {
    return sys_device_sweep(h.op);
  }
  if (h.id == SYS_DEVICE_ID_NONE && h.dir == CMD_DIR_READ && h.op == CONTRACT_SYS_DEVICE_OP_LIST) {
    return sys_device_list(out);
  }
  return sys_device_call_routed(h.id, h.dir, h.op, args, out);
}

ROUTER_MODULE_REGISTER(MODULE_ID_SYS_DEVICE, sys_device_router)
  