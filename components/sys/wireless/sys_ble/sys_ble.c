/**
 * @file sys_ble.c
 * @brief The BLE registry (sys_ble): the staged GATT table, the hooks of the characteristics, the NimBLE events and the
 *        BLE task. The NimBLE calls are in sys_ble_stack.c, the outgoing central link in sys_ble_central.c, the TX
 *        queues and packets of both links in sys_ble_tx.c.
 */
#include <stdlib.h>
#include <string.h>

#include "board_mem.h"
#include "host/ble_hs.h"
#include "kconfig/sys_ble.h"
#include "sys_ble_internal.h"
#include "utils.h"

ERR_MODULE_DEFINE(MODULE_ID_BLE, ERR_SYS_BLE_MAP)

#define TX_ROUNDS     16u  // items of each link the BLE task sends before it looks at its other work
#define HELD_RETRY_MS 5u   // NimBLE out of buffers: the packet again

/** @brief The BLE state: the staged services, the connection, the pending apply. Guarded by g_ble_lock. */
ble_t g_ble = {.mtu = BLE_ATT_MTU_DFLT};
/** @brief Guards g_ble and the registry. Released around the NimBLE calls that wait on the host. */
U_MUTEX_DEFINE(g_ble_lock);
/**
 * @brief Held while a hook is called, taken before g_ble_lock: a hook let go is never called after (sys_ble_hook waits
 * on it). Not g_ble_lock itself: a hook may send (sys_ble_send takes that).
 */
U_MUTEX_DEFINE(g_ble_calls);
/** @brief Wakes the BLE task. */
U_BINARY_SEM_DEFINE(g_ble_wake);
U_PSRAM_BSS uint8_t g_ble_host_pkt[BLE_ATT_ATTR_MAX_LEN];
/** @brief The BLE task: its stack and TCB (CONFIG_SYS_BLE_TASK_STACK); started by sys_ble_start. */
U_TASK_DEFINE(ble_task_h, CONFIG_SYS_BLE_TASK_STACK);

void sys_ble_wake(void) {
  xSemaphoreGive(g_ble_wake);
}

/** @brief Wakes the BLE task (same as sys_ble_wake). */
static void wake(void) {
  sys_ble_wake();
}

/* ----------------------------------------------------------------------------
 * Registry (the caller holds the lock). Lookups skip what is being removed: its UUIDs are free for the same batch.
 * ------------------------------------------------------------------------- */

/**
 * @brief Finds a service by UUID, skipping the ones being removed. The caller holds g_ble_lock.
 * @param[in] uuid The service UUID
 * @return The service, NULL when there is none.
 */
static ble_svc_t* find_svc(uint16_t uuid) {
  ble_svc_t* s;
  LL_FOREACH(g_ble.services, s) {
    if (!s->removing && s->uuid == uuid) {
      return s;
    }
  }
  return NULL;
}

/**
 * @brief Finds a characteristic by UUID in a service that is not being removed, skipping characteristics being removed.
 * The caller holds g_ble_lock.
 * @param[in]  uuid The characteristic UUID
 * @param[out] svc  Written with the service it is in, when found; may be NULL
 * @return The characteristic, NULL when there is none.
 */
static ble_char_t* find_char(uint16_t uuid, ble_svc_t** svc) {
  ble_svc_t* s;
  LL_FOREACH(g_ble.services, s) {
    ble_char_t* c;
    LL_FOREACH(s->chars, c) {
      if (!s->removing && !c->removing && c->uuid == uuid) {
        if (svc != NULL) {
          *svc = s;
        }
        return c;
      }
    }
  }
  return NULL;
}

/**
 * @brief Frees a characteristic: its TX queue, its frame buffer and its name.
 * @param[in] c The characteristic, unlinked from its service already
 */
static void free_char(ble_char_t* c) {
  link_txq_free(c->tx);
  board_mem_free(c->rx);
  free(c->name);
  free(c);
}

/** @brief The characteristics a sync took out of the table, for free_dead (BLE task only). */
static ble_char_t* s_dead;

/**
 * @brief Takes a characteristic out of its service. A write to it may be in flight: free_dead frees it.
 * @param[in,out] s The service
 * @param[in]     c The characteristic
 */
static void take_out(ble_svc_t* s, ble_char_t* c) {
  LL_DELETE(s->chars, c);
  LL_PREPEND(s_dead, c);
}

/** @brief Frees what the last sync took out, once no hook call can use it any more (BLE task, outside the lock). */
static void free_dead(void) {
  if (s_dead == NULL) {
    return;
  }
  sys_ble_hooks_done();
  ble_char_t *c, *tmp;
  LL_FOREACH_SAFE(s_dead, c, tmp) {
    free_char(c);
  }
  s_dead = NULL;
}

/**
 * @brief Takes a service out of the table with its characteristics, and frees it with its definitions.
 * @param[in] s The service, gone from NimBLE
 */
static void free_svc(ble_svc_t* s) {
  sys_ble_free_defs(s->def);
  ble_char_t *c, *tmp;
  LL_FOREACH_SAFE(s->chars, c, tmp) {
    take_out(s, c);
  }
  LL_DELETE(g_ble.services, s);
  free(s);
}

/**
 * @brief Records that a service's definition has every change made so far. Before the lock is let go: a change made
 * while NimBLE adds the service is not in it, and is for the next sync.
 * @param[in,out] s The service
 */
static void mark_compiled(ble_svc_t* s) {
  s->dirty = false;
  ble_char_t* c;
  LL_FOREACH(s->chars, c) {
    c->adding = false;
  }
}

/* ----------------------------------------------------------------------------
 * Hooks
 * ------------------------------------------------------------------------- */

void sys_ble_hooks_done(void) {
  xSemaphoreTake(g_ble_calls, portMAX_DELAY);
  xSemaphoreGive(g_ble_calls);
}

/**
 * @brief Tells each hook the link's state it has not heard yet, one at a time, outside the lock and under g_ble_calls:
 * up while a client is connected, down once it leaves or the characteristic goes. A gone characteristic's hook is let
 * go. Returns when every hook is told.
 */
static void tell_hooks(void) {
  while (true) {
    sys_ble_rx_f cb = NULL;
    void* ctx = NULL;
    bool up = false;
    U_MUTEX_GUARD(g_ble_calls);
    lock();
    ble_svc_t* s;
    LL_FOREACH(g_ble.services, s) {
      ble_char_t* c;
      LL_FOREACH(s->chars, c) {
        const bool gone = s->removing || c->removing;
        if (cb == NULL && c->cb != NULL && c->up != (g_ble.connected && !gone)) {
          cb = c->cb;
          ctx = c->ctx;
          up = c->up = !c->up;
          c->cb = gone ? NULL : c->cb;
        }
      }
    }
    unlock();
    if (cb == NULL) {
      return;
    }
    cb(ctx, NULL, up ? 1u : 0u);
  }
}

err_h sys_ble_hook(uint16_t uuid, sys_ble_rx_f cb, void* ctx, bool* framed) {
  lock();
  ble_char_t* c = find_char(uuid, NULL);
  const bool taken = c != NULL && c->cb != NULL && c->ctx != ctx;
  if (c != NULL && !taken) {
    if (framed != NULL) {
      *framed = (c->flags & SYS_BLE_CHR_FRAMED) != 0;
    }
    c->cb = cb;
    c->ctx = ctx;
    c->up = false;
  }
  unlock();
  if (cb == NULL) {
    sys_ble_hooks_done();
  }
  if (cb == NULL && c == NULL) {
    return NULL;  // gone: its hook was let go then
  }
  ERR_CHECK(c != NULL, ERR_BLE_NOT_FOUND, .uuid = uuid);
  ERR_CHECK(!taken, ERR_BLE_HOOK, .uuid = uuid);
  tell_hooks();
  return NULL;
}

/* ----------------------------------------------------------------------------
 * The table (staged)
 * ------------------------------------------------------------------------- */

err_h sys_ble_service_create(uint16_t uuid, bool primary) {
  ERR_CHECK(uuid != 0, ERR_BAD_ARG);
  U_MUTEX_GUARD(g_ble_lock);
  ERR_CHECK(find_svc(uuid) == NULL, ERR_BLE_UUID_TAKEN, .uuid = uuid);
  ble_svc_t* s = calloc(1, sizeof(*s));
  SYS_BLE_CHECK_MEM(s != NULL, uuid, sizeof(*s));
  s->uuid = uuid;
  s->primary = primary;
  LL_APPEND(g_ble.services, s);
  return NULL;
}

err_h sys_ble_service_lock(uint16_t uuid) {
  U_MUTEX_GUARD(g_ble_lock);
  ble_svc_t* s = find_svc(uuid);
  ERR_CHECK(s != NULL, ERR_BLE_NOT_FOUND, .uuid = uuid);
  s->locked = true;
  return NULL;
}

// Its characteristics' hooks hear down at once; NimBLE drops it at the next sync.
err_h sys_ble_service_remove(uint16_t uuid) {
  {
    U_MUTEX_GUARD(g_ble_lock);
    ble_svc_t* s = find_svc(uuid);
    ERR_CHECK(s != NULL, ERR_BLE_NOT_FOUND, .uuid = uuid);
    ERR_CHECK(!s->locked, ERR_BLE_SVC_LOCKED, .uuid = uuid);
    s->removing = true;
  }
  tell_hooks();
  return NULL;
}

/**
 * @brief Makes a characteristic with its TX queue, its name and, when it is framed and written by the peer, its
 * frame buffer.
 * @param[in] uuid  The characteristic UUID
 * @param[in] flags SYS_BLE_CHR_*
 * @param[in] tx    The bytes of its TX queue's normal lane; 0 = no TX
 * @param[in] name  Its user description, copied; NULL or "" = none
 * @return The characteristic, NULL when out of memory.
 */
static ble_char_t* new_char(uint16_t uuid, sys_ble_chr_flag_e flags, uint16_t tx, const char* name) {
  ble_char_t* c = calloc(1, sizeof(*c));
  if (c == NULL) {
    return NULL;
  }
  *c = (ble_char_t){.uuid = uuid, .flags = flags, .tx_size = tx, .adding = true};
  bool ok = true;
  if (name != NULL && name[0] != '\0') {
    c->name = strdup(name);
    ok = c->name != NULL;
  }
  if (ok && tx > 0) {
    c->tx = sys_ble_tx_create(tx, (flags & SYS_BLE_CHR_FRAMED) != 0);
    ok = c->tx != NULL;
  }
  if (ok && (flags & SYS_BLE_CHR_FRAMED) && (flags & SYS_BLE_CHR_WRITE)) {
    c->rx = board_mem_alloc(sizeof(*c->rx), BOARD_MEM_SPIRAM);
    ok = c->rx != NULL;
    if (ok) {
      sys_ble_rx_init(c->rx);
    }
  }
  if (!ok) {
    free_char(c);
    return NULL;
  }
  return c;
}

err_h sys_ble_char_create(uint16_t svc, uint16_t uuid, sys_ble_chr_flag_e flags, uint16_t tx, const char* name) {
  ERR_CHECK(uuid != 0 && (tx == 0 || (flags & (SYS_BLE_CHR_NOTIFY | SYS_BLE_CHR_INDICATE))), ERR_BAD_ARG);
  ble_char_t* c = new_char(uuid, flags, tx, name);
  SYS_BLE_CHECK_MEM(c != NULL, uuid, sizeof(*c) + tx);
  lock();
  ble_svc_t* s = find_svc(svc);
  err_h err = NULL;
  if (s == NULL) {
    err = ERR_NEW(ERR_BLE_NOT_FOUND, .uuid = svc);
  } else if (s->locked) {
    err = ERR_NEW(ERR_BLE_SVC_LOCKED, .uuid = svc);
  } else if (find_char(uuid, NULL) != NULL) {
    err = ERR_NEW(ERR_BLE_UUID_TAKEN, .uuid = uuid);
  } else {
    LL_APPEND(s->chars, c);
    s->dirty = true;
  }
  unlock();
  if (err != NULL) {
    free_char(c);
  }
  return err;
}

// Its hook hears down at once; NimBLE points at it until its service is rebuilt: freed at the next sync.
err_h sys_ble_char_remove(uint16_t uuid) {
  {
    U_MUTEX_GUARD(g_ble_lock);
    ble_svc_t* s = NULL;
    ble_char_t* c = find_char(uuid, &s);
    ERR_CHECK(c != NULL, ERR_BLE_NOT_FOUND, .uuid = uuid);
    ERR_CHECK(!s->locked, ERR_BLE_SVC_LOCKED, .uuid = s->uuid);
    c->removing = true;
    s->dirty = true;
  }
  tell_hooks();
  return NULL;
}

void sys_ble_apply(void) {
  lock();
  g_ble.apply_retry = false;
  board_deadline_arm(&g_ble.apply, g_ble.connected ? CONFIG_SYS_BLE_APPLY_DELAY_MS : 0);
  unlock();
  wake();
}

void sys_ble_disconnect(void) {
  lock();
  const bool connected = g_ble.connected;
  const uint16_t conn = g_ble.conn;
  unlock();
  // Outside the lock: NimBLE takes the host's. The disconnect event then starts advertising (sys_ble_stack.c).
  const int rc = connected ? sys_ble_stack_terminate(conn) : 0;
  if (rc != 0 && rc != BLE_HS_ENOTCONN) {
    err_report(ERR_NEW(ERR_BLE_STACK, .rc = rc));  // it has no caller to answer
  }
}

err_h sys_ble_status(sys_ble_status_t* out) {
  U_MUTEX_GUARD(g_ble_lock);
  *out = (sys_ble_status_t){.connected = g_ble.connected, .mtu = g_ble.mtu};
  return NULL;
}

err_h sys_ble_list(cmd_out_t* out) {
  const uint8_t none = 0;
  ERR_TRY(cmd_append(out, &none, sizeof(none)));
  err_h err = NULL;
  U_MUTEX_GUARD(g_ble_lock);
  ble_svc_t* s;
  LL_FOREACH(g_ble.services, s) {
    if (s->removing || err != NULL) {
      continue;
    }
    const sys_ble_svc_flag_e flags =
        (s->primary ? SYS_BLE_SVC_PRIMARY : 0u) | (s->locked ? SYS_BLE_SVC_LOCKED : 0u);
    const uint8_t svc[4] = {(uint8_t)s->uuid, (uint8_t)(s->uuid >> 8), flags, 0};
    const uint32_t count_at = out->len + 3u;
    err = cmd_append(out, svc, sizeof(svc));
    out->data[0] += err == NULL ? 1u : 0u;
    ble_char_t* c;
    LL_FOREACH(s->chars, c) {
      if (c->removing || err != NULL) {
        continue;
      }
      const uint8_t chr[5] = {(uint8_t)c->uuid, (uint8_t)(c->uuid >> 8), c->flags, (uint8_t)c->tx_size,
                              (uint8_t)(c->tx_size >> 8)};
      const char* name = c->name != NULL ? c->name : "";
      err = cmd_append(out, chr, sizeof(chr));
      if (err == NULL) {
        err = cmd_append(out, name, (uint32_t)strlen(name) + 1u);
      }
      out->data[count_at] += err == NULL ? 1u : 0u;
    }
  }
  return err;
}

/* ----------------------------------------------------------------------------
 * Sync: the staged table -> NimBLE (the BLE task, under the lock)
 * ------------------------------------------------------------------------- */

/**
 * @brief Deletes a service from NimBLE with g_ble_lock released: the GATT callbacks take it while the host is locked.
 * @param[in] uuid The service UUID
 * @return The error of sys_ble_stack_delete.
 */
static err_h delete_unlocked(uint16_t uuid) {
  unlock();
  err_h err = sys_ble_stack_delete(uuid);
  lock();
  return err;
}

/**
 * @brief Brings one service in line with the staged table. A live service that is not dirty is left alone. Otherwise
 * it is deleted from NimBLE when live, its removed characteristics are taken out, and it is added again.
 * @param[in,out] s The service
 * @return NULL, or the error of the rebuild; a failed rebuild is tried again by the next sync.
 */
static err_h sync_svc(ble_svc_t* s) {
  if (s->registered && !s->dirty) {
    return NULL;
  }
  if (s->registered) {
    ERR_TRY(delete_unlocked(s->uuid));
    s->registered = false;  // a failed rebuild is tried again by the next sync
    sys_ble_free_defs(s->def);
    s->def = NULL;
  }
  ble_char_t *c, *tmp;
  LL_FOREACH_SAFE(s->chars, c, tmp) {
    c->val_handle = 0;
    c->subscribed = false;
    if (c->removing) {
      take_out(s, c);
    }
  }
  struct ble_gatt_svc_def* defs = calloc(2, sizeof(*defs));
  SYS_BLE_CHECK_MEM(defs != NULL, s->uuid, 2 * sizeof(*defs));
  err_h err = sys_ble_compile(&defs[0], s);
  if (err == NULL) {
    mark_compiled(s);
    unlock();
    err = sys_ble_stack_add(s->uuid, defs);  // NimBLE sends Service Changed itself
    lock();
  }
  if (err != NULL) {
    sys_ble_free_defs(defs);
    return err;
  }
  s->def = defs;
  s->registered = true;
  return NULL;
}

/**
 * @brief Whether a removed service with this UUID is still live in NimBLE: its delete failed.
 * @param[in] uuid The service UUID
 * @return true while it is.
 */
static bool still_live(uint16_t uuid) {
  const ble_svc_t* s;
  LL_FOREACH(g_ble.services, s) {
    if (s->removing && s->registered && s->uuid == uuid) {
      return true;
    }
  }
  return false;
}

/**
 * @brief Whether a service went into NimBLE, or out of it. Its error ends here, with g_ble_lock released.
 * @param[in] err    The error, may be NULL
 * @param[in] report false: known already, only freed
 * @return true without an error.
 */
static bool went(err_h err, bool report) {
  if (err == NULL) {
    return true;
  }
  unlock();
  if (report) {
    err_report(err);
  } else {
    err_free(err);
  }
  lock();
  return false;
}

/**
 * @brief Puts the staged table live in NimBLE (BLE task, under g_ble_lock): the removals first, as a service removed and
 * created again in one batch has the same UUID, then each service (sync_svc). One that fails does not keep the others.
 * @param[in] report Whether to report what fails; false on a retry
 * @return false when a service failed: to be tried again.
 */
static bool sync(bool report) {
  bool ok = true;
  ble_svc_t *s, *tmp;
  LL_FOREACH_SAFE(g_ble.services, s, tmp) {
    if (s->removing) {
      if (went(s->registered ? delete_unlocked(s->uuid) : NULL, report)) {
        free_svc(s);
      } else {
        ok = false;
      }
    }
  }
  LL_FOREACH(g_ble.services, s) {
    if (!s->removing && !still_live(s->uuid)) {
      ok = went(sync_svc(s), report) && ok;
    }
  }
  return ok;
}

/* ----------------------------------------------------------------------------
 * TX (the BLE task sends what sys_ble_send queued)
 * ------------------------------------------------------------------------- */

/**
 * @brief sys_ble_send's queue: the characteristic's, when a client is connected (ble_find_f, under g_ble_lock).
 * @param[in]  uuid The characteristic
 * @param[out] tx   Its queue; NULL without a client
 * @return ERR_BLE_NOT_FOUND, ERR_BLE_NO_TX
 */
static err_h find_tx(uint16_t* uuid, link_txq_h* tx) {
  if (!g_ble.connected) {
    return NULL;
  }
  const ble_char_t* c = find_char(*uuid, NULL);
  ERR_CHECK(c != NULL, ERR_BLE_NOT_FOUND, .uuid = *uuid);
  ERR_CHECK(c->tx != NULL, ERR_BLE_NO_TX, .uuid = *uuid);
  *tx = c->tx;
  return NULL;
}

err_h sys_ble_send(uint16_t uuid, cmd_in_t head, cmd_in_t body, cmd_send_flag_e flags, uint32_t wait_ms) {
  return sys_ble_tx_send(find_tx, uuid, head, body, flags, wait_ms);
}

/** @brief The client's link: a packet is a notification or an indication (ble_link_t). */
static int client_write(const ble_out_t* o, const uint8_t* pkt, uint32_t len) {
  return sys_ble_stack_notify(o->conn, o->val_handle, pkt, len, o->indicate);
}

/** @brief Whether the client takes what a characteristic sends: it is live and subscribed. Under g_ble_lock. */
static bool takes(const ble_svc_t* s, const ble_char_t* c) {
  return s->registered && !c->adding && !c->removing && c->tx != NULL && c->val_handle != 0 && c->subscribed;
}

uint32_t sys_ble_value_max(uint16_t uuid) {
  U_MUTEX_GUARD(g_ble_lock);
  if (!g_ble.connected) {
    return 0;
  }
  const uint32_t room = g_ble.mtu - SYS_BLE_ATT_HDR;
  const ble_svc_t* s;
  LL_FOREACH(g_ble.services, s) {
    const ble_char_t* c;
    LL_FOREACH(s->chars, c) {
      if (c->uuid == uuid && takes(s, c)) {
        return room < BLE_ATT_ATTR_MAX_LEN ? room : BLE_ATT_ATTR_MAX_LEN;
      }
    }
  }
  return 0;
}

/** @brief Whether the client is the same and still takes the characteristic's items (ble_link_t, under g_ble_lock). */
static bool client_alive(const ble_out_t* o) {
  if (!g_ble.connected || g_ble.conn != o->conn) {
    return false;
  }
  const ble_svc_t* s;
  LL_FOREACH(g_ble.services, s) {
    const ble_char_t* c;
    LL_FOREACH(s->chars, c) {
      if (c->val_handle == o->val_handle && takes(s, c)) {
        return true;
      }
    }
  }
  return false;
}

/** @brief The next item of a characteristic the client takes (ble_link_t, under g_ble_lock). */
static uint32_t client_take(ble_link_t* link) {
  if (!g_ble.connected) {
    return 0;
  }
  const ble_svc_t* s;
  LL_FOREACH(g_ble.services, s) {
    const ble_char_t* c;
    LL_FOREACH(s->chars, c) {
      if (!takes(s, c)) {
        continue;
      }
      const ble_out_t o = {.conn = g_ble.conn,
                           .val_handle = c->val_handle,
                           .room = (uint16_t)(g_ble.mtu - SYS_BLE_ATT_HDR),
                           .indicate = (c->flags & SYS_BLE_CHR_INDICATE) != 0,
                           .framed = (c->flags & SYS_BLE_CHR_FRAMED) != 0};
      const uint32_t len = sys_ble_tx_take(link, c->tx, &o);
      if (len > 0) {
        return len;
      }
    }
  }
  return 0;
}

/** @brief The client's item (BLE task only). */
static U_PSRAM_BSS uint8_t s_client_item[CMD_FRAME_MAX];
/** @brief The client's link (BLE task only). */
static ble_link_t s_client = {
    .take = client_take, .write = client_write, .alive = client_alive, .item = s_client_item};

void sys_ble_task(void* arg) {
  (void)arg;
  bool held = false;  // an item waits for NimBLE's buffers
  while (true) {
    lock();
    const TickType_t apply = board_deadline_left(&g_ble.apply);
    unlock();
    const TickType_t central = sys_ble_central_wait();
    TickType_t wait = apply < central ? apply : central;
    if (held && wait > MSEC(HELD_RETRY_MS)) {
      wait = MSEC(HELD_RETRY_MS);
    }
    xSemaphoreTake(g_ble_wake, wait);

    lock();
    // An apply that came meanwhile tries what failed too.
    if (board_deadline_take(&g_ble.apply) && !sync(!g_ble.apply_retry) && !g_ble.apply.armed) {
      g_ble.apply_retry = true;
      board_deadline_arm(&g_ble.apply, CONFIG_SYS_BLE_APPLY_RETRY_MS);
    }
    unlock();
    free_dead();

    sys_ble_central_step();

    // Both links in turn, and not to the end: a busy one holds up neither the other link nor the table.
    bool more = true;
    for (uint32_t n = 0; more && n < TX_ROUNDS; n++) {
      const sys_ble_tx_e client = sys_ble_tx_next(&s_client);
      const sys_ble_tx_e peer = sys_ble_central_send_next();
      more = client == BLE_TX_SENT || peer == BLE_TX_SENT;
      held = client == BLE_TX_HELD || peer == BLE_TX_HELD;
    }
    if (more) {
      vTaskDelay(1);  // let IDLE0 feed task_wdt during sustained TX bursts
      sys_ble_wake();
    }
  }
}

/* ----------------------------------------------------------------------------
 * RX and the connection (the host task)
 * ------------------------------------------------------------------------- */

void sys_ble_rx_init(ble_rx_t* rx) {
  link_frame_rx_init(&rx->frame, LINK_FRAME_PACKET, rx->buf, sizeof(rx->buf));
}

uint32_t sys_ble_rx_packet(ble_rx_t* rx, uint16_t uuid, const uint8_t* data, uint32_t len) {
  cmd_in_t in = {.data = data, .len = len};
  const link_frame_got_e got = link_frame_rx(&rx->frame, &in);
  if (got == LINK_FRAME_LOST) {
    err_report(ERR_NEW(ERR_BLE_FRAG, .uuid = uuid, .hdr = data[0], .want = rx->frame.expected));
  } else if (got == LINK_FRAME_TOO_LONG) {
    err_report(ERR_NEW(ERR_BLE_TOO_LONG, .uuid = uuid, .len = (uint16_t)rx->frame.len, .max = sizeof(rx->buf)));
  }
  return got == LINK_FRAME_READY ? rx->frame.len : 0;
}

/** @brief The connected central uses the board: it is the client, and nobody else is let in. */
static void make_client(void) {
  lock();
  const bool now = g_ble.connected && !g_ble.client;
  g_ble.client = g_ble.connected;
  unlock();
  if (now) {
    sys_ble_stack_hide();
  }
}

bool sys_ble_is_conn(uint16_t conn) {
  U_MUTEX_GUARD(g_ble_lock);
  return g_ble.connected && g_ble.conn == conn;
}

int sys_ble_on_write(uint16_t uuid, const uint8_t* data, uint32_t len) {
  U_MUTEX_GUARD(g_ble_calls);  // until the end: what is taken out of the table meanwhile is freed after it (free_dead)
  lock();
  const ble_char_t* c = find_char(uuid, NULL);
  const sys_ble_rx_f cb = c != NULL ? c->cb : NULL;
  void* ctx = c != NULL ? c->ctx : NULL;
  ble_rx_t* rx = c != NULL ? c->rx : NULL;
  unlock();
  if (cb != NULL && rx != NULL) {  // the host task only joins frames
    len = sys_ble_rx_packet(rx, uuid, data, len);
    data = rx->buf;
  }
  if (cb != NULL && len > 0) {
    cb(ctx, data, len);
  }
  make_client();
  return cb != NULL ? 0 : BLE_ATT_ERR_WRITE_NOT_PERMITTED;
}

uint32_t sys_ble_char_name(uint16_t uuid, char* out, uint32_t cap) {
  U_MUTEX_GUARD(g_ble_lock);
  const ble_char_t* c = find_char(uuid, NULL);
  const uint32_t len = c != NULL && c->name != NULL ? (uint32_t)strlen(c->name) : 0;
  const uint32_t n = len < cap ? len : cap;
  if (n > 0) {
    memcpy(out, c->name, n);
  }
  return n;
}

bool sys_ble_on_connect(uint16_t conn, uint16_t mtu) {
  lock();
  const bool taken = g_ble.connected && g_ble.client;
  const bool idle = g_ble.connected && !g_ble.client;
  const uint16_t before = g_ble.conn;
  unlock();
  if (taken) {
    return false;
  }
  if (idle) {
    sys_ble_on_disconnect(before);
    (void)sys_ble_stack_terminate(before);  // gone by itself meanwhile: nothing to do
  }
  lock();
  g_ble.connected = true;
  g_ble.client = false;
  g_ble.conn = conn;
  g_ble.mtu = mtu;
  unlock();
  tell_hooks();
  return true;
}

void sys_ble_on_disconnect(uint16_t conn) {
  lock();
  if (!g_ble.connected || g_ble.conn != conn) {
    unlock();
    return;  // one that was refused, or that made room for the central connected now
  }
  g_ble.connected = false;
  g_ble.client = false;
  g_ble.conn = 0;
  g_ble.mtu = BLE_ATT_MTU_DFLT;
  ble_svc_t* s;
  LL_FOREACH(g_ble.services, s) {
    ble_char_t* c;
    LL_FOREACH(s->chars, c) {
      c->subscribed = false;
      if (c->tx != NULL) {
        link_txq_clear(c->tx);
      }
      if (c->rx != NULL) {
        sys_ble_rx_init(c->rx);
      }
    }
  }
  // No answer has to go out before a table change any more: a client that comes back finds the new table.
  const bool apply = g_ble.apply.armed && !g_ble.apply_retry;
  if (apply) {
    board_deadline_arm(&g_ble.apply, 0);
  }
  unlock();
  if (apply) {
    wake();
  }
  tell_hooks();
}

void sys_ble_on_mtu(uint16_t mtu) {
  U_MUTEX_GUARD(g_ble_lock);
  g_ble.mtu = mtu;
}

void sys_ble_on_subscribe(uint16_t val_handle, bool subscribed) {
  bool found = false;
  lock();
  ble_svc_t* s;
  LL_FOREACH(g_ble.services, s) {
    ble_char_t* c;
    LL_FOREACH(s->chars, c) {
      if (c->val_handle == val_handle) {
        c->subscribed = subscribed;
        found = true;
      }
    }
  }
  unlock();
  if (found && subscribed) {  // not NimBLE's own (Service Changed): a PC's Bluetooth takes that one for no app
    make_client();
  }
  wake();
}

/* ----------------------------------------------------------------------------
 * Init
 * ------------------------------------------------------------------------- */

/**
 * @brief Boot: adds one staged service to NimBLE as its own definition (what a later sync does for one), before the host
 * runs. The characteristics were made by the providers; a service locked at the first start is never rebuilt, which
 * would drop the client's subscriptions under its session.
 * @param[in,out] s The service; its definition is kept in s->def
 * @return NULL, or the error of the compile or of NimBLE.
 */
static err_h add_boot_svc(ble_svc_t* s) {
  struct ble_gatt_svc_def* defs = calloc(2, sizeof(*defs));
  SYS_BLE_CHECK_MEM(defs != NULL, s->uuid, 2 * sizeof(*defs));
  err_h err = sys_ble_compile(&defs[0], s);
  if (err == NULL) {
    err = sys_ble_stack_add_boot(defs);
  }
  if (err != NULL) {
    sys_ble_free_defs(defs);
    return err;
  }
  s->def = defs;  // NimBLE keeps pointing at it
  mark_compiled(s);
  s->registered = true;
  return NULL;
}

err_h sys_ble_start(uint16_t adv_service) {
  ERR_TRY(sys_ble_stack_init(adv_service));
  lock();
  err_h err = NULL;
  ble_svc_t* s;
  LL_FOREACH(g_ble.services, s) {
    if (err == NULL && !s->removing) {
      err = add_boot_svc(s);
    }
  }
  board_deadline_cancel(&g_ble.apply);
  unlock();
  ERR_TRY(err);
  ERR_TRY(sys_ble_stack_run());
  U_TASK_START(ble_task_h, sys_ble_task, NULL, CONFIG_SYS_BLE_TASK_PRIO, U_CORE_IO);
  return NULL;
}
