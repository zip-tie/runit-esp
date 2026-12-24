/**
 * @file tdisp.c
 * @brief tdisp, the suite's display test driver (disptest.h): BACKLIGHT and ORIENTATION both sides, FLUSH; each keeps
 *        what it got in tdisp_seen and fails when the test says so.
 */
#include "disptest.h"

SYS_DEVICE_TYPE_DECLARE(TDISP, 0x7F51)
_Static_assert(TDISP_TYPE == TDISP_TYPE_ID, "disptest.h names the type");

tdisp_seen_t tdisp_seen[SYS_DEVICE_COUNT];

/** @brief The driver's struct. */
typedef struct {
  uint8_t id;
} tdisp_t;

#define SYS_DEVICE_CTX tdisp_t

/** @brief The op's failure, when the test set it. */
static err_h fail_if(const tdisp_t* c) {
  return tdisp_seen[c->id].fail ? ERR_NEW(ERR_T_LOW, .a = c->id) : NULL;
}

OP_DECLARE_READ(CONTRACT_DISPLAY, OP_BACKLIGHT) {
  ERR_TRY(fail_if(c));
  return CMD_REPLY(CONTRACT_DISPLAY, OP_BACKLIGHT, .brightness_duty = tdisp_seen[c->id].brightness_duty);
}

OP_DECLARE_WRITE(CONTRACT_DISPLAY, OP_BACKLIGHT) {
  ERR_TRY(fail_if(c));
  tdisp_seen[c->id].writes++;
  tdisp_seen[c->id].brightness_duty = args->brightness_duty;
  return NULL;
}

OP_DECLARE_READ(CONTRACT_DISPLAY, OP_ORIENTATION) {
  ERR_TRY(fail_if(c));
  return CMD_REPLY(CONTRACT_DISPLAY, OP_ORIENTATION, .orientation = tdisp_seen[c->id].orientation);
}

OP_DECLARE_WRITE(CONTRACT_DISPLAY, OP_ORIENTATION) {
  ERR_TRY(fail_if(c));
  tdisp_seen[c->id].writes++;
  tdisp_seen[c->id].orientation = args->orientation;
  return NULL;
}

OP_DECLARE_WRITE(CONTRACT_DISPLAY, OP_FLUSH) {
  ERR_TRY(fail_if(c));
  tdisp_seen[c->id].writes++;
  tdisp_seen[c->id].flush = *args;
  return NULL;
}

static err_h create(uint8_t id, tdisp_t* c, const cmd_none_t* cfg) {
  (void)cfg;
  c->id = id;
  return NULL;
}

static err_h hook(tdisp_t* c) {
  (void)c;
  return NULL;
}

static const sys_device_op_t k_ops[] = {
    OP_ENTRY(CONTRACT_DISPLAY, OP_BACKLIGHT),
    OP_ENTRY(CONTRACT_DISPLAY, OP_ORIENTATION),
    OP_ENTRY_W(CONTRACT_DISPLAY, OP_FLUSH),
};

SYS_DEVICE_TYPE_DEFINE(TDISP, cmd_none_t, create, hook, hook, k_ops)
