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

#define SEND_POLL_MS   2u   // sys_ble_tx_send: how often a sender that waits looks for room
#define NOMEM_RETRY_MS 10u  // NimBLE out of buffers: the packet again

/** @brief The item the BLE task is sending (BLE task only). */
static uint8_t s_item[CMD_FRAME_MAX];
/** @brief One packet of s_item (BLE task only). */
static uint8_t s_pkt[BLE_ATT_ATTR_MAX_LEN];

link_txq_h sys_ble_tx_create(uint32_t bytes, bool framed) {
  return link_txq_create(bytes, framed ? LINK_TXQ_BYTES(2, CMD_FRAME_MAX) : 0);
}

// The queue goes with its characteristic or its link, so it is used under the lock alone: a sender that waits for room
// does so here, not in the queue.
err_h sys_ble_tx_send(ble_find_f find, uint16_t uuid, cmd_in_t data, uint8_t flags, uint32_t wait_ms) {
  const TickType_t start = xTaskGetTickCount();
  const bool may_wait = (flags & (CMD_SEND_NOWAIT | CMD_SEND_SPARE)) == 0;
  while (data.len > 0) {
    link_txq_h tx = NULL;
    uint32_t max = 0;
    bool queued = false;
    lock();
    err_h err = find(&uuid, &tx);
    if (tx != NULL) {
      max = link_txq_max_len(tx, flags);
      max = max < CMD_FRAME_MAX ? max : CMD_FRAME_MAX;
      queued = data.len <= max && link_txq_push(tx, data, (cmd_in_t){0}, flags, 0);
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
    ERR_CHECK(data.len <= max, ERR_BLE_TOO_LONG, .uuid = uuid, .len = (uint16_t)data.len, .max = (uint16_t)max);
    ERR_CHECK(may_wait && xTaskGetTickCount() - start < MSEC(wait_ms), ERR_BLE_TX_FULL, .uuid = uuid,
              .len = (uint16_t)data.len);
    vTaskDelay(MSEC(SEND_POLL_MS));
  }
  return NULL;
}

uint32_t sys_ble_tx_take(link_txq_h tx) {
  link_txq_item_t item;
  if (!link_txq_take(tx, &item, 0)) {
    return 0;
  }
  memcpy(s_item, item.data, item.len);  // at most CMD_FRAME_MAX: sys_ble_tx_send
  link_txq_done(tx, &item);
  return item.len;
}

/**
 * @brief Sends one packet of s_pkt; again while NimBLE has no buffer and the link is the same.
 * @param[in,out] link The link
 * @param[in]     o    Where it goes
 * @param[in]     len  The packet's bytes, fragment header included
 * @return true when NimBLE took it; false when it cannot go (the link changed, or NimBLE refused it).
 */
static bool send_packet(ble_link_t* link, const ble_out_t* o, uint32_t len) {
  int rc;
  while ((rc = link->write(o, s_pkt, len)) == BLE_HS_ENOMEM) {
    vTaskDelay(MSEC(NOMEM_RETRY_MS));
    lock();
    const bool same = link->alive(o->conn);
    unlock();
    if (!same) {
      link->err_reported = false;
      return false;
    }
  }
  if (rc == 0 || rc == BLE_HS_ENOTCONN) {
    link->err_reported = false;
  } else if (!link->err_reported) {
    // Report once per failure streak: err_report pushes back onto BLE TX and must not self-amplify into a tight loop.
    link->err_reported = true;
    err_report(ERR_NEW(ERR_BLE_STACK, .rc = rc));
  }
  return rc == 0;
}

void sys_ble_tx_packets(ble_link_t* link, const ble_out_t* o, uint32_t len) {
  const uint32_t hdr = o->framed ? 1u : 0u;
  // The largest MTU has room for more than a value may have; the peer refuses such a packet.
  const uint32_t room = o->room < BLE_ATT_ATTR_MAX_LEN ? o->room : BLE_ATT_ATTR_MAX_LEN;
  const uint32_t chunk = room - hdr;
  uint8_t count = 0;
  for (uint32_t off = 0; off < len; count++) {
    const uint32_t n = len - off < chunk ? len - off : chunk;
    s_pkt[0] = (uint8_t)((off == 0 ? SYS_BLE_FRAG_FIRST : 0u) | (off + n == len ? SYS_BLE_FRAG_LAST : 0u) |
                         (count & SYS_BLE_FRAG_COUNT_MASK));
    memcpy(s_pkt + hdr, s_item + off, n);
    if (!send_packet(link, o, n + hdr)) {
      return;
    }
    off += n;
  }
}
