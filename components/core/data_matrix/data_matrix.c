/**
 * @file data_matrix.c
 * @brief The switch of the ports (data_matrix.h): the registered ports, each with the ports its output goes to, and
 * the sends, which hand a packet unchanged to their inputs (all of them, or all but one) or to one port by its name
 * (data_matrix.md).
 *
 * A port's targets are its own (at most CONFIG_DATA_MATRIX_TARGETS, as places in the table), so a send only copies
 * them under the spinlock, a few bytes, and calls them after it: a port's `in` never runs under the lock. What
 * data_matrix_linked reads without the lock (a slot's `port` and `count`, a port's `place`) is written with atomic
 * stores, under the lock.
 */

#include "data_matrix.h"

#include <string.h>

#include "freertos/FreeRTOS.h"
#include "kconfig/data_matrix.h"
#include "utils.h"

_Static_assert(CONFIG_DATA_MATRIX_PORTS < 0xFF, "a port's place is a u8, 0xFF is none");

/** @brief The place of no port: a value no slot index takes. */
#define PORT_NONE 0xFFu

/**
 * @brief A registered port and where its output goes: the places of its targets. A free place has `count` 0.
 */
typedef struct {
  data_matrix_port_t* port;                 /**< The registered port; NULL: a free place */
  uint8_t to[CONFIG_DATA_MATRIX_TARGETS];   /**< The places of the ports its output goes to */
  uint8_t count;                            /**< How many of `to` are in use */
} slot_t;

/** @brief A relaxed atomic store, for the fields that data_matrix_linked reads without the lock. */
#define STORE(field, value) __atomic_store_n(&(field), (value), __ATOMIC_RELAXED)

/** @brief The registered ports and their links, by place; the whole table is under s_lock. */
static slot_t s_slots[CONFIG_DATA_MATRIX_PORTS];
/** @brief Guards s_slots and the links; held for a few instructions only, never across an `in` call. */
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;

/**
 * @brief Finds the place of the registered port with this name. Called under s_lock.
 * @param id The port's name.
 * @return Its place in s_slots, PORT_NONE when no registered port has this name.
 */
static uint8_t find(data_matrix_port_id_t id) {
  for (uint8_t i = 0; i < CONFIG_DATA_MATRIX_PORTS; i++) {
    if (s_slots[i].port != NULL && s_slots[i].port->id == id) {
      return i;
    }
  }
  return PORT_NONE;
}

/**
 * @brief Copies the ports a registered port's output goes to, under s_lock, so they can be called after it is released.
 * @param self The port whose targets are wanted.
 * @param to   Receives the targets, up to CONFIG_DATA_MATRIX_TARGETS.
 * @return How many targets were copied; 0 when `self` is not registered.
 */
static uint32_t targets(const data_matrix_port_t* self, data_matrix_port_t* to[CONFIG_DATA_MATRIX_TARGETS]) {
  uint32_t n = 0;
  U_CRITICAL_GUARD(&s_lock);
  const slot_t* from = self->place < CONFIG_DATA_MATRIX_PORTS ? &s_slots[self->place] : NULL;
  if (from != NULL && from->port == self) {  // registered
    for (n = 0; n < from->count; n++) {
      to[n] = s_slots[from->to[n]].port;
    }
  }
  return n;
}

void data_matrix_send(data_matrix_port_t* self, cmd_send_flag_e flags, cmd_in_t head, cmd_in_t body) {
  data_matrix_port_t* to[CONFIG_DATA_MATRIX_TARGETS];
  const uint32_t n = targets(self, to);
  for (uint32_t i = 0; i < n; i++) {
    to[i]->in(to[i], self->id, flags, head, body);
  }
}

// Without the lock: the answer is a snapshot either way, and a send copies the targets under it again.
bool data_matrix_linked(const data_matrix_port_t* self) {
  const uint8_t at = __atomic_load_n(&self->place, __ATOMIC_RELAXED);
  return at < CONFIG_DATA_MATRIX_PORTS && __atomic_load_n(&s_slots[at].port, __ATOMIC_RELAXED) == self &&
         __atomic_load_n(&s_slots[at].count, __ATOMIC_RELAXED) != 0u;
}

/**
 * @brief Writes the first part of a PUSH packet: [hdr PUSH, key = the port's number][head].
 * @param[out] at       Room for DATA_MATRIX_HEAD_MAX bytes.
 * @param[in]  port     The port it goes out of.
 * @param[in]  urgent   CMD_SEND_URGENT or 0.
 * @param[in]  head     The stream's fixed part, or NULL.
 * @param[in]  head_len Bytes in head.
 * @param[in]  len      Bytes of the data after it.
 * @return The part; empty when the head or the whole packet is too long.
 */
static cmd_in_t push_head(uint8_t at[DATA_MATRIX_HEAD_MAX], const data_matrix_port_t* port, uint8_t urgent,
                          const void* head, uint32_t head_len, uint32_t len) {
  if (head_len > DATA_MATRIX_PUSH_HEAD_MAX || len > CMD_DATA_MAX - head_len) {
    return (cmd_in_t){0};
  }
  cmd_push_head(at, (uint8_t)port->id, urgent);
  if (head_len > 0) {
    memcpy(at + CMD_HEAD, head, head_len);
  }
  return (cmd_in_t){.data = at, .len = CMD_HEAD + head_len};
}

void data_matrix_push(data_matrix_port_t* port, uint8_t urgent, const void* head, uint32_t head_len, const void* data,
                      uint32_t len) {
  uint8_t own[DATA_MATRIX_HEAD_MAX];
  const cmd_in_t first = push_head(own, port, urgent, head, head_len, len);
  if (first.len > 0) {
    data_matrix_send(port, (uint8_t)(CMD_SEND_NOWAIT | urgent), first, (cmd_in_t){.data = data, .len = len});
  }
}

void data_matrix_push_to(data_matrix_port_t* port, data_matrix_port_id_t to, uint8_t urgent, const void* head,
                         uint32_t head_len, const void* data, uint32_t len) {
  uint8_t own[DATA_MATRIX_HEAD_MAX];
  const cmd_in_t first = push_head(own, port, urgent, head, head_len, len);
  const cmd_in_t body = {.data = data, .len = len};
  const cmd_send_flag_e flags = (uint8_t)(CMD_SEND_NOWAIT | urgent);
  if (first.len == 0) {
    return;
  }
  if (to != 0u) {
    (void)data_matrix_send_to(port, to, flags, first, body);
  }
  data_matrix_port_t* linked[CONFIG_DATA_MATRIX_TARGETS];
  const uint32_t n = targets(port, linked);
  for (uint32_t i = 0; i < n; i++) {
    if (((linked[i]->id >> 8) & DATA_MATRIX_PORT_SESSION) == 0u) {
      linked[i]->in(linked[i], port->id, flags, first, body);
    }
  }
}

bool data_matrix_send_to(data_matrix_port_t* self, data_matrix_port_id_t target, cmd_send_flag_e flags, cmd_in_t head,
                         cmd_in_t body) {
  data_matrix_port_t* to = NULL;
  {
    U_CRITICAL_GUARD(&s_lock);
    const uint8_t at = find(target);
    to = at != PORT_NONE ? s_slots[at].port : NULL;
  }
  if (to == NULL || to->in == NULL) {
    return false;
  }
  to->in(to, self->id, flags, head, body);
  return true;
}

void data_matrix_send_except(data_matrix_port_t* self, data_matrix_port_id_t except, cmd_send_flag_e flags,
                             cmd_in_t head, cmd_in_t body) {
  data_matrix_port_t* to[CONFIG_DATA_MATRIX_TARGETS];
  const uint32_t n = targets(self, to);
  for (uint32_t i = 0; i < n; i++) {
    if (to[i]->id != except) {
      to[i]->in(to[i], self->id, flags, head, body);
    }
  }
}

err_h data_matrix_register(data_matrix_port_t* port) {
  ERR_CHECK(port != NULL, ERR_BAD_ARG);
  uint8_t at = PORT_NONE;
  bool taken = false;
  {
    U_CRITICAL_GUARD(&s_lock);
    taken = find(port->id) != PORT_NONE;
    for (uint8_t i = 0; !taken && at == PORT_NONE && i < CONFIG_DATA_MATRIX_PORTS; i++) {
      if (s_slots[i].port == NULL) {  // its `count` is 0
        STORE(s_slots[i].port, port);
        STORE(port->place, i);
        at = i;
      }
    }
  }
  ERR_CHECK(!taken, ERR_BAD_ARG);
  ERR_CHECK(at != PORT_NONE, ERR_FULL, .max = CONFIG_DATA_MATRIX_PORTS);
  return NULL;
}

err_h data_matrix_unregister(data_matrix_port_t* port) {
  ERR_CHECK(port != NULL, ERR_BAD_ARG);
  bool known = false;
  {
    U_CRITICAL_GUARD(&s_lock);
    const uint8_t at = port->place;
    known = at < CONFIG_DATA_MATRIX_PORTS && s_slots[at].port == port;
    if (known) {
      STORE(s_slots[at].count, 0u);
      STORE(s_slots[at].port, NULL);
      STORE(port->place, (uint8_t)PORT_NONE);
      for (uint8_t i = 0; i < CONFIG_DATA_MATRIX_PORTS; i++) {  // the links to it go with it
        slot_t* s = &s_slots[i];
        uint8_t kept = 0;
        for (uint8_t k = 0; k < s->count; k++) {
          if (s->to[k] != at) {
            s->to[kept++] = s->to[k];
          }
        }
        STORE(s->count, kept);
      }
    }
  }
  ERR_CHECK(known, ERR_BAD_ARG);
  return NULL;
}

err_h data_matrix_connect(const data_matrix_link_t* link) {
  ERR_CHECK(link != NULL, ERR_BAD_ARG);
  bool ok = false;
  bool full = false;
  {
    U_CRITICAL_GUARD(&s_lock);
    const uint8_t from = find(link->from);
    const uint8_t to = find(link->to);
    ok = from != PORT_NONE && to != PORT_NONE && from != to && s_slots[to].port->in != NULL;
    if (ok) {
      slot_t* s = &s_slots[from];
      bool there = false;
      for (uint8_t k = 0; k < s->count; k++) {
        there |= s->to[k] == to;
      }
      full = !there && s->count == CONFIG_DATA_MATRIX_TARGETS;
      if (!there && !full) {
        s->to[s->count] = to;
        STORE(s->count, (uint8_t)(s->count + 1u));
      }
    }
  }
  ERR_CHECK(ok, ERR_BAD_ARG);
  ERR_CHECK(!full, ERR_FULL, .max = CONFIG_DATA_MATRIX_TARGETS);
  return NULL;
}

err_h data_matrix_disconnect(const data_matrix_link_t* link) {
  ERR_CHECK(link != NULL, ERR_BAD_ARG);
  U_CRITICAL_GUARD(&s_lock);
  const uint8_t from = find(link->from);
  slot_t* s = from != PORT_NONE ? &s_slots[from] : NULL;
  for (uint8_t k = 0; s != NULL && k < s->count; k++) {
    if (s_slots[s->to[k]].port->id == link->to) {
      s->to[k] = s->to[s->count - 1u];  // the order of the targets is no promise
      STORE(s->count, (uint8_t)(s->count - 1u));
      break;
    }
  }
  return NULL;
}

uint32_t data_matrix_links(data_matrix_link_t* out_links, uint32_t max) {
  uint32_t n = 0;
  U_CRITICAL_GUARD(&s_lock);
  for (uint8_t i = 0; i < CONFIG_DATA_MATRIX_PORTS; i++) {
    for (uint8_t k = 0; s_slots[i].port != NULL && k < s_slots[i].count; k++, n++) {
      if (n < max) {
        out_links[n] = (data_matrix_link_t){.from = s_slots[i].port->id, .to = s_slots[s_slots[i].to[k]].port->id};
      }
    }
  }
  return n;
}
