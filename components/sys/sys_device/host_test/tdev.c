/**
 * @file tdev.c
 * @brief tdev, the sys_device suite's full test driver: every op of the test contracts, RESET, its own ops, resources,
 *        uses and a call in create(). Each hook and op writes the spy (devtest.h) and fails as tspy_fail says.
 */
#include "devtest.h"
#include "sys_device_slots_internal.h"

SYS_DEVICE_TYPE_DECLARE(TDEV, 0x7F01)
_Static_assert(TDEV_TYPE == TDEV_TYPE_ID, "devtest.h names the type");

/** @brief The driver's struct. */
typedef struct {
  uint8_t id;
  uint16_t level[2];
  uint16_t ti;
  sys_device_res_t res[3];
} tdev_t;

#define SYS_DEVICE_CTX tdev_t

/** @brief Notes what the device sees now. */
static void see(const tdev_t* c, uint16_t v, uint8_t ch) {
  tspy_seen[c->id] = (tspy_seen_t){.self = sys_device_self(), .caller = sys_device_caller(),
                                   .gen = sys_device_gen(c->id), .suspended = sys_device_self_suspended(),
                                   .zeroed = tspy_seen[c->id].zeroed, .v = v, .ch = ch,
                                   .unlocked = tspy_seen[c->id].unlocked};
}

/** @brief A tdev's failure: ERR_T_LOW{a = id} when tspy_fail[id] has `what`. */
static err_h fail_if(uint8_t id, uint8_t what) {
  return (tspy_fail[id] & what) != 0u ? ERR_NEW(ERR_T_LOW, .a = id) : NULL;
}

/** @brief A resource's release: `arg` is id * 10 + k. */
static err_h release(void* arg) {
  const uint8_t tag = (uint8_t)(uintptr_t)arg;
  tspy_log('L', tag);
  return (tspy_fail[tag / 10u] & FAIL_RELEASE) != 0u ? ERR_NEW(ERR_T_LOW, .a = tag) : NULL;
}

OP_DECLARE_READ(TC, OP_LEVEL) {
  see(c, 0, args->ch);
  return CMD_REPLY(TC, OP_LEVEL, .ch = args->ch, .v = c->level[args->ch & 1u]);
}

OP_DECLARE_WRITE(TC, OP_LEVEL) {
  tspy_log('W', c->id);
  see(c, args->v, args->ch);
  ERR_TRY(fail_if(c->id, FAIL_LEVEL));
  c->level[args->ch & 1u] = args->v;
  return NULL;
}

OP_DECLARE_WRITE(TC, OP_ALWAYS) {
  tspy_log('A', c->id);
  see(c, args->v, 0);
  return NULL;
}

OP_DECLARE_WRITE(TC, OP_LOCAL) {
  *args->p = c->id;
  return NULL;
}

OP_DECLARE_WRITE(TC, OP_SLOW) {
  see(c, args->ms, 0);
  vTaskDelay(pdMS_TO_TICKS(args->ms));
  tspy_log('N', c->id);
  return fail_if(c->id, FAIL_LEVEL);
}

OP_DECLARE_WRITE(TC, OP_HOLD) {
  tspy_log('H', c->id);
  vTaskDelay(pdMS_TO_TICKS(args->ms));
  return NULL;
}

OP_DECLARE_WRITE(TC, OP_CALL) {
  see(c, args->op, args->target);
  if (args->dir == TC_CALL_STEP) {
    return sys_device_step(args->target, sys_device_gen(args->target), args->op);
  }
  return sys_device_call(args->target, args->dir, args->op, (cmd_in_t){.data = args->data, .len = args->len}, out);
}

OP_DECLARE_READ(TC, OP_DIRECT) {
  return CMD_REPLY(TC, OP_DIRECT, .v = c->id);
}

OP_DECLARE_READ(TI, OP_SET) {
  return CMD_REPLY(TI, OP_SET, .v = c->ti);
}

OP_DECLARE_WRITE(TI, OP_SET) {
  see(c, args->v, 0);
  c->ti = args->v;
  return NULL;
}

OP_DECLARE_WRITE(TI, OP_BYTE) {
  see(c, args->v, 0);
  return NULL;
}

OP_DECLARE_WRITE(CONTRACT_SYS_DEVICE, OP_RESET) {
  tspy_log('X', c->id);
  see(c, 0, 0);
  ERR_TRY(fail_if(c->id, FAIL_RESET));
  c->level[0] = 0;
  c->level[1] = 0;
  return NULL;
}

OP_DECLARE_WRITE(OWN_TDEV, OP_TICK) {
  tspy_log('T', c->id);
  see(c, 0, 0);
  return fail_if(c->id, FAIL_LEVEL);
}

OP_DECLARE_WRITE(OWN_TDEV, OP_EVENT) {
  tspy_log('E', c->id);
  see(c, args->v, 0);
  return NULL;
}

OP_DECLARE_WRITE(OWN_TDEV, OP_PUBLISH) {
  for (uint8_t i = 0; i < args->v; i++) {
    ERR_TRY(SYS_EVENT_PUBLISH(TEV_EV_HIT, c->id, 0, .id = c->id));
  }
  return fail_if(c->id, FAIL_LEVEL);
}

OP_DECLARE_WRITE(OWN_TDEV, OP_USE) {
  return sys_device_use(c->id, args->v);
}

OP_DECLARE_WRITE(OWN_TDEV, OP_PLAIN) {
  tspy_log('P', c->id);
  see(c, 0, 0);
  return NULL;
}

static err_h create(uint8_t id, tdev_t* c, const tdev_cfg_t* cfg) {
  bool zeroed = true;
  for (uint32_t i = 0; i < sizeof *c; i++) {
    zeroed = zeroed && ((const uint8_t*)c)[i] == 0u;
  }
  c->id = id;
  tspy_log('C', id);
  if (tspy_create_latches) {
    sys_device_safe_set(true);
  }
  tspy_seen[id].zeroed = zeroed;
  see(c, 0, 0);
  for (uint8_t k = 0; k < cfg->res && k < 3u; k++) {
    ERR_TRY(sys_device_res_add(id, &c->res[k], release, (void*)(uintptr_t)(id * 10u + k)));
  }
  if (cfg->use != SYS_DEVICE_ID_NONE) {
    ERR_TRY(sys_device_use(id, cfg->use));
  }
  if (cfg->need != SYS_DEVICE_ID_NONE) {
    ERR_TRY(sys_device_require_op(id, cfg->need, TC_OP_LEVEL, CMD_DIR_WRITE));
  }
  if (cfg->call != SYS_DEVICE_ID_NONE) {
    ERR_TRY(level_w(cfg->call, 0, id));
  }
  return fail_if(id, FAIL_CREATE);
}

static err_h suspend(tdev_t* c) {
  tspy_log('S', c->id);
  see(c, 0, 0);
  if (tspy_suspend_ms != 0u) {
    vTaskDelay(pdMS_TO_TICKS(tspy_suspend_ms));
  }
  const uint8_t target = tspy_suspend_calls[c->id];
  if (target != SYS_DEVICE_ID_NONE) {
    err_free(tspy_suspend_call_err[c->id]);
    tspy_suspend_call_err[c->id] = level_w(target, 0, 1);
  }
  return fail_if(c->id, FAIL_SUSPEND);
}

static err_h resume(tdev_t* c) {
  tspy_log('R', c->id);
  if (tspy_resume_latches) {
    sys_device_safe_set(true);
  }
  see(c, 0, 0);
  return fail_if(c->id, FAIL_RESUME);
}

static const sys_device_op_t k_ops[] = {
    OP_ENTRY(TC, OP_LEVEL),         OP_ENTRY_W(TC, OP_ALWAYS),         OP_ENTRY_W(TC, OP_LOCAL),
    OP_ENTRY_W(TC, OP_SLOW),        OP_ENTRY_W(TC, OP_HOLD),           OP_ENTRY_W(TC, OP_CALL),
    OP_ENTRY_R(TC, OP_DIRECT),      OP_ENTRY(TI, OP_SET),              OP_ENTRY_W(TI, OP_BYTE),
    OP_ENTRY_W(CONTRACT_SYS_DEVICE, OP_RESET),
    OP_ENTRY_W(OWN_TDEV, OP_TICK),  OP_ENTRY_W(OWN_TDEV, OP_EVENT),    OP_ENTRY_W(OWN_TDEV, OP_PUBLISH),
    OP_ENTRY_W(OWN_TDEV, OP_USE),   OP_ENTRY_W(OWN_TDEV, OP_PLAIN),
};

static bool has_op(const tdev_t* c, uint16_t op) {
  if (sys_device_slot_try_lock(c->id, op)) {
    sys_device_slot_unlock(c->id);
    tspy_seen[c->id].unlocked = true;
  }
  return true;
}

SYS_DEVICE_TYPE_DEFINE_HAS_OP(TDEV, tdev_cfg_t, create, suspend, resume, k_ops, has_op)
