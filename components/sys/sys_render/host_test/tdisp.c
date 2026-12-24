/**
 * @file tdisp.c
 * @brief Fake display device driver (type 0x7F41) implementing CONTRACT_DISPLAY for sys_render host tests.
 */
#include <string.h>

#include "sys_device_driver.h"
#include "sys_display_contract/sys_display_contract.h"

display_geometry_t tdisp_geom;
uint8_t tdisp_orient;
uint32_t tdisp_orient_set_calls;
uint32_t tdisp_flush_calls;
bool tdisp_flush_fail;
bool tdisp_flush_complete_sync;
display_flush_done_f tdisp_last_done;
void* tdisp_last_done_ctx;

typedef struct {
  uint8_t dummy;
} tdisp_t;

SYS_DEVICE_TYPE_DECLARE(TREND_DISP, 0x7F61)
#define SYS_DEVICE_CTX tdisp_t

OP_DECLARE_READ(CONTRACT_DISPLAY, OP_GEOMETRY) {
  (void)c, (void)args;
  return cmd_reply(out, &tdisp_geom, sizeof tdisp_geom);
}

OP_DECLARE_READ(CONTRACT_DISPLAY, OP_ORIENTATION) {
  (void)c, (void)args;
  const display_orientation_args_t a = {.orientation = tdisp_orient};
  return cmd_reply(out, &a, sizeof a);
}

OP_DECLARE_WRITE(CONTRACT_DISPLAY, OP_ORIENTATION) {
  (void)c, (void)out;
  tdisp_orient = args->orientation;
  tdisp_orient_set_calls++;
  return NULL;
}

OP_DECLARE_WRITE(CONTRACT_DISPLAY, OP_FLUSH) {
  (void)c, (void)out;
  tdisp_flush_calls++;
  ERR_CHECK(!tdisp_flush_fail, ERR_DISPLAY_FLUSH_BUSY, .id = 1);
  tdisp_last_done = args->done;
  tdisp_last_done_ctx = args->done_ctx;
  if (tdisp_flush_complete_sync && args->done != NULL) {
    args->done(args->done_ctx);
  }
  return NULL;
}

static err_h tdisp_create(uint8_t id, tdisp_t* c, const cmd_none_t* cfg) {
  (void)id, (void)c, (void)cfg;
  return NULL;
}

static err_h tdisp_hook(tdisp_t* c) {
  (void)c;
  return NULL;
}

static const sys_device_op_t k_disp_ops[] = {
    OP_ENTRY_R(CONTRACT_DISPLAY, OP_GEOMETRY),
    OP_ENTRY(CONTRACT_DISPLAY, OP_ORIENTATION),
    OP_ENTRY_W(CONTRACT_DISPLAY, OP_FLUSH),
};
SYS_DEVICE_TYPE_DEFINE(TREND_DISP, cmd_none_t, tdisp_create, tdisp_hook, tdisp_hook, k_disp_ops)
