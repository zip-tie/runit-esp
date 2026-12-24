/**
 * @file tlisten.c
 * @brief tlisten, the suite's listener driver (evctest.h): ON_EVENT and its own event ops note what they got in
 *        tl_seen; create() can subscribe the device itself. The errors test module comes from the sys_device suite's
 *        tspy.c, which this suite builds with.
 */
#include "evctest.h"

SYS_DEVICE_TYPE_DECLARE(TLISTEN, 0x7F11)
_Static_assert(TLISTEN_TYPE == TLISTEN_TYPE_ID, "evctest.h names the type");

tl_seen_t tl_seen[SYS_DEVICE_COUNT];
err_h tl_create_err[SYS_DEVICE_COUNT];
uint16_t tl_create_handle[SYS_DEVICE_COUNT];

/** @brief The driver's struct. */
typedef struct {
  uint8_t id;
} tlisten_t;

#define SYS_DEVICE_CTX tlisten_t

/** @brief Notes an event that op `what` of device `c` got. */
static err_h got(const tlisten_t* c, char what, const sys_event_t* event) {
  tl_seen_t* s = &tl_seen[c->id];
  s->hits++;
  s->what = what;
  s->self = sys_device_self();
  s->suspended = sys_device_self_suspended();
  s->task = xTaskGetCurrentTaskHandle();
  s->key = event->key;
  s->len = event->len;
  memset(s->data, 0, sizeof s->data);
  memcpy(s->data, event->data, event->len < sizeof s->data ? event->len : sizeof s->data);
  return NULL;
}

OP_DECLARE_ON_EVENT {
  return got(c, 'O', event);
}

OP_DECLARE_EVENT(OWN_TL, OP_EV) {
  return got(c, 'V', event);
}

OP_DECLARE_EVENT(OWN_TL, OP_QUIET) {
  return got(c, 'Q', event);
}

OP_DECLARE_WRITE(OWN_TL, OP_PLAIN) {
  return NULL;
}

static err_h create(uint8_t id, tlisten_t* c, const tlisten_cfg_t* cfg) {
  c->id = id;
  if (cfg->sub != 0u) {
    tl_create_err[id] = sys_device_event_subscribe(key_of(TEV_EV_HIT, SYS_EVENT_ANY_SOURCE), id,
                                                   &tl_create_handle[id]);
  }
  return NULL;
}

static err_h suspend(tlisten_t* c) {
  (void)c;
  return NULL;
}

static err_h resume(tlisten_t* c) {
  (void)c;
  return NULL;
}

static const sys_device_op_t k_ops[] = {
    OP_ENTRY_W(CONTRACT_EVENT, OP_ON_EVENT),
    OP_ENTRY_W(OWN_TL, OP_EV),
    OP_ENTRY_W(OWN_TL, OP_QUIET),
    OP_ENTRY_W(OWN_TL, OP_PLAIN),
};

SYS_DEVICE_TYPE_DEFINE(TLISTEN, tlisten_cfg_t, create, suspend, resume, k_ops)
