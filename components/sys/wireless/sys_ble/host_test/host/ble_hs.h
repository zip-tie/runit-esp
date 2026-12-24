/**
 * @file ble_hs.h
 * @brief The part of NimBLE's host API that sys_ble.c and sys_ble_central.c use, for host tests: the names, types and
 *        values of ESP-IDF v6.1's NimBLE. The calls are fake_nimble.c's.
 */
#pragma once

#include <stdint.h>

#include "host/ble_gatt.h"
#include "host/ble_uuid.h"

#define BLE_ATT_MTU_DFLT                23u
#define BLE_ATT_ATTR_MAX_LEN            512
#define BLE_ATT_ERR_WRITE_NOT_PERMITTED 3
#define BLE_ERR_REM_USER_CONN_TERM      0x13
#define BLE_ERR_CONN_REJ_RESOURCES      0x0D
#define BLE_ERR_CONN_PARMS              0x3B
#define BLE_HS_HCI_ERR(x)               ((x) ? 0x200 + (x) : 0)
#define BLE_HS_EALREADY                 2
#define BLE_HS_ENOMEM                   6
#define BLE_HS_ENOTCONN                 7
#define BLE_HS_EAPP                     9
#define BLE_HS_ETIMEOUT                 13
#define BLE_HS_EDONE                    14
#define BLE_HS_EBUSY                    15
#define BLE_HS_ENOTSYNCED               22

/* ---- mbufs: one flat block is enough here ------------------------------------------------------------------------ */

struct os_mbuf {
  const uint8_t* data;
  uint16_t len;
};

#define OS_MBUF_PKTLEN(om) ((om)->len)
int os_mbuf_copydata(const struct os_mbuf* om, int off, int len, void* dst);

/* ---- GAP --------------------------------------------------------------------------------------------------------- */

#define BLE_GAP_EVENT_CONNECT          0
#define BLE_GAP_EVENT_DISCONNECT       1
#define BLE_GAP_EVENT_CONN_UPDATE_REQ  4
#define BLE_GAP_EVENT_L2CAP_UPDATE_REQ 5
#define BLE_GAP_EVENT_DISC             7
#define BLE_GAP_EVENT_DISC_COMPLETE    8
#define BLE_GAP_EVENT_NOTIFY_RX        12
#define BLE_GAP_EVENT_MTU              15
#define BLE_GAP_SCAN_FAST_INTERVAL_MIN 48
#define BLE_GAP_SCAN_FAST_WINDOW       48
#define BLE_HCI_SCAN_FILT_NO_WL        0

typedef struct {
  uint8_t type;
  uint8_t val[6];
} ble_addr_t;

struct ble_gap_upd_params {
  uint16_t itvl_min;
  uint16_t itvl_max;
  uint16_t latency;
  uint16_t supervision_timeout;
};

struct ble_gap_conn_params {
  uint16_t scan_itvl;
  uint16_t scan_window;
  uint16_t itvl_min;
  uint16_t itvl_max;
  uint16_t latency;
  uint16_t supervision_timeout;
  uint16_t min_ce_len;
  uint16_t max_ce_len;
};

struct ble_gap_disc_params {
  uint16_t itvl;
  uint16_t window;
  uint8_t filter_policy;
  uint8_t passive : 1;
  uint8_t filter_duplicates : 1;
};

struct ble_gap_event {
  uint8_t type;
  union {
    struct {
      int status;
      uint16_t conn_handle;
    } connect;
    struct {
      int reason;
    } disconnect;
    struct {
      ble_addr_t addr;
      int8_t rssi;
      const uint8_t* data;
      uint8_t length_data;
    } disc;
    struct {
      struct os_mbuf* om;
      uint16_t attr_handle;
      uint16_t conn_handle;
    } notify_rx;
    struct {
      uint16_t conn_handle;
      uint16_t value;
    } mtu;
    struct {
      const struct ble_gap_upd_params* peer_params;
      struct ble_gap_upd_params* self_params;
    } conn_update_req;
  };
};

typedef int ble_gap_event_fn(struct ble_gap_event* event, void* arg);

int ble_gap_connect(uint8_t own_addr_type, const ble_addr_t* peer_addr, int32_t duration_ms,
                    const struct ble_gap_conn_params* params, ble_gap_event_fn* cb, void* cb_arg);
int ble_gap_conn_cancel(void);
int ble_gap_terminate(uint16_t conn_handle, uint8_t hci_reason);
int ble_gap_disc(uint8_t own_addr_type, int32_t duration_ms, const struct ble_gap_disc_params* params,
                 ble_gap_event_fn* cb, void* cb_arg);
int ble_gap_disc_active(void);
int ble_gap_disc_cancel(void);

struct ble_hs_adv_fields {
  const ble_uuid16_t* uuids16;
  uint8_t num_uuids16;
  const uint8_t* name;
  uint8_t name_len;
};

int ble_hs_adv_parse_fields(struct ble_hs_adv_fields* fields, const uint8_t* src, uint8_t src_len);

/* ---- GATT client ------------------------------------------------------------------------------------------------- */

struct ble_gatt_error {
  uint16_t status;
  uint16_t att_handle;
};

struct ble_gatt_svc {
  uint16_t start_handle;
  uint16_t end_handle;
  ble_uuid_any_t uuid;
};

struct ble_gatt_chr {
  uint16_t def_handle;
  uint16_t val_handle;
  uint8_t properties;
  ble_uuid_any_t uuid;
};

struct ble_gatt_dsc {
  uint16_t handle;
  ble_uuid_any_t uuid;
};

struct ble_gatt_attr {
  uint16_t handle;
};

typedef int ble_gatt_mtu_fn(uint16_t conn, const struct ble_gatt_error* error, uint16_t mtu, void* arg);
typedef int ble_gatt_disc_svc_fn(uint16_t conn, const struct ble_gatt_error* error, const struct ble_gatt_svc* svc,
                                 void* arg);
typedef int ble_gatt_chr_fn(uint16_t conn, const struct ble_gatt_error* error, const struct ble_gatt_chr* chr,
                            void* arg);
typedef int ble_gatt_dsc_fn(uint16_t conn, const struct ble_gatt_error* error, uint16_t chr_val_handle,
                            const struct ble_gatt_dsc* dsc, void* arg);
typedef int ble_gatt_attr_fn(uint16_t conn, const struct ble_gatt_error* error, struct ble_gatt_attr* attr, void* arg);

uint16_t ble_att_mtu(uint16_t conn_handle);
int ble_gattc_exchange_mtu(uint16_t conn_handle, ble_gatt_mtu_fn* cb, void* cb_arg);
int ble_gattc_disc_svc_by_uuid(uint16_t conn_handle, const ble_uuid_t* uuid, ble_gatt_disc_svc_fn* cb, void* cb_arg);
int ble_gattc_disc_all_chrs(uint16_t conn_handle, uint16_t start_handle, uint16_t end_handle, ble_gatt_chr_fn* cb,
                            void* cb_arg);
int ble_gattc_disc_all_dscs(uint16_t conn_handle, uint16_t start_handle, uint16_t end_handle, ble_gatt_dsc_fn* cb,
                            void* cb_arg);
int ble_gattc_write_flat(uint16_t conn_handle, uint16_t attr_handle, const void* data, uint16_t data_len,
                         ble_gatt_attr_fn* cb, void* cb_arg);
int ble_gattc_write_no_rsp_flat(uint16_t conn_handle, uint16_t attr_handle, const void* data, uint16_t data_len);
