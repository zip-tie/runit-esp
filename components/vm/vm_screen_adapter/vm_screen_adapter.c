/**
 * @file vm_screen_adapter.c
 * @brief The bindings of vm_screen_adapter: the table of values and templates bound to widget properties, the sample
 * that sends the changed ones as SETs, and the hooks into the VM and the sessions.
 */
#include "vm_screen_adapter.h"

#include <stdbool.h>
#include <string.h>

#include "cmd.h"
#include "kconfig/sys_screen.h"
#include "kconfig/vm_screen_adapter.h"
#include "router_queue.h"
#include "sys_screen.h"
#include "sys_screen_router.h"
#include "sys_event.h"
#include "sys_session.h"
#include "sys_session_events.h"
#include "utils.h"
#include "vm_exec.h"
#include "vm_obj.h"
#include "vm_text.h"

ERR_MODULE_DEFINE(MODULE_ID_VM_SCREEN, ERR_VM_SCREEN_MAP)

_Static_assert(CONFIG_VM_SCREEN_BINDS_MAX <= UINT8_MAX, "an error carries it in a u8");

/** @brief The bytes of a SET request before the value's (CMD_REQUEST_WRITE). */
#define SET_HEAD (CMD_REQUEST_HEAD + sizeof(SCREEN_value_OP_SET_t))
_Static_assert(SET_HEAD + CONFIG_SYS_SCREEN_TEXT_MAX <= CMD_REQUEST_MAX, "a SET is one request");

/** @brief A binding: a VM value (or a template) that sets one property of a widget on a board's screen. */
typedef struct {
  uint16_t src;             /**< The VM object, or the template's index (is_template) */
  uint16_t idx;             /**< The object's element; unused for a template */
  uint8_t board;            /**< The screen's board: CMD_SRC_SELF this one, else a board of a session */
  uint8_t widget_id;        /**< The widget on that screen */
  sys_screen_prop_e prop;   /**< Of the widget */
  uint8_t every       : 1;  /**< VM_SCREEN_MODE_EVERY, else LATEST */
  uint8_t is_template : 1;  /**< src is a template's index, else a VM object */
  uint8_t dirty       : 1;  /**< Changed since its last SET went out (set on bind for the initial value) */
  uint8_t waiting     : 1;  /**< LATEST: its SET is on its way, no other is sent */
} bind_t;

/** @brief The bindings. All under vm_screen_mutex: bound on the router's task, sampled on the VM's, answered on
 * the task that ran the SET, dropped under the program barrier. */
static U_PSRAM_BSS bind_t s_binds[CONFIG_VM_SCREEN_BINDS_MAX];
/** @brief Bindings in use: s_binds[0 .. s_binds_n - 1]. */
static uint32_t s_binds_n;
/** @brief The first VM pass whose changes the sample has not seen yet. */
static uint32_t s_unseen_pass;
/** @brief SETs on their way, of every binding; a reset keeps it: every call is answered. */
static uint32_t s_calls;
/** @brief Guards the bindings and the counters above. */
U_MUTEX_DEFINE(vm_screen_mutex);

/* ---- bindings -------------------------------------------------------------------------------------------------- */

/**
 * @brief Checks there is room for one more binding of `prop` of widget `widget_id` on `board`: no binding sets it yet,
 * and the table is not full. Under the mutex.
 * @param board Board of the screen.
 * @param widget_id Widget ID.
 * @param prop Property (sys_screen_prop_e).
 * @return NULL when there is room; ERR_VM_SCREEN_BIND_TAKEN or ERR_VM_SCREEN_BINDS_FULL otherwise.
 */
static err_h bind_room(uint8_t board, uint8_t widget_id, sys_screen_prop_e prop) {
  for (uint32_t i = 0u; i < s_binds_n; i++) {
    const bind_t *b = &s_binds[i];
    ERR_CHECK(b->board != board || b->widget_id != widget_id || b->prop != prop, ERR_VM_SCREEN_BIND_TAKEN,
              .widget_id = widget_id, .prop = prop);
  }
  ERR_CHECK(s_binds_n < CONFIG_VM_SCREEN_BINDS_MAX, ERR_VM_SCREEN_BINDS_FULL, .widget_id = widget_id,
            .max = CONFIG_VM_SCREEN_BINDS_MAX);
  return NULL;
}

err_h vm_screen_adapter_bind(uint16_t obj_id, uint16_t idx, uint8_t board, uint8_t widget_id, sys_screen_prop_e prop,
                             vm_screen_mode_e mode) {
  uint8_t size;
  ERR_CHECK(sys_screen_prop_size(prop, &size) && size <= 4u, ERR_VM_SCREEN_PROP, .widget_id = widget_id, .prop = prop);
  ERR_CHECK(mode <= VM_SCREEN_MODE_LAST, ERR_VM_SCREEN_MODE, .widget_id = widget_id, .mode = mode);
  U_MUTEX_GUARD(vm_screen_mutex);
  ERR_TRY(bind_room(board, widget_id, prop));
  s_binds[s_binds_n++] = (bind_t){.src = obj_id, .idx = idx, .board = board, .widget_id = widget_id, .prop = prop,
                                  .every = mode == VM_SCREEN_MODE_EVERY, .dirty = 1u};
  if (mode == VM_SCREEN_MODE_EVERY) {
    vm_screen_value_every_write(obj_id);
  }
  return NULL;
}

err_h vm_screen_adapter_bind_template(uint8_t board, uint8_t widget_id, vm_screen_mode_e mode, uint8_t slot_n,
                                      const void *data, uint32_t data_len) {
  ERR_CHECK(mode <= VM_SCREEN_MODE_LAST, ERR_VM_SCREEN_MODE, .widget_id = widget_id, .mode = mode);
  const uint32_t slots_bytes = (uint32_t)slot_n * sizeof(vm_screen_slot_t);
  ERR_CHECK(data != NULL && data_len >= slots_bytes, ERR_VM_SCREEN_TEMPLATE, .widget_id = widget_id);
  U_MUTEX_GUARD(vm_screen_mutex);
  ERR_TRY(bind_room(board, widget_id, SYS_SCREEN_PROP_TEXT));
  uint8_t tpl_idx;
  const uint8_t *raw = (const uint8_t *)data;
  ERR_TRY(vm_screen_template_add(widget_id, (const vm_screen_slot_t *)raw, slot_n, &raw[slots_bytes],
                                 data_len - slots_bytes, &tpl_idx));
  s_binds[s_binds_n++] = (bind_t){.src = tpl_idx, .board = board, .widget_id = widget_id,
                                  .prop = SYS_SCREEN_PROP_TEXT, .every = mode == VM_SCREEN_MODE_EVERY,
                                  .is_template = 1u, .dirty = 1u};
  for (uint8_t k = 0u; mode == VM_SCREEN_MODE_EVERY && k < slot_n; k++) {
    vm_screen_value_every_write(((const vm_screen_slot_t *)raw)[k].obj_id);
  }
  return NULL;
}

err_h vm_screen_adapter_show(uint8_t screen_id) {
  return router_inject(CMD_REQUEST_WRITE(SCREEN, OP_SHOW, .id = screen_id), 0u, NULL, NULL);
}

err_h vm_screen_adapter_set_visible(uint8_t widget_id, bool visible) {
  uint8_t req[SET_HEAD + 1u];
  memcpy(req, CMD_REQUEST_WRITE(SCREEN, OP_SET, .id = widget_id, .prop = SYS_SCREEN_PROP_VISIBLE).data, SET_HEAD);
  req[SET_HEAD] = visible ? 1u : 0u;
  return router_inject((cmd_in_t){req, sizeof req}, 0u, NULL, NULL);
}

void vm_screen_adapter_clear(void) {
  U_MUTEX_GUARD(vm_screen_mutex);
  s_binds_n = 0u;
  s_unseen_pass = 0u;
  vm_screen_template_clear();
}

/* ---- the sample: on the VM task, at the end of a pass ---------------------------------------------------------- */

/**
 * @brief Whether the source of binding `b` changed since VM window `from`.
 * @param b The binding; a template's source is changed when any of its slots' objects is.
 * @param from First VM window the sample has not seen yet (vm_obj.h).
 * @return true when it changed.
 */
static bool bind_changed(const bind_t *b, uint32_t from) {
  return b->is_template ? vm_screen_template_changed((uint8_t)b->src, from) : vm_screen_value_changed(b->src, from);
}

/**
 * @brief Packs the bytes of binding `b`'s value for its property, as sys_screen takes them (sys_screen_prop_size).
 * A template always has its text, possibly empty.
 * @param b The binding.
 * @param[out] out Receives the bytes: room for CONFIG_SYS_SCREEN_TEXT_MAX.
 * @param[out] len Receives their count.
 * @return false when the value has none: no such value, a text for a number or a number for a text, a non-finite
 * float, or a number outside the u32/i32 range; true otherwise.
 */
static bool bind_encode(const bind_t *b, uint8_t *out, uint32_t *len) {
  if (b->is_template) {
    *len = vm_screen_template_render((uint8_t)b->src, out, CONFIG_SYS_SCREEN_TEXT_MAX);
    return true;
  }
  vm_obj_t_e type;
  uint8_t vlen;
  const uint8_t *data = vm_screen_value(b->src, b->idx, &type, &vlen);
  if (data == NULL) {
    return false;
  }
  uint8_t size;
  (void)sys_screen_prop_size(b->prop, &size);  // checked on bind (0 or 1..4)
  if (size == 0u) {  // a text
    if (type != VM_OBJ_STR) {
      return false;
    }
    *len = vm_text_fit(data, vlen, CONFIG_SYS_SCREEN_TEXT_MAX);
    memcpy(out, data, *len);
    return true;
  }
  double x;  // the value as a double (vm_text_number); outside the u32/i32 range it is refused below
  if (!vm_text_number(type, data, &x) || x < -2147483648.0 || x >= 4294967296.0) {
    return false;
  }
  if (sys_screen_prop_is_float(b->prop)) {
    const float f = (float)x;
    memcpy(out, &f, sizeof f);
    *len = sizeof f;
    return true;
  }
  const int64_t n = (int64_t)(x < 0.0 ? x - 0.5 : x + 0.5);
  for (uint32_t i = 0u; i < size; i++) {
    out[i] = (uint8_t)((uint64_t)n >> (8u * i));
  }
  *len = size;
  return true;
}

/**
 * @brief A SET's answer, on the task that ran it (this board's render task). The binding may send again (what changed meanwhile goes in its next SET).
 * One not OK (refused where it ran, which reports it; lost on the way) leaves the binding dirty: the next pass
 * sends its newest value. One of the program before a reset reaches the new binding at its place early: two SETs of one widget on
 * their way at most, in order.
 * @param ctx Index of the binding in s_binds.
 * @param cmd Unused: the request.
 * @param status ROUTER_STATUS_OK, or an error.
 * @param data Unused: the answer's data.
 * @param len Unused: the answer's data length.
 * @return NULL.
 */
static err_h on_answer(void *ctx, const cmd_req_t *cmd, router_status_e status, const uint8_t *data, uint32_t len) {
  (void)cmd, (void)data, (void)len;
  U_MUTEX_GUARD(vm_screen_mutex);
  bind_t *b = &s_binds[(uintptr_t)ctx];
  b->waiting = 0u;
  if (status != ROUTER_STATUS_OK) {
    b->dirty = 1u;
  }
  s_calls--;
  return NULL;
}

/**
 * @brief Sends binding `i`'s value as sys_screen's SET to its board's router, never waited for (its answer can't come
 * before the sample lets the mutex go).
 * @param i Index of the binding in s_binds (the answer's context).
 * @param b The binding.
 * @return true when sent, or when there is nothing to show (nothing waits); false when it can't go now (every call
 * taken, a full queue, no session to its board): it stays dirty, and a later pass sends its newest value.
 */
static bool send(uint32_t i, bind_t *b) {
  uint8_t req[SET_HEAD + CONFIG_SYS_SCREEN_TEXT_MAX];
  memcpy(req, CMD_REQUEST_WRITE(SCREEN, OP_SET, .id = b->widget_id, .prop = b->prop).data, SET_HEAD);
  uint32_t len;
  if (!bind_encode(b, &req[SET_HEAD], &len)) {
    return true;  // nothing to show: nothing waits
  }
  if (s_calls >= CONFIG_VM_SCREEN_CALLS_MAX) {
    return false;
  }
  void *ctx = (void *)(uintptr_t)i;
  const cmd_in_t set = {req, SET_HEAD + len};
  err_h e = b->board == CMD_SRC_SELF ? router_inject(set, 0u, on_answer, ctx)
                                     : sys_session_request(b->board, set, 0u, 0u, on_answer, ctx);
  if (e != NULL) {
    err_free(e);
    return false;
  }
  s_calls++;
  b->waiting = !b->every;
  return true;
}

void vm_screen_adapter_sample(void) {
  U_MUTEX_GUARD(vm_screen_mutex);
  const uint32_t from = s_unseen_pass;
  for (uint32_t i = 0u; i < s_binds_n; i++) {
    bind_t *b = &s_binds[i];
    if (bind_changed(b, from)) {
      b->dirty = 1u;
    }
    if (b->dirty && !b->waiting && send(i, b)) {
      b->dirty = 0u;
    }
  }
  s_unseen_pass = g_vm_pass;
}

/**
 * @brief A board was reached (SESSION_EV_REACHED; the peer is the event's source), on the SYS lane's task. Its widgets
 * may be new (it started again), so every binding of its screen sends its value at the next pass.
 * @param event The event; its key's source is the board.
 * @param ctx Unused.
 * @return NULL.
 */
static err_h on_reached(const sys_event_t *event, void *ctx) {
  (void)ctx;
  U_MUTEX_GUARD(vm_screen_mutex);
  for (uint32_t i = 0u; i < s_binds_n; i++) {
    if (s_binds[i].board == (uint8_t)event->key.source) {
      s_binds[i].dirty = 1u;
    }
  }
  return NULL;
}

/**
 * @brief Hooks the adapter in before app_main: the VM's passes and loads (vm_exec_add_hooks), and the boards reached
 * (SESSION_EV_REACHED): their bindings send again.
 */
__attribute__((constructor)) static void adapter_start(void) {
  sys_event_listen_boot(SYS_EVENT_FILTER(SESSION_EV_REACHED), on_reached, SYS_EVENT_RUN_QUEUED_SYS);
  err_boot(vm_exec_add_hooks((vm_exec_hooks_t){.sample = vm_screen_adapter_sample, .reset = vm_screen_adapter_clear}));
}
