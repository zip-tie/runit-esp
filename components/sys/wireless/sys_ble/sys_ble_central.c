/**
 * @file sys_ble_central.c
 * @brief The outgoing BLE central link to another runIT board, and the scan for boards (sys_ble_central): connect,
 *        discover, subscribe, reconnect, framed TX and RX.
 */
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "host/ble_hs.h"
#include "host/ble_uuid.h"
#include "sys_ble_internal.h"
#include "utils.h"

#define TAG __FILE_NAME__

#define SCAN_DEFAULT_MS         3000u
#define SCAN_MAX_MS             10000u
#define SCAN_MAX_PEERS          16u
#define SCAN_NAME_MAX           16u
#define CENTRAL_CONN_TIMEOUT_MS 4000u
#define CENTRAL_RECONNECT_MS    1000u
#define UUID_CCCD               0x2902u
#define CONN_SCAN_ITVL          0x0060u  // 60 ms
#define CONN_SCAN_WINDOW        0x0010u  // 10 ms (fits between 15 ms concurrent peripheral events)
#define CONN_ITVL               6u       // 7.5 ms (1.25 ms units), the shortest: a call to the peer takes two
#define CONN_ITVL_MAX           24u      // 30 ms: the longest the link is asked for
#define CONN_TIMEOUT_UNITS      256u     // 2.56 s supervision timeout

/** @brief A board a scan found: its address, its signal and its name (NUL-terminated, cut to SCAN_NAME_MAX). */
typedef struct {
  uint8_t addr_type;
  uint8_t addr[6];
  int8_t rssi;
  char name[SCAN_NAME_MAX];
} scan_peer_t;

/**
 * @brief The central link and the scan: the state of the one outgoing link and of the scan. The scan fields and the
 * link fields are guarded by g_ble_lock; the GATT handles are used by the host task.
 *
 * NimBLE makes one connect attempt at a time and ends each one with an event, a cancelled one too: CONNECT, or only
 * DISCONNECT when the peer was gone before NimBLE told of the connection. `connecting` is set until then, and neither a
 * scan nor another attempt can start before. A link that was closed still has events
 * to come: `link` numbers the links, and an event of another number is not this one's.
 */
static struct {
  bool synced;
  uint8_t own_addr_type;
  uint16_t adv_service;

  // Scan state (protected by g_ble_lock)
  bool scanning;     // asked for: it runs, or waits for the end of a connect attempt
  uint16_t scan_ms;  // the length of the scan to start, 0: none waits
  uint8_t scan_count;
  scan_peer_t scan_peers[SCAN_MAX_PEERS];

  // Central link state (protected by g_ble_lock)
  uint8_t link;     // the number of the link, new with every close
  bool wanted;
  bool connecting;  // a connect attempt is on, maybe a closed link's
  uint8_t attempt;  // the number of the link that attempt is made for
  bool connected;
  bool ready;  // GATT discovered and CCCD subscribed
  bool up;     // last state reported to hook
  board_deadline_t reconnect;  // the next connect attempt
  ble_addr_t target;
  uint16_t svc_uuid;
  uint16_t chr_uuid;
  uint16_t conn;
  uint16_t mtu;
  uint16_t svc_start;
  uint16_t svc_end;
  uint16_t session_val;
  uint16_t session_end;
  uint16_t session_cccd;
  bool in_session;  // discovery: the last characteristic found is the session's, the next one ends it
  link_txq_h tx;
  sys_ble_rx_f cb;
  void* ctx;
} s_cl = {.mtu = BLE_ATT_MTU_DFLT};

/** @brief The central link's way in (NimBLE's host task only). */
static U_PSRAM_BSS ble_rx_t s_rx;

/** @brief Whether a connect attempt may start: a link is wanted, and no attempt or scan is on. Under g_ble_lock. */
static bool may_connect(void) {
  return s_cl.wanted && s_cl.synced && !s_cl.connected && !s_cl.connecting && !s_cl.scanning;
}

/**
 * @brief Arms the next connect attempt when a link is wanted. Not while an attempt or a scan is on: its end arms it.
 * The caller holds g_ble_lock and wakes the BLE task.
 * @param[in] ms How long to wait first
 */
static void reconnect_in(uint32_t ms) {
  if (may_connect()) {
    board_deadline_arm(&s_cl.reconnect, ms);
  }
}

void sys_ble_central_on_sync(uint8_t own_addr_type, uint16_t adv_service) {
  lock();
  s_cl.synced = true;
  s_cl.own_addr_type = own_addr_type;
  s_cl.adv_service = adv_service;
  reconnect_in(0);
  unlock();
  sys_ble_wake();
}

/* ----------------------------------------------------------------------------
 * Scan (BLE_OP_SCAN)
 * ------------------------------------------------------------------------- */

/**
 * @brief Whether an advertisement carries the 16-bit service UUID.
 * @param[in] fields The parsed advertisement fields
 * @param[in] uuid  The service UUID
 * @return true when it is listed.
 */
static bool has_adv_service(const struct ble_hs_adv_fields* fields, uint16_t uuid) {
  for (uint8_t i = 0; i < fields->num_uuids16; i++) {
    if (fields->uuids16[i].value == uuid) {
      return true;
    }
  }
  return false;
}

/** @brief The scan is over, or did not start: the link is wanted again. */
static void scan_ended(void) {
  lock();
  s_cl.scanning = false;
  reconnect_in(0);
  unlock();
  sys_ble_wake();
}

/**
 * @brief NimBLE's scan callback: records each board that advertises the board's service (strongest signal kept, one
 * entry per address, up to SCAN_MAX_PEERS); at the end of the scan the link is wanted again (reconnect).
 * @param[in] event The GAP event: a discovery or the end of the scan
 * @param[in] arg   Unused
 * @return 0.
 */
static int scan_gap_event(struct ble_gap_event* event, void* arg) {
  (void)arg;
  if (event->type == BLE_GAP_EVENT_DISC) {
    struct ble_hs_adv_fields fields;
    if (ble_hs_adv_parse_fields(&fields, event->disc.data, event->disc.length_data) != 0) {
      return 0;
    }
    U_MUTEX_GUARD(g_ble_lock);
    const uint16_t want = s_cl.adv_service;
    int idx = -1;
    for (uint8_t i = 0; i < s_cl.scan_count; i++) {
      if (s_cl.scan_peers[i].addr_type == event->disc.addr.type &&
          memcmp(s_cl.scan_peers[i].addr, event->disc.addr.val, 6) == 0) {
        idx = i;
        break;
      }
    }
    if (idx < 0 && has_adv_service(&fields, want) && s_cl.scan_count < SCAN_MAX_PEERS) {
      idx = s_cl.scan_count++;
      memset(&s_cl.scan_peers[idx], 0, sizeof(s_cl.scan_peers[idx]));
      s_cl.scan_peers[idx].addr_type = event->disc.addr.type;
      memcpy(s_cl.scan_peers[idx].addr, event->disc.addr.val, 6);
    }
    if (idx >= 0) {
      s_cl.scan_peers[idx].rssi = event->disc.rssi;
      if (fields.name != NULL && fields.name_len > 0) {
        const size_t n = fields.name_len < SCAN_NAME_MAX - 1u ? fields.name_len : SCAN_NAME_MAX - 1u;
        memcpy(s_cl.scan_peers[idx].name, fields.name, n);
        s_cl.scan_peers[idx].name[n] = '\0';
      }
    }
    return 0;
  }
  if (event->type == BLE_GAP_EVENT_DISC_COMPLETE) {
    scan_ended();
  }
  return 0;
}

/**
 * @brief Starts the scan that waits, if one does. Called when no connect attempt is on.
 * @return NULL, or ERR_BLE_STACK when NimBLE refuses the scan: it is over then.
 */
static err_h scan_go(void) {
  lock();
  const uint16_t dur = s_cl.scan_ms;
  s_cl.scan_ms = 0;
  const uint8_t own_addr_type = s_cl.own_addr_type;
  unlock();
  if (dur == 0) {
    return NULL;
  }
  if (ble_gap_disc_active()) {
    (void)ble_gap_disc_cancel();
  }
  const struct ble_gap_disc_params params = {
      .itvl = BLE_GAP_SCAN_FAST_INTERVAL_MIN,
      .window = BLE_GAP_SCAN_FAST_WINDOW,
      .filter_policy = BLE_HCI_SCAN_FILT_NO_WL,
      .passive = 0,
      .filter_duplicates = 0,
  };
  const int rc = ble_gap_disc(own_addr_type, dur, &params, scan_gap_event, NULL);
  if (rc != 0) {
    scan_ended();
    return ERR_NEW(ERR_BLE_STACK, .rc = rc);
  }
  return NULL;
}

err_h sys_ble_scan_start(uint16_t duration_ms) {
  bool connecting;
  {
    U_MUTEX_GUARD(g_ble_lock);
    ERR_CHECK(s_cl.synced, ERR_BLE_STACK, .rc = BLE_HS_ENOTSYNCED);
    s_cl.scan_ms = duration_ms == 0 ? SCAN_DEFAULT_MS : duration_ms > SCAN_MAX_MS ? SCAN_MAX_MS : duration_ms;
    s_cl.scan_count = 0;
    s_cl.scanning = true;
    board_deadline_cancel(&s_cl.reconnect);
    connecting = s_cl.connecting;
  }
  if (connecting) {
    (void)ble_gap_conn_cancel();  // what ends the attempt starts the scan
    return NULL;
  }
  return scan_go();
}

err_h sys_ble_scan_read(cmd_out_t* out) {
  scan_peer_t copy[SCAN_MAX_PEERS];
  uint8_t count = 0;
  uint8_t scanning = 0;
  lock();
  scanning = s_cl.scanning ? 1u : 0u;
  count = s_cl.scan_count;
  if (count > 0) {
    memcpy(copy, s_cl.scan_peers, count * sizeof(copy[0]));
  }
  unlock();
  const uint8_t hdr[2] = {scanning, count};
  ERR_TRY(cmd_append(out, hdr, sizeof(hdr)));
  for (uint8_t i = 0; i < count; i++) {
    uint8_t row[8 + SCAN_NAME_MAX] = {0};
    row[0] = copy[i].addr_type;
    memcpy(row + 1, copy[i].addr, 6);
    row[7] = (uint8_t)copy[i].rssi;
    memcpy(row + 8, copy[i].name, SCAN_NAME_MAX);
    ERR_TRY(cmd_append(out, row, sizeof(row)));
  }
  return NULL;
}

/* ----------------------------------------------------------------------------
 * Central GATT discovery & subscription (host task)
 * ------------------------------------------------------------------------- */

/**
 * @brief Ends a central connection that failed (its discovery or its subscription); the link reconnects later.
 * @param[in] conn The connection handle
 */
static void central_fail(uint16_t conn) {
  (void)ble_gap_terminate(conn, BLE_ERR_REM_USER_CONN_TERM);
}

/**
 * @brief The central link is ready (discovered and subscribed): reports UP to the hook, once per connection.
 * @param[in] conn The connection handle
 */
static void mark_ready(uint16_t conn) {
  {
    U_MUTEX_GUARD(g_ble_calls);
    lock();
    sys_ble_rx_f cb = NULL;
    void* ctx = NULL;
    if (s_cl.wanted && s_cl.connected && s_cl.conn == conn && !s_cl.ready && s_cl.cb != NULL) {
      s_cl.ready = true;
      s_cl.up = true;
      cb = s_cl.cb;
      ctx = s_cl.ctx;
    }
    unlock();
    if (cb != NULL) {
      ESP_LOGI(TAG, "central ready (conn %u, MTU %u)", conn, s_cl.mtu);
      cb(ctx, NULL, 1u);
    }
  }
  sys_ble_wake();
}

/**
 * @brief Result of the session CCCD subscription. A failure ends the connection; after a success the link is ready.
 * @param[in] conn  The connection handle
 * @param[in] error The NimBLE result
 * @param[in] attr  Unused
 * @param[in] arg   Unused
 * @return 0.
 */
static int on_sub_session(uint16_t conn, const struct ble_gatt_error* error, struct ble_gatt_attr* attr, void* arg) {
  (void)attr;
  (void)arg;
  if (error->status != 0) {
    ESP_LOGW(TAG, "central session subscribe failed: %d", error->status);
    central_fail(conn);
    return 0;
  }
  mark_ready(conn);
  return 0;
}

/**
 * @brief Writes the session characteristic's CCCD to subscribe to its notifications. Ends the connection when the CCCD
 * is unknown or the write fails.
 * @param[in] conn The connection handle
 */
static void subscribe_session(uint16_t conn) {
  lock();
  const uint16_t session_cccd = (s_cl.connected && s_cl.conn == conn) ? s_cl.session_cccd : 0u;
  unlock();
  if (session_cccd == 0) {
    central_fail(conn);
    return;
  }
  const uint8_t cccd[2] = {0x01, 0x00};
  if (ble_gattc_write_flat(conn, session_cccd, cccd, sizeof(cccd), on_sub_session, NULL) != 0) {
    central_fail(conn);
  }
}

/**
 * @brief Descriptor discovery in the session characteristic: keeps the CCCD handle; at the end, subscribes the session.
 * @param[in] conn           The connection handle
 * @param[in] error          The NimBLE result
 * @param[in] chr_val_handle The characteristic's value handle (unused)
 * @param[in] dsc            The descriptor found, NULL at the end
 * @param[in] arg            Unused
 * @return 0.
 */
static int on_disc_session_dsc(uint16_t conn, const struct ble_gatt_error* error, uint16_t chr_val_handle,
                               const struct ble_gatt_dsc* dsc, void* arg) {
  (void)chr_val_handle;
  (void)arg;
  if (error->status == 0 && dsc != NULL) {
    if (ble_uuid_u16(&dsc->uuid.u) == UUID_CCCD) {
      U_MUTEX_GUARD(g_ble_lock);
      if (s_cl.connected && s_cl.conn == conn) {
        s_cl.session_cccd = dsc->handle;
      }
    }
    return 0;
  }
  if (error->status != BLE_HS_EDONE) {
    central_fail(conn);
    return 0;
  }
  subscribe_session(conn);
  return 0;
}

/**
 * @brief Characteristic discovery in the service: records the session's value handle and its end; at the end, discovers
 * the session characteristic's descriptors.
 * @param[in] conn  The connection handle
 * @param[in] error The NimBLE result
 * @param[in] chr   The characteristic found, NULL at the end
 * @param[in] arg   Unused
 * @return 0.
 */
static int on_disc_chr(uint16_t conn, const struct ble_gatt_error* error, const struct ble_gatt_chr* chr, void* arg) {
  (void)arg;
  if (error->status == 0 && chr != NULL) {
    const uint16_t u16 = ble_uuid_u16(&chr->uuid.u);
    U_MUTEX_GUARD(g_ble_lock);
    if (s_cl.connected && s_cl.conn == conn) {
      if (s_cl.in_session && chr->def_handle > 0) {
        s_cl.session_end = (uint16_t)(chr->def_handle - 1u);
      }
      s_cl.in_session = u16 == s_cl.chr_uuid;
      if (s_cl.in_session) {
        s_cl.session_val = chr->val_handle;
        s_cl.session_end = s_cl.svc_end;
      }
    }
    return 0;
  }
  if (error->status != BLE_HS_EDONE) {
    central_fail(conn);
    return 0;
  }
  lock();
  const bool ok = s_cl.connected && s_cl.conn == conn && s_cl.session_val != 0 && s_cl.session_val < s_cl.session_end;
  const uint16_t sv = s_cl.session_val;
  const uint16_t se = s_cl.session_end;
  unlock();
  if (!ok || ble_gattc_disc_all_dscs(conn, sv, se, on_disc_session_dsc, NULL) != 0) {
    central_fail(conn);
  }
  return 0;
}

/**
 * @brief Service discovery of the peer's service: records its handle range; at the end, discovers its characteristics.
 * @param[in] conn  The connection handle
 * @param[in] error The NimBLE result
 * @param[in] svc   The service found, NULL at the end
 * @param[in] arg   Unused
 * @return 0.
 */
static int on_disc_svc(uint16_t conn, const struct ble_gatt_error* error, const struct ble_gatt_svc* svc, void* arg) {
  (void)arg;
  if (error->status == 0 && svc != NULL) {
    U_MUTEX_GUARD(g_ble_lock);
    if (s_cl.connected && s_cl.conn == conn) {
      s_cl.svc_start = svc->start_handle;
      s_cl.svc_end = svc->end_handle;
    }
    return 0;
  }
  if (error->status != BLE_HS_EDONE) {
    central_fail(conn);
    return 0;
  }
  lock();
  const bool ok = s_cl.connected && s_cl.conn == conn && s_cl.svc_start != 0;
  const uint16_t start = s_cl.svc_start;
  const uint16_t end = s_cl.svc_end;
  s_cl.in_session = false;
  unlock();
  if (!ok || ble_gattc_disc_all_chrs(conn, start, end, on_disc_chr, NULL) != 0) {
    central_fail(conn);
  }
  return 0;
}

/**
 * @brief MTU exchange done: keeps the MTU (at least the default) and discovers the peer's service by its UUID.
 * @param[in] conn  The connection handle
 * @param[in] error The NimBLE result
 * @param[in] mtu   The MTU the exchange gave
 * @param[in] arg   Unused
 * @return 0.
 */
static int on_mtu(uint16_t conn, const struct ble_gatt_error* error, uint16_t mtu, void* arg) {
  (void)arg;
  lock();
  const bool ok = s_cl.connected && s_cl.conn == conn;
  const uint16_t svc_uuid = s_cl.svc_uuid;
  if (ok) {
    const uint16_t cur = error->status == 0 && mtu >= BLE_ATT_MTU_DFLT ? mtu : ble_att_mtu(conn);
    s_cl.mtu = cur >= BLE_ATT_MTU_DFLT ? cur : BLE_ATT_MTU_DFLT;
  }
  unlock();
  if (!ok) {
    return 0;
  }
  const ble_uuid16_t uuid = BLE_UUID16_INIT(svc_uuid);
  if (ble_gattc_disc_svc_by_uuid(conn, &uuid.u, on_disc_svc, NULL) != 0) {
    central_fail(conn);
  }
  return 0;
}

/* ----------------------------------------------------------------------------
 * Central GAP events (host task)
 * ------------------------------------------------------------------------- */

/** @brief Forgets the link's connection: it ended, or the link was closed. The caller holds g_ble_lock. */
static void drop_connection(void) {
  s_cl.connected = false;
  s_cl.ready = false;
  s_cl.up = false;
  s_cl.conn = 0;
  s_cl.mtu = BLE_ATT_MTU_DFLT;
}

/**
 * @brief The end of a connect attempt: the link is connected and the MTU exchange starts, or it is tried again later. A
 * connection of a link that was closed meanwhile is dropped. A scan that waited for the end starts.
 * @param[in] status NimBLE's result, 0 when it connected
 * @param[in] conn   The connection handle, when it connected
 * @param[in] link   The number of the link the attempt was made for
 */
static void on_attempt_end(int status, uint16_t conn, uint8_t link) {
  const uint16_t mtu = status == 0 ? ble_att_mtu(conn) : 0;
  lock();
  const bool mine = s_cl.link == link;
  s_cl.connecting = false;
  if (status == 0 && mine) {
    s_cl.connected = true;
    s_cl.ready = false;
    s_cl.conn = conn;
    s_cl.mtu = mtu >= BLE_ATT_MTU_DFLT ? mtu : BLE_ATT_MTU_DFLT;
    s_cl.svc_start = 0;
    s_cl.svc_end = 0;
    s_cl.session_val = 0;
    s_cl.session_end = 0;
    s_cl.session_cccd = 0;
    s_cl.in_session = false;
    sys_ble_rx_init(&s_rx);
  }
  reconnect_in(mine ? CENTRAL_RECONNECT_MS : 0);  // the link opened since has not been tried yet
  unlock();
  sys_ble_wake();
  if (status == 0) {
    ESP_LOGI(TAG, "central connected (handle %u)%s", conn, mine ? "" : ", closed meanwhile");
    if (!mine || ble_gattc_exchange_mtu(conn, on_mtu, NULL) != 0) {
      central_fail(conn);
    }
  }
  err_report(scan_go());
}

/**
 * @brief NimBLE's GAP callback of the central link: the end of a connect attempt, a disconnect (reconnect later; of a
 * connection it never told of: the end of the attempt), a notification, the MTU, and the peer's wish for other connection parameters, which is refused.
 * @param[in] event The GAP event
 * @param[in] arg   The number of the link it was connected for (s_cl.link)
 * @return 0, or the reason a wish is refused with
 */
static int central_gap_event(struct ble_gap_event* event, void* arg) {
  const uint8_t link = (uint8_t)(uintptr_t)arg;
  switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
      on_attempt_end(event->connect.status, event->connect.conn_handle, link);
      return 0;

    case BLE_GAP_EVENT_DISCONNECT: {
      ESP_LOGI(TAG, "central disconnected (reason 0x%x)", event->disconnect.reason);
      lock();
      const bool untold = s_cl.connecting && s_cl.attempt == link;
      unlock();
      if (untold) {
        on_attempt_end(event->disconnect.reason, 0, link);
        return 0;
      }
      {
        U_MUTEX_GUARD(g_ble_calls);
        lock();
        const bool mine = s_cl.link == link;  // else a closed link's: the hook of this one hears nothing of it
        const bool was_up = mine && s_cl.up;
        const sys_ble_rx_f cb = s_cl.cb;
        void* ctx = s_cl.ctx;
        if (mine) {
          drop_connection();
          if (s_cl.tx != NULL) {
            link_txq_clear(s_cl.tx);
          }
          reconnect_in(CENTRAL_RECONNECT_MS);
        }
        unlock();
        if (was_up && cb != NULL) {
          cb(ctx, NULL, 0u);
        }
      }
      sys_ble_wake();
      return 0;
    }

    case BLE_GAP_EVENT_NOTIFY_RX: {
      uint32_t len = OS_MBUF_PKTLEN(event->notify_rx.om);
      if (len == 0 || len > sizeof(g_ble_host_pkt)) {
        return 0;
      }
      os_mbuf_copydata(event->notify_rx.om, 0, (int)len, g_ble_host_pkt);

      U_MUTEX_GUARD(g_ble_calls);
      lock();
      const bool active = s_cl.connected && s_cl.conn == event->notify_rx.conn_handle && s_cl.ready && s_cl.cb != NULL;
      const bool is_session = active && event->notify_rx.attr_handle == s_cl.session_val;
      const sys_ble_rx_f cb = s_cl.cb;
      void* ctx = s_cl.ctx;
      const uint16_t chr_uuid = s_cl.chr_uuid;
      unlock();
      if (is_session) {
        len = sys_ble_rx_packet(&s_rx, chr_uuid, g_ble_host_pkt, len);
        if (len > 0) {
          cb(ctx, s_rx.buf, len);
        }
      }
      return 0;
    }

    case BLE_GAP_EVENT_MTU: {
      U_MUTEX_GUARD(g_ble_lock);
      if (s_cl.connected && s_cl.conn == event->mtu.conn_handle && event->mtu.value >= BLE_ATT_MTU_DFLT) {
        s_cl.mtu = event->mtu.value;
      }
      return 0;
    }

    // Every board asks its central for its app's interval (sys_ble_stack.c). Between boards it stays the shortest: the
    // wish is refused, because an answer with other values than the asked ones is not kept by the controller.
    case BLE_GAP_EVENT_CONN_UPDATE_REQ:
    case BLE_GAP_EVENT_L2CAP_UPDATE_REQ:  // the same wish, of a controller without that procedure
      return BLE_ERR_CONN_PARMS;

    default:
      return 0;
  }
}

/* ----------------------------------------------------------------------------
 * Open, close, send, and BLE task step
 * ------------------------------------------------------------------------- */

err_h sys_ble_central_open(uint8_t addr_type, const uint8_t addr[6], uint16_t svc, uint16_t chr, uint16_t tx_bytes,
                           sys_ble_rx_f cb, void* ctx) {
  ERR_CHECK(addr != NULL && svc != 0 && chr != 0 && tx_bytes > 0 && cb != NULL, ERR_BAD_ARG);
  link_txq_h tx = sys_ble_tx_create(tx_bytes, true);
  SYS_BLE_CHECK_MEM(tx != NULL, chr, tx_bytes);

  lock();
  const bool busy = s_cl.wanted || s_cl.cb != NULL;
  if (!busy) {
    s_cl.wanted = true;
    s_cl.target.type = addr_type;
    memcpy(s_cl.target.val, addr, 6);
    s_cl.svc_uuid = svc;
    s_cl.chr_uuid = chr;
    s_cl.tx = tx;
    s_cl.cb = cb;
    s_cl.ctx = ctx;
    reconnect_in(0);
  }
  unlock();
  if (busy) {
    link_txq_free(tx);
    return ERR_NEW(ERR_BLE_HOOK, .uuid = chr);
  }
  sys_ble_wake();
  return NULL;
}

void sys_ble_central_close(void* ctx) {
  lock();
  if (s_cl.ctx != ctx) {
    unlock();
    return;
  }
  const bool was_conn = s_cl.connected;
  const uint16_t conn = s_cl.conn;
  const bool was_connecting = s_cl.connecting;
  link_txq_h tx = s_cl.tx;
  s_cl.link++;  // what NimBLE still tells about this link is not the next one's
  s_cl.wanted = false;
  drop_connection();
  board_deadline_cancel(&s_cl.reconnect);
  s_cl.cb = NULL;
  s_cl.ctx = NULL;
  s_cl.tx = NULL;
  unlock();

  sys_ble_hooks_done();  // the provider goes next

  if (was_connecting) {
    (void)ble_gap_conn_cancel();
  }
  if (was_conn) {
    (void)ble_gap_terminate(conn, BLE_ERR_REM_USER_CONN_TERM);
  }
  link_txq_free(tx);
}

/**
 * @brief sys_ble_central_send's queue, when the link is ready (ble_find_f, under g_ble_lock).
 * @param[out] uuid The peer's session characteristic
 * @param[out] tx   The link's queue; NULL while it is not connected and subscribed
 * @return NULL.
 */
static err_h find_tx(uint16_t* uuid, link_txq_h* tx) {
  *uuid = s_cl.chr_uuid;
  *tx = s_cl.ready ? s_cl.tx : NULL;
  return NULL;
}

err_h sys_ble_central_send(cmd_in_t data, uint8_t flags, uint32_t wait_ms) {
  return sys_ble_tx_send(find_tx, 0, data, flags, wait_ms);
}

TickType_t sys_ble_central_wait(void) {
  U_MUTEX_GUARD(g_ble_lock);
  return may_connect() ? board_deadline_left(&s_cl.reconnect) : portMAX_DELAY;
}

/** @brief The central link: a packet is a write without a response (ble_link_t). */
static int peer_write(const ble_out_t* o, const uint8_t* pkt, uint32_t len) {
  return ble_gattc_write_no_rsp_flat(o->conn, o->val_handle, pkt, (uint16_t)len);
}

/** @brief Whether the peer is still the same, and ready (ble_link_t, under g_ble_lock). */
static bool peer_alive(const ble_out_t* o) {
  return s_cl.connected && s_cl.ready && s_cl.conn == o->conn;
}

/** @brief The peer's next frame (ble_link_t, under g_ble_lock). */
static uint32_t peer_take(ble_link_t* link) {
  if (!s_cl.ready || !s_cl.connected || s_cl.tx == NULL || s_cl.session_val == 0) {
    return 0;
  }
  const ble_out_t o = {.conn = s_cl.conn,
                       .val_handle = s_cl.session_val,
                       .room = (uint16_t)(s_cl.mtu - SYS_BLE_ATT_HDR),
                       .framed = true};
  return sys_ble_tx_take(link, s_cl.tx, &o);
}

/** @brief The central link's item (BLE task only). */
static U_PSRAM_BSS uint8_t s_peer_item[CMD_FRAME_MAX];
/** @brief The central link (BLE task only). */
static ble_link_t s_peer = {.take = peer_take, .write = peer_write, .alive = peer_alive, .item = s_peer_item};

ble_tx_e sys_ble_central_send_next(void) {
  return sys_ble_tx_next(&s_peer);
}

void sys_ble_central_step(void) {
  lock();
  const bool start_conn = may_connect() && board_deadline_take(&s_cl.reconnect);
  const ble_addr_t target = s_cl.target;
  const uint8_t own_addr_type = s_cl.own_addr_type;
  const uint8_t link = s_cl.link;
  if (start_conn) {
    s_cl.connecting = true;
    s_cl.attempt = link;
  }
  unlock();

  if (start_conn) {
    struct ble_gap_conn_params params = {
        .scan_itvl = CONN_SCAN_ITVL,
        .scan_window = CONN_SCAN_WINDOW,
        .latency = 0,
        .supervision_timeout = CONN_TIMEOUT_UNITS,
        .min_ce_len = 0,
        .max_ce_len = 0,
    };
    // Beside another link (an app's) the radio may have no room for the shortest interval, and says so at once: the
    // next one it takes. Not a range: of that the controller takes the longest.
    int rc = BLE_HS_HCI_ERR(BLE_ERR_CONN_REJ_RESOURCES);
    for (uint16_t itvl = CONN_ITVL; itvl <= CONN_ITVL_MAX && rc == BLE_HS_HCI_ERR(BLE_ERR_CONN_REJ_RESOURCES); itvl++) {
      params.itvl_min = itvl;
      params.itvl_max = itvl;
      rc = ble_gap_connect(own_addr_type, &target, CENTRAL_CONN_TIMEOUT_MS, &params, central_gap_event,
                           (void*)(uintptr_t)link);
    }
    lock();
    const bool stop = s_cl.link != link || s_cl.scan_ms != 0;  // closed, or a scan asked for, while it was starting
    if (rc != 0) {
      s_cl.connecting = false;
      reconnect_in(CENTRAL_RECONNECT_MS);
    }
    unlock();
    if (rc != 0) {
      ESP_LOGW(TAG, "ble_gap_connect rc=%d", rc);
      err_report(scan_go());
    } else if (stop) {
      (void)ble_gap_conn_cancel();
    }
  }
}
