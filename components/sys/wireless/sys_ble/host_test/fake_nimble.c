/**
 * @file fake_nimble.c
 * @brief The fake NimBLE behind the central link, and its peer board (fake_nimble.h).
 */
#include "fake_nimble.h"

#include <string.h>

#include "host_test.h"

fake_peer_t g_peer;

static const struct ble_gatt_error k_ok = {.status = 0};
static const struct ble_gatt_error k_done = {.status = BLE_HS_EDONE};

/* ---- the peer ---------------------------------------------------------------------------------------------------- */

void fake_peer_reset(uint16_t svc, uint16_t session, uint16_t telem) {
  g_peer = (fake_peer_t){.svc = svc, .session = session, .telem = telem, .mtu = BLE_ATT_MTU_DFLT};
}

/** @brief Gives the link an event; it must have asked for the peer before. */
static void to_link(struct ble_gap_event* e, void* arg) {
  if (g_peer.gap == NULL) {
    host_fail("the central link has not asked for a connection");
  }
  (void)g_peer.gap(e, arg);
}

/** @brief Ends the attempt with `status`. NimBLE's state is free again before the event. */
static void end_attempt(int status, uint16_t conn) {
  if (!g_peer.attempt) {
    host_fail("no connect attempt is on");
  }
  g_peer.attempt = false;
  struct ble_gap_event e = {.type = BLE_GAP_EVENT_CONNECT, .connect = {.status = status, .conn_handle = conn}};
  to_link(&e, g_peer.gap_arg);
}

void fake_peer_connected(uint16_t conn) {
  end_attempt(0, conn);
}

void fake_peer_connect_failed(void) {
  end_attempt(BLE_HS_ETIMEOUT, 0);
}

void fake_peer_cancelled(void) {
  if (g_peer.cancel_calls == 0) {
    host_fail("the attempt was not cancelled");
  }
  end_attempt(BLE_HS_EAPP, 0);
}

void fake_peer_disconnected_of(void* arg) {
  struct ble_gap_event e = {.type = BLE_GAP_EVENT_DISCONNECT, .disconnect = {.reason = 0x208}};
  to_link(&e, arg);
}

void fake_peer_lost_untold(void) {
  g_peer.attempt = false;
  fake_peer_disconnected();
}

void fake_peer_disconnected(void) {
  fake_peer_disconnected_of(g_peer.gap_arg);
}

void fake_scan_complete(void) {
  if (!g_peer.scan) {
    host_fail("no scan is on");
  }
  g_peer.scan = false;
  struct ble_gap_event e = {.type = BLE_GAP_EVENT_DISC_COMPLETE};
  (void)g_peer.scan_gap(&e, NULL);
}

void fake_peer_notifies(uint16_t conn, uint16_t handle, const uint8_t* data, uint16_t len) {
  struct os_mbuf om = {.data = data, .len = len};
  struct ble_gap_event e = {.type = BLE_GAP_EVENT_NOTIFY_RX,
                            .notify_rx = {.om = &om, .attr_handle = handle, .conn_handle = conn}};
  to_link(&e, g_peer.gap_arg);
}

/* ---- GAP --------------------------------------------------------------------------------------------------------- */

int ble_gap_connect(uint8_t own_addr_type, const ble_addr_t* peer_addr, int32_t duration_ms,
                    const struct ble_gap_conn_params* params, ble_gap_event_fn* cb, void* cb_arg) {
  (void)own_addr_type, (void)duration_ms;
  void (*on_connect)(void) = g_peer.on_connect;
  g_peer.on_connect = NULL;
  if (on_connect != NULL) {
    on_connect();
  }
  if (g_peer.attempt) {
    return BLE_HS_EALREADY;
  }
  if (g_peer.scan) {
    return BLE_HS_EBUSY;
  }
  if (params->itvl_max < g_peer.itvl_free) {
    g_peer.no_room_calls++;
    return BLE_HS_HCI_ERR(BLE_ERR_CONN_REJ_RESOURCES);
  }
  g_peer.connect_calls++;
  g_peer.attempt = true;
  g_peer.target = *peer_addr;
  g_peer.params = *params;
  g_peer.gap = cb;
  g_peer.gap_arg = cb_arg;
  return 0;
}

int ble_gap_conn_cancel(void) {
  if (!g_peer.attempt) {
    return BLE_HS_EALREADY;
  }
  g_peer.cancel_calls++;
  return 0;
}

int ble_gap_terminate(uint16_t conn_handle, uint8_t hci_reason) {
  (void)conn_handle, (void)hci_reason;
  g_peer.terminate_calls++;
  return 0;
}

int ble_gap_disc(uint8_t own_addr_type, int32_t duration_ms, const struct ble_gap_disc_params* params,
                 ble_gap_event_fn* cb, void* cb_arg) {
  (void)own_addr_type, (void)params, (void)cb_arg;
  if (g_peer.attempt) {
    return BLE_HS_EBUSY;
  }
  if (g_peer.scan) {
    return BLE_HS_EALREADY;
  }
  if (g_peer.scan_rc != 0) {
    return g_peer.scan_rc;
  }
  g_peer.scan_calls++;
  g_peer.scan_ms = duration_ms;
  g_peer.scan = true;
  g_peer.scan_gap = cb;
  return 0;
}

int ble_gap_disc_active(void) {
  return g_peer.scan;
}

int ble_gap_disc_cancel(void) {
  g_peer.scan = false;
  return 0;
}

int ble_hs_adv_parse_fields(struct ble_hs_adv_fields* fields, const uint8_t* src, uint8_t src_len) {
  (void)src, (void)src_len;
  memset(fields, 0, sizeof *fields);
  return 0;
}

/* ---- GATT client: the peer's table ------------------------------------------------------------------------------- */

uint16_t ble_uuid_u16(const ble_uuid_t* uuid) {
  return ((const ble_uuid16_t*)(const void*)uuid)->value;
}

uint16_t ble_att_mtu(uint16_t conn_handle) {
  (void)conn_handle;
  return BLE_ATT_MTU_DFLT;
}

int ble_gattc_exchange_mtu(uint16_t conn_handle, ble_gatt_mtu_fn* cb, void* cb_arg) {
  return cb(conn_handle, &k_ok, g_peer.mtu, cb_arg);
}

int ble_gattc_disc_svc_by_uuid(uint16_t conn_handle, const ble_uuid_t* uuid, ble_gatt_disc_svc_fn* cb, void* cb_arg) {
  if (ble_uuid_u16(uuid) == g_peer.svc) {
    const struct ble_gatt_svc svc = {.start_handle = 1, .end_handle = PEER_OTHER_CCCD};
    (void)cb(conn_handle, &k_ok, &svc, cb_arg);
  }
  return cb(conn_handle, &k_done, NULL, cb_arg);
}

int ble_gattc_disc_all_chrs(uint16_t conn_handle, uint16_t start_handle, uint16_t end_handle, ble_gatt_chr_fn* cb,
                            void* cb_arg) {
  (void)start_handle, (void)end_handle;
  const struct ble_gatt_chr session = {.def_handle = PEER_SESSION_VAL - 1u, .val_handle = PEER_SESSION_VAL,
                                       .uuid.u16 = BLE_UUID16_INIT(g_peer.session)};
  const struct ble_gatt_chr telem = {.def_handle = PEER_TELEM_VAL - 1u, .val_handle = PEER_TELEM_VAL,
                                     .uuid.u16 = BLE_UUID16_INIT(g_peer.telem)};
  const struct ble_gatt_chr other = {.def_handle = PEER_OTHER_VAL - 1u, .val_handle = PEER_OTHER_VAL,
                                     .uuid.u16 = BLE_UUID16_INIT(0x7777)};
  (void)cb(conn_handle, &k_ok, &session, cb_arg);
  (void)cb(conn_handle, &k_ok, &telem, cb_arg);
  (void)cb(conn_handle, &k_ok, &other, cb_arg);
  return cb(conn_handle, &k_done, NULL, cb_arg);
}

int ble_gattc_disc_all_dscs(uint16_t conn_handle, uint16_t start_handle, uint16_t end_handle, ble_gatt_dsc_fn* cb,
                            void* cb_arg) {
  static const uint16_t k_cccds[] = {PEER_SESSION_CCCD, PEER_TELEM_CCCD, PEER_OTHER_CCCD};
  for (size_t i = 0; i < sizeof k_cccds / sizeof k_cccds[0]; i++) {  // every one in the range, whosever it is
    if (k_cccds[i] > start_handle && k_cccds[i] <= end_handle) {
      const struct ble_gatt_dsc cccd = {.handle = k_cccds[i], .uuid.u16 = BLE_UUID16_INIT(0x2902)};
      (void)cb(conn_handle, &k_ok, start_handle, &cccd, cb_arg);
    }
  }
  return cb(conn_handle, &k_done, start_handle, NULL, cb_arg);
}

int ble_gattc_write_flat(uint16_t conn_handle, uint16_t attr_handle, const void* data, uint16_t data_len,
                         ble_gatt_attr_fn* cb, void* cb_arg) {
  (void)data, (void)data_len;
  if (g_peer.subscribe_calls < 4) {
    g_peer.subscribed[g_peer.subscribe_calls] = attr_handle;
  }
  g_peer.subscribe_calls++;
  return cb(conn_handle, &k_ok, NULL, cb_arg);
}

int ble_gattc_write_no_rsp_flat(uint16_t conn_handle, uint16_t attr_handle, const void* data, uint16_t data_len) {
  (void)conn_handle;
  if (g_peer.write_nomem > 0) {
    g_peer.write_nomem--;
    return BLE_HS_ENOMEM;
  }
  if (g_peer.write_rc != 0) {
    return g_peer.write_rc;
  }
  if (g_peer.write_calls < 16) {
    memcpy(g_peer.pkts[g_peer.write_calls], data, data_len < 64u ? data_len : 64u);
    g_peer.lens[g_peer.write_calls] = data_len;
  }
  g_peer.write_calls++;
  g_peer.write_handle = attr_handle;
  return 0;
}

int os_mbuf_copydata(const struct os_mbuf* om, int off, int len, void* dst) {
  memcpy(dst, om->data + off, (size_t)len);
  return 0;
}
