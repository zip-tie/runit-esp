/**
 * @file router.c
 * @brief Routing (router.h): the root table, gathered by the linker from every ROUTER_MODULE_REGISTER, and the two
 * calls that run a root entry (router_call) and a module's op (router_call_op).
 */

#include "router.h"

ERR_MODULE_DEFINE(MODULE_ID_ROUTER, ERR_ROUTER_MAP)

/** @brief The root table: every module's ROUTER_MODULE_REGISTER entry, gathered by the linker (router.lf). */
LINKER_SET_DEFINE(router_modules, router_entry_t);

err_h router_call(const router_entry_t* table, uint32_t count, void* ctx, cmd_in_t in, cmd_out_t* out) {
  ERR_CHECK(in.len > 0, ERR_ROUTER_NO_KEY);
  uint8_t key = in.data[0];
  for (uint32_t i = 0; i < count; i++) {
    if (table[i].key == key) {
      err_h err = table[i].fn(ctx, in, out);
      return err != NULL ? ERR_WRAP(err, ERR_ROUTER_KEY, .key = key) : NULL;
    }
  }
  return ERR_NEW(ERR_ROUTER_UNKNOWN_KEY, .key = key);
}

err_h router_call_op(const router_op_t* table, uint32_t count, void* ctx, cmd_in_t in, cmd_out_t* out) {
  ERR_CHECK(in.len >= 2, ERR_ROUTER_NO_KEY);  // [dir][code]
  const cmd_dir_e dir = in.data[0];
  const uint8_t code = in.data[1];
  for (uint32_t i = 0; i < count; i++) {
    if (table[i].code == code) {
      const cmd_f fn = dir == CMD_DIR_READ ? table[i].read : dir == CMD_DIR_WRITE ? table[i].write : NULL;
      err_h err = fn != NULL ? fn(ctx, (cmd_in_t){in.data + 2, in.len - 2}, out)
                             : ERR_NEW(ERR_CMD_DIRECTION, .dir = dir);
      return err != NULL ? ERR_WRAP(err, ERR_ROUTER_OP, .code = code) : NULL;
    }
  }
  return ERR_NEW(ERR_ROUTER_UNKNOWN_OP, .code = code);
}

err_h router_route(cmd_in_t in, cmd_out_t* out) {
  out->len = 0;
  err_h err = router_call(LINKER_SET_BEGIN(router_modules), LINKER_SET_COUNT(router_modules), NULL, in, out);
  if (err != NULL) {
    out->len = 0;
  }
  return err;
}
