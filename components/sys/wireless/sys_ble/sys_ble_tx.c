/**
 * @file sys_ble_tx.c
 * @brief The way out of both links (sys_ble.md): a sender's item into a link's queue, and on the BLE task an item out
 *        of it as packets. What differs between the client's link (sys_ble.c) and the central one (sys_ble_central.c)
 *        is the queue it finds and NimBLE's call (ble_link_t).
 */
#include <string.h>

#include "host/ble_hs.h"
#include "sys_ble_internal.h"
#include "utils.h"

#define SEND_POLL_MS 2u  // sys_ble_tx_send: how often a sender that waits looks for room

/** @brief The packet given to NimBLE, which copies it (BLE task only). */
static U_PSRAM_BSS uint8_t s_pkt[BLE_ATT_ATTR_MAX_LEN];

link_txq_h sys_ble_tx_create(uint32_t bytes, bool framed) {
  return link_txq_create(bytes, framed ? LINK_TXQ_BYTES(2, CMD_FRAME_MAX) : 0);
}

// The queue goes with its characteristic or its link, so it is used under the lock alone: a sender that waits for room
// does so here, not in the queue.
err_h sys_ble_tx_send(ble_find_f find, uint16_t uuid, cmd_in_t head, cmd_in_t body, cmd_send_flag_e flags,
                      uint32_t wait_ms) {
  const uint32_t len = head.len + body.len;
  board_deadline_t limit;
  board_deadline_arm(&limit, wait_ms);
  const bool may_wait = (flags & (CMD_SEND_NOWAIT | CMD_SEND_SPARE)) == 0;
  while (len > 0) {
    link_txq_h tx = NULL;
    uint32_t max = 0;
    bool queued = false;
    lock();
    err_h err = find(&uuid, &tx);
    if (tx != NULL) {
      max = link_txq_max_len(tx, flags);
      max = max < CMD_FRAME_MAX ? max : CMD_FRAME_MAX;
      queued = len <= max && link_txq_push(tx, (const cmd_in_t[]){head, body}, 2, flags, 0);
    }
    unlock();
    ERR_TRY(err);
    if (tx == NULL) {
      return NULL;  // nobody to send to: dropped
    }
    if (queued) {
      sys_ble_wake();
      return NULL;
    }
    ERR_CHECK(len <= max, ERR_BLE_TOO_LONG, .uuid = uuid, .len = (uint16_t)len, .max = (uint16_t)max);
    ERR_CHECK(may_wait && !board_deadline_due(&limit), ERR_BLE_TX_FULL, .uuid = uuid, .len = (uint16_t)len);
    vTaskDelay(MSEC(SEND_POLL_MS));
  }
  return NULL;
}

uint32_t sys_ble_tx_take(ble_link_t* link, link_txq_h tx, const ble_out_t* o) {
  link_txq_item_t item;
  if (!link_txq_take(tx, &item, 0)) {
    return 0;
  }
  memcpy(link->item, item.data, item.len);  // at most CMD_FRAME_MAX: sys_ble_tx_send
  link->out = *o;
  link->left = (link_frame_tx_t){.frame = {.data = link->item, .len = item.len},
                                 .kind = o->framed ? LINK_FRAME_PACKET : LINK_FRAME_NONE};
  link_txq_done(tx, &item);
  return item.len;
}

/**
 * @brief Finds what a link sends next: the item it has started, when that can still go, else its next one.
 * @param[in,out] link The link
 * @return true when there is one in link->left.
 */
static bool has_item(ble_link_t* link) {
  U_MUTEX_GUARD(g_ble_lock);
  if (link->left.frame.len > 0 && !link->alive(&link->out)) {
    link->left.frame.len = 0;
    link->err_reported = false;
  }
  return link->left.frame.len > 0 || link->take(link) > 0;
}

sys_ble_tx_e sys_ble_tx_next(ble_link_t* link) {
  if (!has_item(link)) {
    return BLE_TX_NONE;
  }
  // The largest MTU has room for more than a value may have; the peer refuses such a packet.
  const uint32_t room = link->out.room < BLE_ATT_ATTR_MAX_LEN ? link->out.room : BLE_ATT_ATTR_MAX_LEN;
  link_frame_tx_t next = link->left;
  uint32_t n;
  int rc = 0;
  while (rc == 0 && (n = link_frame_next(&next, s_pkt, room)) > 0) {
    rc = link->write(&link->out, s_pkt, n);
    if (rc == BLE_HS_ENOMEM) {
      return BLE_TX_HELD;  // link->left still has this packet
    }
    link->left = next;
  }
  link->left.frame.len = 0;
  if (rc == 0 || rc == BLE_HS_ENOTCONN) {
    link->err_reported = false;
  } else if (!link->err_reported) {
    // Report once per failure streak: err_report pushes back onto BLE TX and must not self-amplify into a tight loop.
    link->err_reported = true;
    err_report(ERR_NEW(ERR_BLE_STACK, .rc = rc));
  }
  return BLE_TX_SENT;
}
