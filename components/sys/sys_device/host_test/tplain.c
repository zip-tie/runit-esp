/**
 * @file tplain.c
 * @brief tplain, the sys_device suite's small test driver: no RESET, the LEVEL read only (and left out by has_op when
 *        it is wired without it), the ALWAYS write. Its hooks write the spy in lowercase (devtest.h).
 */
#include "devtest.h"

SYS_DEVICE_TYPE_DECLARE(TPLAIN, 0x7F02)
_Static_assert(TPLAIN_TYPE == TPLAIN_TYPE_ID, "devtest.h names the type");

/** @brief The driver's struct. */
typedef struct {
  uint8_t id;
  uint8_t no_level;
} tplain_t;

#define SYS_DEVICE_CTX tplain_t

OP_DECLARE_READ(TC, OP_LEVEL) {
  value->ch = args->ch;
  value->v = TPLAIN_LEVEL;
  return NULL;
}

OP_DECLARE_WRITE(TC, OP_ALWAYS) {
  tspy_log('a', c->id);
  return NULL;
}

static err_h create(uint8_t id, tplain_t* c, const tplain_cfg_t* cfg) {
  c->id = id;
  c->no_level = cfg->no_level;
  tspy_seen[id].v = cfg->no_level;
  tspy_log('c', id);
  return NULL;
}

static err_h suspend(tplain_t* c) {
  tspy_log('s', c->id);
  return NULL;
}

static err_h resume(tplain_t* c) {
  tspy_log('r', c->id);
  return NULL;
}

static bool has_op(const tplain_t* c, uint16_t op) {
  return !(op == TC_OP_LEVEL && c->no_level != 0u);
}

static const sys_device_op_t k_ops[] = {OP_ENTRY_R(TC, OP_LEVEL), OP_ENTRY_W(TC, OP_ALWAYS)};

SYS_DEVICE_TYPE_DEFINE_HAS_OP(TPLAIN, tplain_cfg_t, create, suspend, resume, k_ops, has_op)
