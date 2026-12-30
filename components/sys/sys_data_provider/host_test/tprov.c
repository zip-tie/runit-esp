/**
 * @file tprov.c
 * @brief The suite's driver types (provtest.h): TPA, with own ops, a create() that can fail and an `in` that can wait;
 *        TPB, with none. Both log their calls into tprov_trace and what they saw into tprov_seen.
 */
#include <stdio.h>

#include "host_packet.h"
#include "provtest.h"

tprov_seen_t tprov_seen[256];
tprov_pkt_t tprov_log[TPROV_LOG_MAX];
uint32_t tprov_logged;
char tprov_trace[512];

static void trace(char what, uint8_t id) {
  const size_t n = strlen(tprov_trace);
  snprintf(tprov_trace + n, sizeof tprov_trace - n, "%c%u ", what, id);
}

/** @brief The ID the registry gave the port. */
static uint8_t id_of(const sys_data_provider_t* p) {
  return (uint8_t)p->port.id;
}

static err_h create_common(sys_data_provider_t* p, sys_data_provider_state_e state) {
  tprov_t* c = (tprov_t*)p;
  const uint8_t id = id_of(p);
  trace('C', id);
  tprov_seen_t* s = &tprov_seen[id];
  if (s->create_ms != 0u) {
    vTaskDelay(pdMS_TO_TICKS(s->create_ms));
  }
  trace('c', id);
  s->self = c;
  s->dirty = c->id != 0 || c->value != 0 || c->mark != 0;
  s->created_state = p->state;
  c->id = id;
  c->mark = 0xC0FFEEu;
  p->state |= state;
  return NULL;
}

static err_h a_create(sys_data_provider_t* p, const void* cfg) {
  const tpa_cfg_t* k = cfg;
  ERR_TRY(create_common(p, k->state));
  return k->fail != 0u ? ERR_NEW(ERR_T_LOW, .a = id_of(p)) : NULL;
}

static err_h b_create(sys_data_provider_t* p, const void* cfg) {
  (void)cfg;
  return create_common(p, SYS_DATA_PROVIDER_STATE_WIRED);
}

static void remove_fn(sys_data_provider_t* p) {
  trace('X', id_of(p));
}

static void in_fn(data_matrix_port_t* self, data_matrix_port_id_t from, cmd_send_flag_e flags, cmd_in_t head,
                  cmd_in_t body) {
  uint8_t data[HOST_PACKET_MAX];
  const uint32_t len = host_packet_join(data, head, body);
  tprov_t* c = SYS_DATA_PROVIDER_OF(self, tprov_t);
  tprov_seen_t* s = &tprov_seen[c->id];
  trace('I', c->id);
  s->ins++;
  s->from = from;
  s->flags = flags;
  s->len = len;
  memcpy(s->data, data, len < sizeof s->data ? len : sizeof s->data);
  if (tprov_logged < TPROV_LOG_MAX) {
    tprov_pkt_t* k = &tprov_log[tprov_logged];
    k->id = c->id;
    k->flags = flags;
    k->len = (uint16_t)len;
    memcpy(k->data, data, len < sizeof k->data ? len : sizeof k->data);
  }
  tprov_logged++;
  if (s->hold_ms != 0u) {
    vTaskDelay(pdMS_TO_TICKS(s->hold_ms));
  }
  trace('i', c->id);
}

static err_h count_read(CMD_F_PARAMS) {
  tprov_t* c = ctx;
  trace('O', c->id);
  (void)in;
  const uint32_t n = tprov_seen[c->id].ins;
  return cmd_reply(out, &n, sizeof n);
}

static err_h set_write(CMD_F_PARAMS) {
  tprov_t* c = ctx;
  trace('O', c->id);
  (void)out;
  ERR_CHECK(in.len == 1u, ERR_CMD_BAD_LEN, .got = (uint16_t)in.len, .need = 1);
  ERR_CHECK(in.data[0] != 0xEEu, ERR_T_LOW, .a = c->id);
  c->value = in.data[0];
  return NULL;
}

static err_h val_read(CMD_F_PARAMS) {
  tprov_t* c = ctx;
  trace('O', c->id);
  (void)in;
  return cmd_reply(out, &c->value, sizeof c->value);
}

static err_h val_write(CMD_F_PARAMS) {
  tprov_t* c = ctx;
  trace('O', c->id);
  (void)out;
  ERR_CHECK(in.len == 1u, ERR_CMD_BAD_LEN, .got = (uint16_t)in.len, .need = 1);
  c->value = (uint8_t)(in.data[0] + 1u);
  return NULL;
}

static const sys_data_provider_op_t k_ops[] = {
    {.op = OP_COUNT, .read = count_read},
    {.op = OP_SET, .write = set_write},
    {.op = OP_VAL, .read = val_read, .write = val_write},
};

SYS_DATA_PROVIDER_TYPE_DEFINE(TPA, tpa_cfg_t, tprov_t, a_create, remove_fn, in_fn, k_ops, 3)
SYS_DATA_PROVIDER_TYPE_DEFINE(TPB, tpb_cfg_t, tprov_t, b_create, remove_fn, in_fn, NULL, 0)
