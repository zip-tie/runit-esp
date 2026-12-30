/**
 * @file sys_ble_internal.h
 * @brief The state and the calls shared by the sources of sys_ble (not for the other modules): the registry (sys_ble.c),
 *        NimBLE (sys_ble_stack.c), the central link (sys_ble_central.c), the way out of both links (sys_ble_tx.c) and
 *        the router.
 */
#pragma once

#include "board_deadline.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "host/ble_hs.h"
#include "link_frame.h"
#include "link_txq.h"
#include "sys_ble.h"
#include "sys_ble_router.h"

/** @brief The way in of a framed characteristic or of the central link: a frame being joined from the peer's packets. */
typedef struct {
  link_frame_rx_t frame;
  uint8_t buf[CMD_FRAME_MAX];
} ble_rx_t;

/** @brief A characteristic of the table: its UUID, flags, TX buffer, hook and state. */
typedef struct ble_char {
  uint16_t uuid;
  sys_ble_chr_flag_e flags;
  uint16_t tx_size;       // the bytes of its TX queue's normal lane
  char* name;             // NULL = none
  uint16_t val_handle;    // set by NimBLE when its service is registered
  bool subscribed;        // the client takes its notifications
  link_txq_h tx;          // NULL = no TX
  ble_rx_t* rx;           // framed and written by the peer
  sys_ble_rx_f cb;        // the hook, NULL = none
  void* ctx;
  bool up;                // the state the hook was last told
  bool adding;            // until its service is next (re)compiled
  bool removing;          // gone for lookups; taken out at the next sync (NimBLE still writes its val_handle)
  struct ble_char* next;
} ble_char_t;

/** @brief A service of the table: its UUID, its characteristics and its state. */
typedef struct ble_svc {
  uint16_t uuid;
  bool primary;
  bool locked;     // the board's own: no change, no removal
  bool registered; // live in NimBLE
  bool removing;   // deleted at the next sync, invisible to lookups
  bool dirty;      // characteristics changed while live: rebuilt at the next sync
  ble_char_t* chars;
  struct ble_gatt_svc_def* def;  // owned after a run-time (re)add
  struct ble_svc* next;
} ble_svc_t;

/** @brief The registry's state: the services, the client connection and the pending apply. */
typedef struct {
  ble_svc_t* services;
  bool connected;
  uint16_t conn;
  uint16_t mtu;
  board_deadline_t apply;  // armed: an apply is pending
  bool apply_retry;        // the pending apply tries again what failed: its errors are reported already
  bool client;             // the connected central wrote or subscribed: until then another one may take its place
} ble_t;

/** @brief The registry's state (sys_ble.c). Guarded by g_ble_lock. */
extern ble_t g_ble;
/** @brief Guards g_ble and the registry; released around NimBLE calls that wait on the host (sys_ble.c). */
extern SemaphoreHandle_t g_ble_lock;
/** @brief Held while a hook is called; taken before g_ble_lock (sys_ble.c). */
extern SemaphoreHandle_t g_ble_calls;
/** @brief Wakes the BLE task (sys_ble.c). */
extern SemaphoreHandle_t g_ble_wake;
/** @brief A packet of NimBLE's host task (that task only; too large for its stack): one a peer sent, or a name read. */
extern uint8_t g_ble_host_pkt[BLE_ATT_ATTR_MAX_LEN];

/** @brief Takes g_ble_lock. */
static inline void lock(void) {
  xSemaphoreTake(g_ble_lock, portMAX_DELAY);
}

/** @brief Gives g_ble_lock back. */
static inline void unlock(void) {
  xSemaphoreGive(g_ble_lock);
}

/* sys_ble.c: the router's reads and shared helpers */

/**
 * @brief The link's state for the STATUS answer: whether a client is connected, and the MTU.
 * @param[out] out The state
 * @return NULL.
 */
MUST_USE err_h sys_ble_status(sys_ble_status_t* out);

/**
 * @brief The LIST answer: the services and their characteristics in the staged table (sys_ble_router.h).
 * @param[in,out] out The answer; the rows are appended to it
 * @return NULL, or the error of the append.
 */
MUST_USE err_h sys_ble_list(cmd_out_t* out);

/**
 * @brief Starts a way in, or starts it over: a half-joined frame is dropped.
 * @param[out] rx The way in
 */
void sys_ble_rx_init(ble_rx_t* rx);

/**
 * @brief One packet of the peer: joined to its frame. A frame that is dropped is reported.
 * @param[in,out] rx   The way in
 * @param[in]     uuid The characteristic UUID, for a report
 * @param[in]     data The packet
 * @param[in]     len  The packet's length in bytes
 * @return The length of the frame at `rx->buf` on its last packet, else 0.
 */
uint32_t sys_ble_rx_packet(ble_rx_t* rx, uint16_t uuid, const uint8_t* data, uint32_t len);

/** @brief Wakes the BLE task. */
void sys_ble_wake(void);

/** @brief Returns when the hook call in flight is over: what it uses may go then. Not from a hook or with the lock. */
void sys_ble_hooks_done(void);

/**
 * @brief The bytes one notification of a characteristic may have now: the MTU agreed with the client less
 * SYS_BLE_ATT_HDR, at most the longest value of an attribute.
 * @param[in] uuid The characteristic
 * @return The bytes; 0 while no client takes what it sends.
 */
uint32_t sys_ble_value_max(uint16_t uuid);

/* sys_ble_tx.c: the way out of both links */

/** @brief The bytes in front of a notification's or a write's value in a packet: its opcode and handle. */
#define SYS_BLE_ATT_HDR 3u

/** @brief Where the BLE task sends an item: the connection, the value handle and how to send it. */
typedef struct {
  uint16_t conn;
  uint16_t val_handle;
  uint16_t room;  // a packet's bytes: the MTU less SYS_BLE_ATT_HDR
  bool indicate;
  bool framed;
} ble_out_t;

/** @brief A link of the BLE task: how its items go to NimBLE, and the one on its way (BLE task only). */
typedef struct ble_link {
  uint32_t (*take)(struct ble_link* link);  // its next item, by sys_ble_tx_take; 0: none. Under g_ble_lock
  int (*write)(const ble_out_t* o, const uint8_t* pkt, uint32_t len);  // NimBLE's code; BLE_HS_ENOMEM: try again
  bool (*alive)(const ble_out_t* o);  // whether the rest of an item can still go there. Under g_ble_lock
  uint8_t* item;                      // the item on its way: CMD_FRAME_MAX bytes
  ble_out_t out;                      // where it goes
  link_frame_tx_t left;               // what is left of it; a frame of 0 bytes: no item
  bool err_reported;                  // the current failure streak is reported already
} ble_link_t;

/** @brief What sys_ble_tx_next came to. */
typedef enum {
  BLE_TX_NONE = 0,  // nothing to send
  BLE_TX_SENT,      // an item is done
  BLE_TX_HELD,      // NimBLE has no buffer for the next packet: to be tried again
} sys_ble_tx_e;

/**
 * @brief Finds the queue an item goes to; called under g_ble_lock.
 * @param[in,out] uuid The characteristic the sender names; the link's own when it has only one. For the errors
 * @param[out]    tx   Its queue; left NULL when nobody is there to send to: the item is dropped
 * @return NULL, or why it cannot be sent at all.
 */
typedef err_h (*ble_find_f)(uint16_t* uuid, link_txq_h* tx);

/**
 * @brief Makes the TX queue of a characteristic or of the central link.
 * @param[in] bytes  Size of its normal lane (SYS_BLE_TX_BYTES)
 * @param[in] framed It carries frames: an urgent lane is made too, for two of the longest
 * @return The queue, NULL when out of memory.
 */
link_txq_h sys_ble_tx_create(uint32_t bytes, bool framed);

/**
 * @brief Queues one item on a link and wakes the BLE task: sys_ble_send and sys_ble_central_send.
 * @param[in] find    Finds the queue, again each time a sender that waits looks for room
 * @param[in] uuid    The characteristic, for `find` and the errors
 * @param[in] head    The item, or its first part; an empty item is dropped
 * @param[in] body    The rest of an item in two parts, else empty
 * @param[in] flags   CMD_SEND_*
 * @param[in] wait_ms How long to wait for room; not with CMD_SEND_NOWAIT or CMD_SEND_SPARE
 * @return NULL, `find`'s error, ERR_BLE_TOO_LONG or ERR_BLE_TX_FULL.
 */
MUST_USE err_h sys_ble_tx_send(ble_find_f find, uint16_t uuid, cmd_in_t head, cmd_in_t body, cmd_send_flag_e flags,
                              uint32_t wait_ms);

/**
 * @brief Takes the next item of a queue as the link's (its `take`, under g_ble_lock). Its bytes are copied, so the
 * queue may go while they are sent.
 * @param[in,out] link The link; it has no item
 * @param[in]     tx   The queue
 * @param[in]     o    Where its items go
 * @return The item's length, 0 when nothing is queued.
 */
uint32_t sys_ble_tx_take(ble_link_t* link, link_txq_h tx, const ble_out_t* o);

/**
 * @brief Sends a link's item as packets, each with its header when the way is framed (BLE task). It never waits: an
 * item NimBLE has no buffers for stays the link's and goes on at the next call. The rest of an item is dropped when
 * NimBLE refuses a packet or the item has nowhere to go any more.
 * @param[in,out] link The link
 * @return What it came to.
 */
sys_ble_tx_e sys_ble_tx_next(ble_link_t* link);

/* sys_ble_central.c: central link and scan */

/**
 * @brief NimBLE is ready: records the own address type and the advertised service, and arms the central link's
 * reconnect when a link is wanted.
 * @param[in] own_addr_type The own address type (BLE_OWN_ADDR_*)
 * @param[in] adv_service   The service UUID the board advertises
 */
void sys_ble_central_on_sync(uint8_t own_addr_type, uint16_t adv_service);

/**
 * @brief The ticks until the central link's next step is due, for the BLE task's wait.
 * @return portMAX_DELAY when nothing is due, 0 when it is due now, else the ticks left.
 */
TickType_t sys_ble_central_wait(void);

/** @brief Runs the central link's step on the BLE task: starts a due (re)connect. */
void sys_ble_central_step(void);

/** @brief Sends the central link's next queued frame (BLE task, sys_ble_tx_next). */
sys_ble_tx_e sys_ble_central_send_next(void);

/**
 * @brief Starts a scan for boards with the service (sys_ble_scan_read gives the result). A connect attempt in progress
 * is cancelled first, and the scan starts when it has ended; the link is wanted again when the scan ends.
 * @param[in] duration_ms The scan's length; 0 = the default, above the maximum = the maximum
 * @return ERR_BLE_STACK when the board is not synced or NimBLE refuses the scan. A refusal of a scan that had to wait
 *         is reported.
 */
MUST_USE err_h sys_ble_scan_start(uint16_t duration_ms);

/**
 * @brief The scan's answer: whether it runs, and the boards it found (one row each: address type, address, signal,
 * name).
 * @param[out] out The answer, appended to
 * @return NULL, or the error of the append.
 */
MUST_USE err_h sys_ble_scan_read(cmd_out_t* out);

/* sys_ble.c: NimBLE's events (host task) */

/**
 * @brief A central connected: records the connection and its MTU, and tells the hooks it is up. One that was connected
 * and never wrote or subscribed is dropped for it.
 * @param[in] conn The connection handle
 * @param[in] mtu  The MTU of the link
 * @return false when the board has a client: the new connection is to be ended.
 */
bool sys_ble_on_connect(uint16_t conn, uint16_t mtu);

/**
 * @brief A central left: drops its subscriptions, buffers and half-joined frames, tells the hooks it is down, and lets
 * a pending table change go at once. Nothing when it is not the one recorded.
 * @param[in] conn The connection handle
 */
void sys_ble_on_disconnect(uint16_t conn);

/**
 * @brief Whether a connection is the recorded one: what another one does (it is being ended) does not count.
 * @param[in] conn The connection handle
 * @return true when it is.
 */
bool sys_ble_is_conn(uint16_t conn);

/**
 * @brief The MTU of the link changed.
 * @param[in] mtu The new MTU
 */
void sys_ble_on_mtu(uint16_t mtu);

/**
 * @brief The central subscribed to, or unsubscribed from, a characteristic's notifications or indications. A
 * subscription makes it the client.
 * @param[in] val_handle  The characteristic's value handle
 * @param[in] subscribed  true when the client takes its notifications or indications now
 */
void sys_ble_on_subscribe(uint16_t val_handle, bool subscribed);

/**
 * @brief The central's write: it is the client from here, and its bytes go to the characteristic's hook (a framed one is
 * joined first). Runs on the host task.
 * @param[in] uuid The characteristic; it may be gone
 * @param[in] data The written bytes
 * @param[in] len  Their length
 * @return 0 when the write was taken, else an ATT error code.
 */
int sys_ble_on_write(uint16_t uuid, const uint8_t* data, uint32_t len);

/**
 * @brief A characteristic's name, for a peer that reads its user description.
 * @param[in]  uuid The characteristic; it may be gone
 * @param[out] out  The name, without an end
 * @param[in]  cap  The bytes of `out`; a longer name is cut
 * @return The name's length, 0 when there is none.
 */
uint32_t sys_ble_char_name(uint16_t uuid, char* out, uint32_t cap);

/**
 * @brief The BLE task's loop: applies the staged table, sends the queued items and steps the central link. Never returns.
 * @param[in] arg Unused
 */
void sys_ble_task(void* arg);

/* sys_ble_stack.c: the start in three steps (the host does not run until the third: no lock order to keep) */

/**
 * @brief Starts NimBLE's controller and host init, with the GAP and GATT services and the name of the board.
 * @param[in] adv_service The service UUID the advertisement carries
 * @return ERR_BLE_STACK when NimBLE refuses the init or the name, or the event subscription's error.
 */
MUST_USE err_h sys_ble_stack_init(uint16_t adv_service);

/**
 * @brief Adds the staged services to NimBLE before the host runs (boot only).
 * @param[in] svcs The zero-terminated definitions of one service
 * @return ERR_BLE_STACK when NimBLE refuses them.
 */
MUST_USE err_h sys_ble_stack_add_boot(struct ble_gatt_svc_def* svcs);

/** @brief Starts the NimBLE host task. */
MUST_USE err_h sys_ble_stack_run(void);

/**
 * @brief Fills a NimBLE service definition from a staged service: its UUID, its characteristics and, for a named one, its
 * user description. On failure the partial definition stays in `def`: sys_ble_free_defs frees it.
 * @param[out] def The service definition: the first entry of a zeroed 2-entry array (the second ends it)
 * @param[in]  s   The staged service
 * @return NULL, or ERR_NO_MEM (wrapped by ERR_BLE_UUID) when out of memory.
 */
MUST_USE err_h sys_ble_compile(struct ble_gatt_svc_def* def, ble_svc_t* s);

/**
 * @brief Frees a NimBLE definition made by sys_ble_compile.
 * @param[in] svcs The zero-terminated definitions; NULL is accepted
 */
void sys_ble_free_defs(struct ble_gatt_svc_def* svcs);

/**
 * @brief Adds a service to NimBLE at run time.
 * @param[in] uuid The service UUID
 * @param[in] svcs The definitions (sys_ble_compile)
 * @return ERR_BLE_GATT when NimBLE refuses it.
 */
MUST_USE err_h sys_ble_stack_add(uint16_t uuid, struct ble_gatt_svc_def* svcs);

/**
 * @brief Deletes a service from NimBLE. One it does not have counts as deleted.
 * @param[in] uuid The service UUID
 * @return ERR_BLE_GATT when NimBLE refuses it.
 */
MUST_USE err_h sys_ble_stack_delete(uint16_t uuid);

/**
 * @brief One notification / indication: NimBLE's code (BLE_HS_ENOMEM: try again).
 * @param[in] conn       The connection handle
 * @param[in] val_handle The characteristic's value handle
 * @param[in] data       The packet
 * @param[in] len        Its length in bytes
 * @param[in] indicate   true for an indication, false for a notification
 * @return NimBLE's return code; 0 on success.
 */
int sys_ble_stack_notify(uint16_t conn, uint16_t val_handle, const uint8_t* data, uint32_t len, bool indicate);

/**
 * @brief Ends the connection from this side (the remote user ended it).
 * @param[in] conn The connection handle
 * @return NimBLE's return code.
 */
int sys_ble_stack_terminate(uint16_t conn);

/** @brief Stops the advertising, when it runs: the board has its client. A disconnect starts it again. */
void sys_ble_stack_hide(void);

/**
 * @brief Returns ERR_NO_MEM from the calling function (wrapped by ERR_BLE_UUID) when `cond` is false.
 * @param cond  The condition that must hold
 * @param uuid_ The UUID for the error context
 * @param size_ The size that was asked for, in bytes
 */
#define SYS_BLE_CHECK_MEM(cond, uuid_, size_)                                                           \
  do {                                                                                                  \
    if (!(cond)) {                                                                                      \
      return ERR_WRAP(ERR_NEW(ERR_NO_MEM, .size = (uint32_t)(size_)), ERR_BLE_UUID, .uuid = (uuid_));   \
    }                                                                                                   \
  } while (0)
