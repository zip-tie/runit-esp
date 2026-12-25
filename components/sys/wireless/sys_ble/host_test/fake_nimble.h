/**
 * @file fake_nimble.h
 * @brief A peer board behind a fake NimBLE, for the central link's host tests: what the link asked NimBLE for, and
 *        the events the peer makes. Its service has a session characteristic (value 3, CCCD 4), a telemetry one
 *        (value 6, CCCD 7) and one more (value 9, CCCD 10). A GATT procedure is answered at once.
 *
 *        As in NimBLE there is one attempt or scan at a time, and a cancelled attempt is over only with its event
 *        (fake_peer_cancelled): until then a scan is refused.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "host/ble_hs.h"

#define PEER_SESSION_VAL  3u
#define PEER_SESSION_CCCD 4u
#define PEER_TELEM_VAL    6u
#define PEER_TELEM_CCCD   7u
#define PEER_OTHER_VAL    9u
#define PEER_OTHER_CCCD   10u

typedef struct {
  uint16_t svc;            /**< The peer's service and characteristics; set by the test */
  uint16_t session;
  uint16_t telem;
  uint16_t mtu;            /**< What the MTU exchange gives */
  int connect_calls;
  bool attempt;            /**< A connect attempt is on */
  void (*on_connect)(void); /**< Called once, before a connect is taken; NULL: nothing */
  ble_addr_t target;       /**< Of the last connect */
  struct ble_gap_conn_params params; /**< Of the last connect */
  uint16_t itvl_free;      /**< Connects with a shorter interval are refused: no room beside another link */
  int no_room_calls;       /**< Those refused */
  int cancel_calls;
  int terminate_calls;
  int scan_calls;
  int32_t scan_ms;         /**< Of the last scan */
  bool scan;               /**< A scan is on */
  int scan_rc;             /**< What a scan gives; 0: taken */
  uint16_t subscribed[4];  /**< The CCCDs written, in order */
  int subscribe_calls;
  int write_calls;         /**< Packets the link wrote; those refused are not counted */
  int write_nomem;         /**< The next packets are refused with BLE_HS_ENOMEM */
  int write_rc;            /**< Then what a write gives; 0: taken */
  uint16_t write_handle;   /**< Of the last packet */
  uint8_t pkts[16][64];
  uint32_t lens[16];
  ble_gap_event_fn* gap;   /**< The link's callback and its argument, of the last connect */
  void* gap_arg;
  ble_gap_event_fn* scan_gap; /**< The scan's callback */
} fake_peer_t;

extern fake_peer_t g_peer;

/** @brief A peer with service `svc`, nothing asked for yet. */
void fake_peer_reset(uint16_t svc, uint16_t session, uint16_t telem);
/** @brief The connect succeeds: MTU, discovery and subscription follow at once. */
void fake_peer_connected(uint16_t conn);
/** @brief The connect fails. */
void fake_peer_connect_failed(void);
/** @brief The peer took the connection and went before NimBLE told of it: a DISCONNECT with no CONNECT before it. */
void fake_peer_lost_untold(void);
/** @brief The cancel of the attempt is done. */
void fake_peer_cancelled(void);
/** @brief The link is gone. */
void fake_peer_disconnected(void);
/** @brief The link with callback argument `arg` (g_peer.gap_arg at its connect) is gone: an earlier one than the last. */
void fake_peer_disconnected_of(void* arg);
/** @brief The scan is over. */
void fake_scan_complete(void);
/** @brief The peer notifies `len` bytes on a value handle. */
void fake_peer_notifies(uint16_t conn, uint16_t handle, const uint8_t* data, uint16_t len);
