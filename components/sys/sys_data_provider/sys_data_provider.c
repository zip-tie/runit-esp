/**
 * @file sys_data_provider.c
 * @brief The provider registry (sys_data_provider.md): the driver types, the providers' slots, their lifecycle (CREATE,
 * REMOVE, the port in the data matrix, their events) and the calls into a driver. The events are deferred:
 * they are published under the registry's locks or a driver's. The wire format is the router's
 * (router/sys_data_provider_router.c, over sys_data_provider_internal.h).
 */

#include "sys_data_provider.h"

#include <assert.h>
#include <string.h>

#include "data_matrix.h"
#include "kconfig/sys_data_provider.h"
#include "sys_data_provider_driver.h"
#include "sys_data_provider_events.h"
#include "sys_data_provider_internal.h"
#include "utils.h"

ERR_MODULE_DEFINE(MODULE_ID_PROVIDER, ERR_SYS_DATA_PROVIDER_MAP)

/**
 * @brief A provider's slot. The driver's struct lives in it and is never freed: a send in flight in the data matrix
 * (its targets copied before REMOVE) still finds the port and its `in`, the registry's, which drops it.
 */
typedef struct {
  union {
    sys_data_provider_t p;  /**< The driver's struct, its base first */
    _Alignas(max_align_t) uint8_t mem[CONFIG_SYS_DATA_PROVIDER_SIZE];  /**< Raw backing storage for driver state */
  };
  const sys_data_provider_type_t* type;  /**< NULL: a free slot */
  uint32_t in_flight;                    /**< Calls of the driver's `in` running now (atomic): REMOVE waits for them */
} prov_slot_t;

/** @brief Registered provider driver types. */
static const sys_data_provider_type_t* s_types[CONFIG_SYS_DATA_PROVIDER_TYPES];
/** @brief Number of registered driver types in s_types. */
static uint32_t s_type_count;

/** @brief Serialises CREATE, REMOVE and own ops across callers. */
U_MUTEX_DEFINE(s_ctrl);
/** @brief Spinlock guarding the slots' `type`; held for a few instructions. A sender reads it without (line_in). */
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
/** @brief Fixed pool of provider slots. */
static prov_slot_t s_slots[CONFIG_SYS_DATA_PROVIDER_MAX];

/**
 * @brief Finds the slot of provider `id` (caller holds s_ctrl: a slot's type and id change under it only).
 * @param[in] id Provider ID.
 * @return Slot pointer, or NULL when there is none.
 */
static prov_slot_t* find(uint8_t id) {
  prov_slot_t* s = NULL;
  for (uint32_t i = 0; s == NULL && i < CONFIG_SYS_DATA_PROVIDER_MAX; i++) {
    s = s_slots[i].type != NULL && (uint8_t)s_slots[i].p.port.id == id ? &s_slots[i] : NULL;
  }
  return s;
}

void sys_data_provider_type_register(const sys_data_provider_type_t* type) {
  assert(type != NULL && type->create != NULL && type->remove != NULL && type->in != NULL);
  assert(type->op_count == 0 || type->ops != NULL);
  for (uint16_t i = 0; i < type->op_count; i++) {
    assert((type->ops[i].op >> 8) == 0xFFu && "driver ops must use SYS_DATA_PROVIDER_OWN_OP");
  }
  assert(s_type_count < CONFIG_SYS_DATA_PROVIDER_TYPES && "more provider types than SYS_DATA_PROVIDER_TYPES");
  if (s_type_count < CONFIG_SYS_DATA_PROVIDER_TYPES) {
    s_types[s_type_count++] = type;
  }
}

/**
 * @brief Data-matrix port input for every provider: forwards packets to the driver's `in`, counted in flight; drops
 * packets arriving for an already-removed provider. No lock is held over the call: a NOWAIT packet never waits behind a
 * sender that waits for room. The packet is counted before the type is read, and close_line takes the type away before
 * it reads the count (both sequentially consistent): either this call sees no driver, or REMOVE waits for it.
 * @param[in] self  Provider's data-matrix port.
 * @param[in] from  Source port ID.
 * @param[in] flags Frame flags.
 * @param[in] head  Packet, or its first part.
 * @param[in] body  The rest of a packet in two parts.
 */
static void line_in(data_matrix_port_t* self, data_matrix_port_id_t from, uint8_t flags, cmd_in_t head,
                    cmd_in_t body) {
  prov_slot_t* s = DATA_MATRIX_OWNER(self, prov_slot_t, p.port);
  (void)__atomic_fetch_add(&s->in_flight, 1u, __ATOMIC_SEQ_CST);
  const sys_data_provider_type_t* type = __atomic_load_n(&s->type, __ATOMIC_SEQ_CST);
  if (type != NULL) {
    type->in(self, from, flags, head, body);
  }
  (void)__atomic_fetch_sub(&s->in_flight, 1u, __ATOMIC_SEQ_CST);
}

/**
 * @brief Takes the driver away from a slot and waits for the calls of its `in` in flight; a packet after it finds no
 * type. Each of them bounds its own time (the driver's send wait).
 * @param[in] s The slot
 */
static void close_line(prov_slot_t* s) {
  {
    U_CRITICAL_GUARD(&s_lock);
    __atomic_store_n(&s->type, NULL, __ATOMIC_SEQ_CST);
  }
  while (__atomic_load_n(&s->in_flight, __ATOMIC_SEQ_CST) != 0u) {
    vTaskDelay(1);
  }
}

err_h sys_data_provider_create(uint8_t id, uint8_t type_id, bool system, const void* cfg, uint32_t cfg_len) {
  U_MUTEX_GUARD(s_ctrl);
  const sys_data_provider_type_t* type = NULL;
  for (uint32_t i = 0; type == NULL && i < s_type_count; i++) {
    type = s_types[i]->type == type_id ? s_types[i] : NULL;
  }
  ERR_CHECK(type != NULL, ERR_PROV_TYPE_UNKNOWN, .type = type_id);
  ERR_CHECK(cfg_len == type->cfg_size, ERR_CMD_BAD_LEN, .got = (uint16_t)cfg_len, .need = type->cfg_size);
  ERR_CHECK(find(id) == NULL, ERR_PROV_ID_TAKEN, .provider = id);

  prov_slot_t* slot = NULL;
  for (uint32_t i = 0; slot == NULL && i < CONFIG_SYS_DATA_PROVIDER_MAX; i++) {
    slot = s_slots[i].type == NULL ? &s_slots[i] : NULL;  // a slot's type changes under s_ctrl only
  }
  ERR_CHECK(slot != NULL, ERR_FULL, .max = CONFIG_SYS_DATA_PROVIDER_MAX);

  sys_data_provider_t* p = &slot->p;
  // The port's `in` is never cleared (a send in flight may still read it): zeroed is only what follows the port.
  memset(slot->mem + sizeof(p->port), 0, sizeof(slot->mem) - sizeof(p->port));
  p->port.id = DATA_MATRIX_PORT(DATA_MATRIX_PORT_PROVIDER, id);
  p->port.in = line_in;
  p->state = system ? SYS_DATA_PROVIDER_STATE_SYSTEM : 0u;
  err_h cerr = type->create(p, cfg);
  if (cerr != NULL) {
    return ERR_WRAP(cerr, ERR_PROV_ID, .provider = id);
  }

  {
    U_CRITICAL_GUARD(&s_lock);
    __atomic_store_n(&slot->type, type, __ATOMIC_SEQ_CST);
  }
  err_h err = data_matrix_register(&p->port);  // no room in the data matrix: it can't be linked, it is not made
  if (err != NULL) {
    close_line(slot);
    type->remove(p);
    return err;
  }
  err_report(SYS_EVENT_PUBLISH_DEFER(SYS_DATA_PROVIDER_EV_CREATED, id, 0, .type = type->type, .state = p->state));
  return NULL;
}

err_h sys_data_provider_remove(uint8_t id) {
  U_MUTEX_GUARD(s_ctrl);
  prov_slot_t* s = find(id);
  ERR_CHECK(s != NULL, ERR_PROV_NOT_FOUND, .provider = id);
  ERR_CHECK((s->p.state & SYS_DATA_PROVIDER_STATE_SYSTEM) == 0, ERR_PROV_SYSTEM, .provider = id);

  err_report(data_matrix_unregister(&s->p.port));  // out of the data matrix first: its links go before its driver
  const sys_data_provider_type_t* type = s->type;
  close_line(s);
  type->remove(&s->p);
  err_report(SYS_EVENT_PUBLISH_DEFER(SYS_DATA_PROVIDER_EV_REMOVED, id, 0, .type = type->type));
  return NULL;
}

uint32_t sys_data_provider_list(sys_data_provider_row_t* rows) {
  uint32_t n = 0;
  U_CRITICAL_GUARD(&s_lock);
  for (uint32_t i = 0; i < CONFIG_SYS_DATA_PROVIDER_MAX; i++) {
    const prov_slot_t* s = &s_slots[i];
    if (s->type != NULL) {
      rows[n++] = (sys_data_provider_row_t){.id = (uint8_t)s->p.port.id, .type = s->type->type,
                                           .state = __atomic_load_n(&s->p.state, __ATOMIC_RELAXED)};
    }
  }
  return n;
}

err_h sys_data_provider_own_op(uint8_t id, uint8_t dir, uint16_t op, cmd_in_t in, cmd_out_t* out) {
  U_MUTEX_GUARD(s_ctrl);  // no CREATE / REMOVE meanwhile: the slot stays
  prov_slot_t* s = find(id);
  ERR_CHECK(s != NULL, ERR_PROV_NOT_FOUND, .provider = id);
  cmd_f fn = NULL;
  for (uint16_t i = 0; fn == NULL && i < s->type->op_count; i++) {
    const sys_data_provider_op_t* row = &s->type->ops[i];
    fn = row->op != op ? NULL : dir == CMD_DIR_READ ? row->read : dir == CMD_DIR_WRITE ? row->write : NULL;
  }
  ERR_CHECK(fn != NULL, ERR_PROV_UNKNOWN_OP, .op = op);
  return fn(&s->p, in, out);
}

uint8_t sys_data_provider_state(uint8_t id) {
  uint8_t state = 0;
  U_CRITICAL_GUARD(&s_lock);
  for (uint32_t i = 0; i < CONFIG_SYS_DATA_PROVIDER_MAX; i++) {
    if (s_slots[i].type != NULL && (uint8_t)s_slots[i].p.port.id == id) {
      state = __atomic_load_n(&s_slots[i].p.state, __ATOMIC_RELAXED);
    }
  }
  return state;
}

err_h sys_data_provider_create_system(uint8_t id, uint8_t type_id, const void* cfg, uint32_t cfg_len) {
  return sys_data_provider_create(id, type_id, true, cfg, cfg_len);
}

err_h sys_data_provider_create_runtime(uint8_t id, uint8_t type_id, const void* cfg, uint32_t cfg_len) {
  return sys_data_provider_create(id, type_id, false, cfg, cfg_len);
}

err_h sys_data_provider_remove_runtime(uint8_t id) {
  return sys_data_provider_remove(id);
}

void sys_data_provider_set_up(sys_data_provider_t* p, bool up) {
  // The value before the change says whether this call made it, so of two calls at once only one publishes.
  const uint8_t before =
      up ? __atomic_fetch_or(&p->state, (uint8_t)SYS_DATA_PROVIDER_STATE_UP, __ATOMIC_ACQ_REL)
         : __atomic_fetch_and(&p->state, (uint8_t)~SYS_DATA_PROVIDER_STATE_UP, __ATOMIC_ACQ_REL);
  const bool was = (before & SYS_DATA_PROVIDER_STATE_UP) != 0;
  if (up != was) {
    const uint8_t id = (uint8_t)p->port.id;
    err_report(up ? SYS_EVENT_PUBLISH_DEFER(SYS_DATA_PROVIDER_EV_UP, id, 0)
                  : SYS_EVENT_PUBLISH_DEFER(SYS_DATA_PROVIDER_EV_DOWN, id, 0));
  }
}
