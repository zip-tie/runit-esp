/**
 * @file tuser.c
 * @brief tuser, the suite's device that claims another device's pin in its create() (iotest.h): the claim its cfg
 *        names, its EDGE op the pin's event reaches, DRIVE and FAST, which use the claimed pin.
 */
#include "iotest.h"

SYS_DEVICE_TYPE_DECLARE(TUSER, 0x7F43)
_Static_assert(TUSER_TYPE == TUSER_TYPE_ID, "iotest.h names the type");

tuser_seen_t tuser_seen[SYS_DEVICE_COUNT];
sys_io_edges_t* tuser_edges;

/** @brief The driver's struct. */
typedef struct {
  uint8_t id;
  sys_io_claim_t claim;
} tuser_t;

#define SYS_DEVICE_CTX tuser_t

OP_DECLARE_EVENT(OWN_TU, OP_EDGE) {
  tuser_seen_t* s = &tuser_seen[c->id];
  s->edges++;
  s->edge_tag = event->key.tag;
  s->edge_channel = event->key.channel;
  memcpy(&s->edge_value, event->data, sizeof s->edge_value);
  return NULL;
}

OP_DECLARE_WRITE(OWN_TU, OP_DRIVE) {
  return sys_io_claim_drive(&c->claim, args->v != 0u);
}

OP_DECLARE_WRITE(OWN_TU, OP_FAST) {
  tuser_seen[c->id].fast = sys_io_claim_fast_drive(&c->claim, &tuser_seen[c->id].fast_out);
  return NULL;
}

OP_DECLARE_WRITE(OWN_TU, OP_EDGES) {
  return sys_io_claim_edges(&c->claim, tuser_edges);
}

/** @brief The claim the cfg names. */
static err_h claim(tuser_t* c, const tuser_cfg_t* cfg) {
  switch (cfg->kind) {
    case TU_OUTPUT:
      return sys_io_claim_output(c->id, &c->claim, cfg->pin, cfg->arg != 0u);
    case TU_INPUT:
      return sys_io_claim_input(c->id, &c->claim, cfg->pin, cfg->event, cfg->op, cfg->arg);
    case TU_PERIPHERAL:
      return sys_io_claim_peripheral(c->id, &c->claim, cfg->pin);
    case TU_TIMED:
      return sys_io_claim_timed(c->id, &c->claim, cfg->pin, SYS_IO_MODE_OUTPUT_OPEN_DRAIN_PULLUP, cfg->arg != 0u);
    default:
      return sys_io_claim(c->id, &c->claim, cfg->pin, (sys_io_mode_e)cfg->arg, cfg->event, cfg->op);
  }
}

static err_h create(uint8_t id, tuser_t* c, const tuser_cfg_t* cfg) {
  c->id = id;
  const err_h err = claim(c, cfg);
  tuser_seen[id].claim = c->claim;
  ERR_TRY(err);
  c->claim.keep = cfg->keep != 0u;
  return cfg->fail != 0u ? ERR_NEW(ERR_T_LOW, .a = id) : NULL;
}

static err_h suspend(tuser_t* c) {
  (void)c;
  return NULL;
}

static err_h resume(tuser_t* c) {
  (void)c;
  return NULL;
}

static const sys_device_op_t k_ops[] = {
    OP_ENTRY_W(OWN_TU, OP_EDGE),
    OP_ENTRY_W(OWN_TU, OP_DRIVE),
    OP_ENTRY_W(OWN_TU, OP_FAST),
    OP_ENTRY_W(OWN_TU, OP_EDGES),
};

SYS_DEVICE_TYPE_DEFINE(TUSER, tuser_cfg_t, create, suspend, resume, k_ops)
