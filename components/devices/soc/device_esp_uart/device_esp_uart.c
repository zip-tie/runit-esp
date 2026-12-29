/**
 * @file device_esp_uart.c
 * @brief The ESP's UART controller as a device, type 0x004D: implements the UART contract (sys_uart_contract.h) on
 * esp_driver_uart (device_esp_uart.md).
 *
 * Portable across ESP32 and ESP32-S3 via SOC_UART_NUM. A port is made by CREATE with any controller, mode, rate and pins
 * (a way to another board, a port for a device, a raw port the app reads); its struct (the registry's, on the heap), its
 * buffers in PSRAM (port_buf_t), its queues and its two tasks live as long as it does. Its reader is one at a time
 * (sys_uart_contract.h). A send waits in its TX queue (link_txq.h); the TX task puts it on the line, framed on a FRAMED
 * port (link_frame.h).
 */

#include "board_deadline.h"
#include "board_mem.h"
#include "driver/gpio.h"
#include "driver/uart.h"
#include "errors_esp.h"
#include "esp_intr_alloc.h"
#include "kconfig/device_esp_uart.h"
#include "link_frame.h"
#include "link_txq.h"
#include "sys_io_driver.h"
#include "sys_uart_contract.h"
#include "uart_fifo.h"
#include "utils.h"

SYS_DEVICE_TYPE_DECLARE(ESP_UART, 0x004D)

#define RX_TIMEOUT_SYMS  2u    // TOUT after ~2 idle symbols: a RAW message ends at a pause
#define RX_FULL          16    // bytes in the 128 B FIFO that raise the interrupt: 1.2 ms of room at 921600
#define RX_FLOW_THRESH   100u  // RTS asserted at this fill of the 128 B FIFO
#define RX_CHUNK         128u
#define TX_SLICE_WAIT_MS 50u   // a write waits in slices, so a REMOVE never waits on 1200 baud or CTS
#define RX_POLL_MS       100u  // the RX task looks at `stopping` at least this often: a REMOVE waits for it no longer
#define RX_SILENT_POLLS  2u    // so many with no event end a RAW message: longer than RX_FULL bytes take at SYS_UART_BAUD_MIN
#define PIN_COUNT        4u    // tx, rx, rts, cts

/** @brief CREATE config: 16 B, packed. */
typedef struct __attribute__((packed)) {
  uint8_t uart_num;              /**< Controller 0..SOC_UART_NUM-1, not one another driver has (the console's) */
  uint8_t mode;                  /**< sys_uart_mode_e */
  uint32_t baud;                 /**< SYS_UART_BAUD_MIN..MAX */
  uint8_t parity;                /**< sys_uart_parity_e */
  uint8_t stop_bits;             /**< 1 or 2 */
  sys_io_pin_t pins[PIN_COUNT];  /**< tx, rx, rts, cts; SYS_IO_PIN_NONE for none (tx or rx at least) */
} esp_uart_cfg_t;

_Static_assert(sizeof(esp_uart_cfg_t) == 16, "esp_uart_cfg_t size");
_Static_assert(CONFIG_ESP_UART_RX_QUEUE % 4 == 0, "ESP_UART_RX_QUEUE must be a multiple of 4");

/** @brief The bytes of a port, in PSRAM: only tasks touch them. */
typedef struct {
  _Alignas(4) uint8_t rx_queue[CONFIG_ESP_UART_RX_QUEUE];  /**< Of port_t.rx_rb */
  uint8_t line[LINK_FRAME_LINE_MAX];                       /**< What the TX task is writing */
  struct __attribute__((packed)) {
    sys_uart_rx_t hdr;  /**< What a subscriber gets before the message */
    uint8_t data[LINK_FRAME_CODE_MAX];
  } rx;                 /**< The message the RX task is joining */
  uint8_t chunk[RX_CHUNK];
} port_buf_t;

/** @brief One UART port: the controller, its line settings, its tasks and its rings (the SYS_DEVICE_CTX). */
typedef struct {
  uint8_t id;
  uart_port_t uart;
  uint8_t mode;
  uint8_t parity;
  uint8_t stop_bits;
  uint32_t baud;
  uint32_t init_baud;
  sys_io_claim_t pins[PIN_COUNT];
  sys_device_res_t res;
  SemaphoreHandle_t lock;  // the reader: claimed under it, and an RX_HOOK called under it
  sys_uart_rx_cb_f cb;     // the reader: an RX_HOOK, or
  void* cb_ctx;
  uint8_t owner;           // a subscriber (SYS_DEVICE_ID_NONE: none), its generation and op, or
  uint8_t owner_gen;
  uint16_t owner_op;
  bool reading;            // a RECEIVE / TRANSACT under way
  volatile uint32_t flush_seq;  // FLUSH and TRANSACT count it: the RX task drops what it was assembling
  volatile bool stopping;
  bool installed;
  QueueHandle_t events;     // esp_driver_uart's
  port_buf_t* buf;
  RingbufHandle_t rx_rb;    // messages for RECEIVE while nobody reads
  StaticRingbuffer_t rx_rb_mem;
  link_txq_h txq;
  TaskHandle_t rx_task;
  TaskHandle_t tx_task;
  SemaphoreHandle_t exited;  // given by each task as it ends
} port_t;

#define SYS_DEVICE_CTX port_t

/**
 * @brief Whether a reader holds the port: a C hook, a subscriber, or a RECEIVE / TRANSACT under way. Needs the lock held.
 * @param c The port.
 * @return true when a reader holds it.
 */
static bool has_reader(const port_t* c) {
  return c->cb != NULL || c->owner != SYS_DEVICE_ID_NONE || c->reading;
}

/** @brief The error of a port already held: its ID, and the owner that holds it. */
#define IN_USE(c) ERR_NEW(ERR_UART_IN_USE, .port = (c)->id, .owner = (c)->owner)

/**
 * @brief Drops what came in so far: the driver's input and the RECEIVE ring. Needs the lock held. Bumps the flush count, so
 * the RX task drops the message it was assembling.
 * @param c The port.
 */
static void flush_rx(port_t* c) {
  c->flush_seq++;
  (void)uart_flush_input(c->uart);
  u_ringbuf_clear(c->rx_rb);
}

/* ----------------------------------------------------------------------------
 * RX task: the driver's events -> one message -> the reader, or the RECEIVE ring
 * ------------------------------------------------------------------------- */

/**
 * @brief Delivers one whole message in c->buf->rx.data: to the C hook under the lock, to the RECEIVE ring, or to the
 * subscriber after the lock is let go. A hook is called under the lock: once RX_HOOK lets go, it is never called again.
 * @param c The port.
 * @param len The message length, in bytes.
 * @param[in,out] seq The RX task's count of flushes. A message assembled before a flush is dropped.
 */
static void deliver(port_t* c, uint32_t len, uint32_t* seq) {
  if (len == 0) {
    return;
  }
  uint8_t owner;
  uint8_t gen;
  uint16_t op;
  {
    U_MUTEX_GUARD(c->lock);
    const bool flushed = *seq != c->flush_seq;
    *seq = c->flush_seq;
    owner = flushed ? SYS_DEVICE_ID_NONE : c->owner;
    gen = c->owner_gen;
    op = c->owner_op;
    const bool here = !flushed && owner == SYS_DEVICE_ID_NONE;  // not dropped, not a subscriber's
    if (here && c->cb != NULL) {
      c->cb(c->cb_ctx, c->buf->rx.data, len);
    } else if (here) {  // for RECEIVE: when full, the oldest goes
      size_t old_len = 0;
      void* old = NULL;
      while (xRingbufferSend(c->rx_rb, c->buf->rx.data, len, 0) != pdTRUE &&
             (old = xRingbufferReceive(c->rx_rb, &old_len, 0)) != NULL) {
        vRingbufferReturnItem(c->rx_rb, old);
      }
    }
  }
  if (owner != SYS_DEVICE_ID_NONE) {
    c->buf->rx.hdr.port = c->id;
    err_report(sys_device_deliver(owner, gen, op, &c->buf->rx, (uint32_t)sizeof(c->buf->rx.hdr) + len));
  }
}

/**
 * @brief Feeds a FRAMED port's bytes into the frame being joined, delivering each frame as it completes.
 * @param c The port.
 * @param buf The bytes.
 * @param n Their number.
 * @param[in,out] frame The frame being joined, in c->buf->rx.data.
 * @param[in,out] seq The RX task's count of flushes, see deliver().
 */
static void feed_framed(port_t* c, const uint8_t* buf, uint32_t n, link_frame_rx_t* frame, uint32_t* seq) {
  cmd_in_t in = {.data = buf, .len = n};
  while (link_frame_rx(frame, &in) == LINK_FRAME_READY) {
    deliver(c, frame->len, seq);
  }
}

/**
 * @brief Feeds a raw port's bytes into the message being assembled, delivering each message as it completes: RAW_LINE at
 * a '\n' (a '\r' before it is removed), RAW and RAW_LINE at CMD_FRAME_MAX bytes.
 * @param c The port.
 * @param buf The bytes.
 * @param n Their number.
 * @param[in,out] len The length of the message being assembled.
 * @param[in,out] seq The RX task's count of flushes, see deliver().
 */
static void feed_raw(port_t* c, const uint8_t* buf, uint32_t n, uint32_t* len, uint32_t* seq) {
  for (uint32_t i = 0; i < n; i++) {
    if (c->mode == SYS_UART_MODE_RAW_LINE && buf[i] == '\n') {
      deliver(c, (*len > 0 && c->buf->rx.data[*len - 1u] == '\r') ? *len - 1u : *len, seq);
      *len = 0;
      continue;
    }
    c->buf->rx.data[(*len)++] = buf[i];
    if (*len == CMD_FRAME_MAX) {
      deliver(c, *len, seq);
      *len = 0;
    }
  }
}

/**
 * @brief The RX task: takes the driver's events and assembles the bytes into messages. On a FIFO overflow or a full buffer it
 * flushes, and a FRAMED port skips to where a frame can start; the same when the FIFO had to be put right (uart_fifo.h).
 * The driver drops an event that its queue has no room for, never the bytes: a RAW message whose pause was dropped ends when
 * the line stays silent. Ends when `stopping` is set, giving `exited`.
 * @param arg The port (port_t*).
 */
static void rx_task(void* arg) {
  port_t* c = arg;
  const bool framed = c->mode == SYS_UART_MODE_FRAMED;
  uint32_t len = 0;       // a raw port: the message being assembled
  link_frame_rx_t frame;  // a FRAMED port: the frame being joined
  link_frame_rx_init(&frame, LINK_FRAME_STREAM, c->buf->rx.data, sizeof(c->buf->rx.data));
  uint32_t seq = c->flush_seq;
  uint32_t silent = 0;  // polls in a row with no event
  uart_event_t ev;
  while (!c->stopping) {
    if (uart_fifo_repair(c->uart)) {
      len = 0;
      link_frame_rx_skip(&frame);
    }
    if (xQueueReceive(c->events, &ev, MSEC(RX_POLL_MS)) != pdTRUE) {
      if (c->mode == SYS_UART_MODE_RAW && ++silent >= RX_SILENT_POLLS) {
        deliver(c, len, &seq);
        len = 0;
      }
      continue;
    }
    silent = 0;
    if (seq != c->flush_seq) {
      seq = c->flush_seq;
      len = 0;
      link_frame_rx_init(&frame, LINK_FRAME_STREAM, c->buf->rx.data, sizeof(c->buf->rx.data));
    }
    if (ev.type == UART_DATA) {
      int got = 0;
      while ((got = uart_read_bytes(c->uart, c->buf->chunk, sizeof(c->buf->chunk), 0)) > 0) {
        if (framed) {
          feed_framed(c, c->buf->chunk, (uint32_t)got, &frame, &seq);
        } else {
          feed_raw(c, c->buf->chunk, (uint32_t)got, &len, &seq);
        }
      }
      if (c->mode == SYS_UART_MODE_RAW && ev.timeout_flag) {  // a pause in the line: a RAW message ends
        deliver(c, len, &seq);
        len = 0;
      }
    } else if (ev.type == UART_FIFO_OVF || ev.type == UART_BUFFER_FULL) {
      (void)uart_flush_input(c->uart);
      (void)xQueueReset(c->events);
      len = 0;
      link_frame_rx_skip(&frame);
      err_report(SYS_EVENT_PUBLISH_DEFER(UART_EV_OVERFLOW, c->id, 0, .dropped = 1));
    }
  }
  xSemaphoreGive(c->exited);
  vTaskDelete(NULL);
}

/* ----------------------------------------------------------------------------
 * TX task: the queue's next frame onto the line
 * ------------------------------------------------------------------------- */

/**
 * @brief The TX task: sends the queue's next frame onto the line, in slices, until `stopping` is set. Ends by giving `exited`.
 * @param arg The port (port_t*).
 */
static void tx_task(void* arg) {
  port_t* c = arg;
  while (!c->stopping) {
    link_txq_item_t item;
    if (!link_txq_take(c->txq, &item, LINK_TXQ_FOREVER)) {
      continue;
    }
    link_frame_tx_t tx = {.frame = {.data = item.data, .len = item.len},
                          .kind = c->mode == SYS_UART_MODE_FRAMED ? LINK_FRAME_STREAM : LINK_FRAME_NONE};
    const uint32_t len = link_frame_next(&tx, c->buf->line, sizeof(c->buf->line));  // `line` has room for a whole frame
    link_txq_done(c->txq, &item);  // copied: its room is free while the line is still busy with it
    uint32_t pos = 0;
    while (pos < len && !c->stopping) {
      const int n = uart_tx_chars(c->uart, (const char*)(c->buf->line + pos), len - pos);
      if (n > 0) {
        pos += (uint32_t)n;
      } else {
        (void)uart_wait_tx_done(c->uart, MSEC(TX_SLICE_WAIT_MS));
      }
    }
  }
  xSemaphoreGive(c->exited);
  vTaskDelete(NULL);
}

/**
 * @brief Queues one frame for the TX task.
 * @param c The port.
 * @param frame The frame, or its first part.
 * @param body The rest of a frame in two parts, else empty: 1..CMD_FRAME_MAX bytes in all.
 * @param wait_ms How long to wait for room in the queue (0: do not wait), at most SYS_UART_WAIT_MAX_MS.
 * @param flags The frame's queue flags (CMD_SEND_*, see link_txq_push).
 * @return NULL, ERR_BAD_ARG for a bad frame or wait, or ERR_UART_BUSY when the queue has no room.
 */
static err_h send(port_t* c, cmd_in_t frame, cmd_in_t body, uint16_t wait_ms, uint8_t flags) {
  const uint32_t len = frame.len + body.len;
  ERR_CHECK(len > 0 && len <= CMD_FRAME_MAX && wait_ms <= SYS_UART_WAIT_MAX_MS, ERR_BAD_ARG);
  ERR_CHECK(link_txq_push(c->txq, (const cmd_in_t[]){frame, body}, 2, flags, wait_ms), ERR_UART_BUSY, .port = c->id);
  return NULL;
}

/* ----------------------------------------------------------------------------
 * Contract operations (CONTRACT_UART)
 * ------------------------------------------------------------------------- */

/**
 * @brief CONTRACT_UART OP_INFO (read): the port's mode, baud rate, parity and stop bits.
 * @param c The port.
 * @param value The answer.
 * @return NULL.
 */
OP_DECLARE_READ(CONTRACT_UART, OP_INFO) {
  value->mode = c->mode;
  value->baud = c->baud;
  value->parity = c->parity;
  value->stop_bits = c->stop_bits;
  return NULL;
}

/**
 * @brief CONTRACT_UART OP_BAUD (read): the current baud rate.
 * @param c The port.
 * @param value The answer.
 * @return NULL.
 */
OP_DECLARE_READ(CONTRACT_UART, OP_BAUD) {
  *value = c->baud;
  return NULL;
}

/**
 * @brief CONTRACT_UART OP_BAUD (write): sets the baud rate, after the TX line is idle (waits up to 100 ms).
 * @param c The port.
 * @param args The baud rate, SYS_UART_BAUD_MIN..SYS_UART_BAUD_MAX.
 * @return NULL, ERR_UART_BAD_BAUD for a rate out of range, or the driver error.
 */
OP_DECLARE_WRITE(CONTRACT_UART, OP_BAUD) {
  ERR_CHECK(*args >= SYS_UART_BAUD_MIN && *args <= SYS_UART_BAUD_MAX, ERR_UART_BAD_BAUD, .baud = *args);
  (void)uart_wait_tx_done(c->uart, MSEC(100));
  ERR_TRY(ERR_ESP(uart_set_baudrate(c->uart, *args)));
  c->baud = *args;
  return NULL;
}

/**
 * @brief CONTRACT_UART OP_SEND (write, tail): queues a raw frame, given as the tail. Refused on a port a subscriber holds
 * (unless the caller is that subscriber), and on a FRAMED port a hook holds: raw bytes would break frames.
 * @param c The port.
 * @param args The wait and the flags.
 * @param tail The frame bytes.
 * @param tail_len Their length.
 * @return NULL, ERR_UART_IN_USE, or the error of send().
 */
OP_DECLARE_WRITE_TAIL(CONTRACT_UART, OP_SEND) {
  const bool held = c->owner != SYS_DEVICE_ID_NONE ? c->owner != sys_device_caller()
                                                   : c->cb != NULL && c->mode == SYS_UART_MODE_FRAMED;
  ERR_CHECK(!held, ERR_UART_IN_USE, .port = c->id, .owner = c->owner);
  return send(c, (cmd_in_t){tail, tail_len}, (cmd_in_t){0}, args->wait_ms, args->flags);
}

/**
 * @brief CONTRACT_UART OP_SEND_FRAME (write): queues the frame given in the args, see send().
 * @param c The port.
 * @param args The frame, the wait and the flags.
 * @return NULL, or the error of send().
 */
OP_DECLARE_WRITE(CONTRACT_UART, OP_SEND_FRAME) {
  return send(c, args->frame, args->body, args->wait_ms, args->flags);
}

/**
 * @brief RECEIVE (`tx` empty) and TRANSACT (`tx` set): makes the caller the port's reader for the call. TRANSACT flushes,
 * sends, then reads. Waits up to `wait_ms` for a message; when none comes, the answer is empty.
 * @param c The port.
 * @param tx The frame to send first (empty for RECEIVE).
 * @param wait_ms How long to wait for the message, at most SYS_UART_WAIT_MAX_MS.
 * @param[out] out The reply buffer.
 * @return NULL, ERR_UART_IN_USE when a reader holds the port, ERR_BAD_ARG, or the error of send() or the reply.
 */
static err_h read_one(port_t* c, cmd_in_t tx, uint16_t wait_ms, cmd_out_t* out) {
  ERR_CHECK(wait_ms <= SYS_UART_WAIT_MAX_MS, ERR_BAD_ARG);
  bool busy;
  {
    U_MUTEX_GUARD(c->lock);
    busy = has_reader(c);
    if (!busy) {
      c->reading = true;
      if (tx.len > 0) {
        flush_rx(c);
      }
    }
  }
  ERR_CHECK(!busy, ERR_UART_IN_USE, .port = c->id, .owner = c->owner);
  board_deadline_t limit;  // of the send and the answer together
  board_deadline_arm(&limit, wait_ms);
  err_h err = tx.len > 0 ? send(c, tx, (cmd_in_t){0}, wait_ms, 0) : NULL;
  if (err == NULL) {
    size_t len = 0;
    void* item = xRingbufferReceive(c->rx_rb, &len, board_deadline_left(&limit));
    if (item != NULL) {  // none came: an empty answer
      err = cmd_reply(out, item, (uint32_t)len);
      vRingbufferReturnItem(c->rx_rb, item);
    }
  }
  c->reading = false;
  return err;
}

/**
 * @brief CONTRACT_UART OP_RECEIVE (read): waits for the next message, see read_one().
 * @param c The port.
 * @param args The wait.
 * @param out The reply buffer.
 * @return The read_one() result.
 */
OP_DECLARE_READ_OUT(CONTRACT_UART, OP_RECEIVE) {
  return read_one(c, (cmd_in_t){0}, args->wait_ms, out);
}

/**
 * @brief CONTRACT_UART OP_TRANSACT (write, tail): sends the tail as a frame, then waits for the answer, see read_one().
 * @param c The port.
 * @param args The wait.
 * @param tail The frame to send; it must not be empty.
 * @param tail_len Its length.
 * @param out The reply buffer.
 * @return The read_one() result, or ERR_BAD_ARG for an empty frame.
 */
OP_DECLARE_WRITE_TAIL(CONTRACT_UART, OP_TRANSACT) {
  ERR_CHECK(tail_len > 0, ERR_BAD_ARG);
  return read_one(c, (cmd_in_t){tail, tail_len}, args->wait_ms, out);
}

/**
 * @brief CONTRACT_UART OP_FLUSH (write): drops what came in so far, unless a reader holds the port.
 * @param c The port.
 * @return NULL, or ERR_UART_IN_USE.
 */
OP_DECLARE_WRITE(CONTRACT_UART, OP_FLUSH) {
  bool busy;
  {
    U_MUTEX_GUARD(c->lock);
    busy = has_reader(c);
    if (!busy) {
      flush_rx(c);
    }
  }
  ERR_CHECK(!busy, ERR_UART_IN_USE, .port = c->id, .owner = c->owner);
  return NULL;
}

/**
 * @brief CONTRACT_UART OP_SUBSCRIBE (write): the calling device (in its create()) becomes the port's reader: each message
 * goes to its own op. `op` 0: the caller lets go.
 * @param c The port.
 * @param args The op to deliver to; 0 to let go.
 * @return NULL, ERR_BAD_ARG when there is no calling device, or ERR_UART_IN_USE.
 */
OP_DECLARE_WRITE(CONTRACT_UART, OP_SUBSCRIBE) {
  const uint8_t caller = sys_device_caller();
  ERR_CHECK(caller != SYS_DEVICE_ID_NONE, ERR_BAD_ARG);
  bool busy;
  {
    U_MUTEX_GUARD(c->lock);
    busy = args->op != 0 && has_reader(c);
    if (args->op == 0 && c->owner == caller) {
      c->owner = SYS_DEVICE_ID_NONE;
    } else if (args->op != 0 && !busy) {
      c->owner = caller;
      c->owner_gen = sys_device_gen(caller);
      c->owner_op = args->op;
      flush_rx(c);
    }
  }
  ERR_CHECK(!busy, ERR_UART_IN_USE, .port = c->id, .owner = c->owner);
  return NULL;
}

/**
 * @brief CONTRACT_UART OP_RX_HOOK (write): a C reader (a provider adapter) takes the port, and each message goes to its
 * callback. `cb` NULL: the hook with this `ctx` lets go.
 * @param c The port.
 * @param args The callback and its context.
 * @return NULL, or ERR_UART_IN_USE.
 */
OP_DECLARE_WRITE(CONTRACT_UART, OP_RX_HOOK) {
  bool busy;
  {
    U_MUTEX_GUARD(c->lock);
    busy = args->cb != NULL && has_reader(c);
    if (args->cb == NULL && c->cb_ctx == args->ctx) {
      c->cb = NULL;
    } else if (args->cb != NULL && !busy) {
      c->cb = args->cb;
      c->cb_ctx = args->ctx;
      flush_rx(c);
    }
  }
  ERR_CHECK(!busy, ERR_UART_IN_USE, .port = c->id, .owner = c->owner);
  return NULL;
}

/**
 * @brief CONTRACT_SYS_DEVICE OP_RESET (write): back to the baud rate of CREATE, with the TX queue cleared and the received
 * input dropped.
 * @param c The port.
 * @return NULL, or the driver error.
 */
OP_DECLARE_WRITE(CONTRACT_SYS_DEVICE, OP_RESET) {
  (void)uart_wait_tx_done(c->uart, MSEC(100));
  ERR_TRY(ERR_ESP(uart_set_baudrate(c->uart, c->init_baud)));
  c->baud = c->init_baud;
  link_txq_clear(c->txq);
  U_MUTEX_GUARD(c->lock);
  flush_rx(c);
  return NULL;
}

/* ----------------------------------------------------------------------------
 * Create and release
 * ------------------------------------------------------------------------- */

/**
 * @brief Suspend hook: a port has no outputs to make safe, so it keeps carrying a session's frames.
 * @param c The port (unused).
 * @return NULL.
 */
static err_h suspend(port_t* c) {
  return NULL;
}

/**
 * @brief Resume hook: nothing to restore (see suspend).
 * @param c The port (unused).
 * @return NULL.
 */
static err_h resume(port_t* c) {
  return NULL;
}

/**
 * @brief The port's resource, also after a create() that failed half-way. The tasks end first (the RX task within
 * RX_POLL_MS), then the hook hears the port go, and the driver, rings and semaphores are released.
 * @param arg The port (port_t*).
 * @return NULL.
 */
static err_h port_release(void* arg) {
  port_t* c = arg;
  c->stopping = true;
  const uint32_t tasks = (c->rx_task != NULL) + (c->tx_task != NULL);
  if (c->installed) {
    (void)uart_set_hw_flow_ctrl(c->uart, UART_HW_FLOWCTRL_DISABLE, 0);
    (void)uart_disable_rx_intr(c->uart);
  }
  if (c->tx_task != NULL) {
    link_txq_wake(c->txq);
  }
  for (uint32_t i = 0; i < tasks; i++) {
    (void)xSemaphoreTake(c->exited, portMAX_DELAY);
  }
  if (c->cb != NULL) {
    c->cb(c->cb_ctx, NULL, 0);
  }
  if (c->installed) {
    (void)uart_driver_delete(c->uart);
  }
  link_txq_free(c->txq);
  if (c->rx_rb != NULL) {
    vRingbufferDelete(c->rx_rb);
  }
  board_mem_free(c->buf);
  if (c->exited != NULL) {
    vSemaphoreDelete(c->exited);
  }
  if (c->lock != NULL) {
    vSemaphoreDelete(c->lock);
  }
  return NULL;
}

/**
 * @brief Validates the CREATE config: the controller, mode, parity, stop bits, the baud rate, that at least tx or rx is
 * set, and each pin (tx and rts are outputs). The controller must not have a driver installed already.
 * @param id The device id.
 * @param cfg The CREATE config.
 * @return NULL, or a range error, ERR_BAD_ARG, ERR_UART_BAD_BAUD, ERR_DEV_BAD_PIN, or ERR_UART_IN_USE.
 */
static err_h validate_cfg(uint8_t id, const esp_uart_cfg_t* cfg) {
  ERR_CHECK_RANGE(cfg->uart_num, 0, SOC_UART_NUM - 1);
  ERR_CHECK(cfg->mode <= SYS_UART_MODE_RAW_LINE && cfg->parity <= SYS_UART_PARITY_ODD &&
                (cfg->stop_bits == 1u || cfg->stop_bits == 2u) &&
                (sys_io_pin_valid(cfg->pins[0]) || sys_io_pin_valid(cfg->pins[1])),
            ERR_BAD_ARG);
  ERR_CHECK(cfg->baud >= SYS_UART_BAUD_MIN && cfg->baud <= SYS_UART_BAUD_MAX, ERR_UART_BAD_BAUD, .baud = cfg->baud);
  for (uint32_t i = 0; i < PIN_COUNT; i++) {
    const bool output = i == 0 || i == 2;  // tx, rts
    const sys_io_pin_t p = cfg->pins[i];
    ERR_CHECK(!sys_io_pin_valid(p) || (output ? GPIO_IS_VALID_OUTPUT_GPIO(p.pin) : GPIO_IS_VALID_GPIO(p.pin)),
              ERR_DEV_BAD_PIN, .id = id, .pin = p.pin);
  }
  ERR_CHECK(!uart_is_driver_installed(cfg->uart_num), ERR_UART_IN_USE, .port = id, .owner = SYS_DEVICE_ID_NONE);
  return NULL;
}

/**
 * @brief The GPIO number of a pin, for the driver.
 * @param p The pin.
 * @return The GPIO number, or UART_PIN_NO_CHANGE when the pin is not set.
 */
static int gpio_of(sys_io_pin_t p) {
  return sys_io_pin_valid(p) ? (int)p.pin : UART_PIN_NO_CHANGE;
}

/**
 * @brief CREATE: validates the config, claims the pins, and sets up the port: its lock, exit semaphore and RX ring, its TX
 * queue, the UART driver (its ISR in IRAM when configured), and the RX and TX tasks. Its resource is added once the claims
 * are made, so a failure after that releases what was made.
 * @param id The device id.
 * @param c The port.
 * @param cfg The CREATE config.
 * @return NULL, or the first setup error.
 */
static err_h create(uint8_t id, port_t* c, const esp_uart_cfg_t* cfg) {
  ERR_TRY(validate_cfg(id, cfg));
  for (uint32_t i = 0; i < PIN_COUNT; i++) {
    ERR_TRY(sys_io_claim_peripheral(id, &c->pins[i], cfg->pins[i]));  // the registry's resources: c stays where it is
  }
  c->id = id;
  c->uart = (uart_port_t)cfg->uart_num;
  c->mode = cfg->mode;
  c->parity = cfg->parity;
  c->stop_bits = cfg->stop_bits;
  c->baud = cfg->baud;
  c->init_baud = cfg->baud;
  c->owner = SYS_DEVICE_ID_NONE;
  ERR_TRY(sys_device_res_add(id, &c->res, port_release, c));  // from here on, a failure releases what was made
  c->lock = xSemaphoreCreateMutex();
  c->exited = xSemaphoreCreateCounting(2, 0);
  c->buf = board_mem_alloc(sizeof(*c->buf), BOARD_MEM_SPIRAM);
  if (c->buf != NULL) {
    c->rx_rb = xRingbufferCreateStatic(sizeof(c->buf->rx_queue), RINGBUF_TYPE_NOSPLIT, c->buf->rx_queue, &c->rx_rb_mem);
  }
  c->txq = link_txq_create(CONFIG_ESP_UART_TX_QUEUE, LINK_TXQ_BYTES(2, CMD_FRAME_MAX));
  ERR_CHECK(c->txq != NULL && c->lock != NULL && c->exited != NULL && c->rx_rb != NULL, ERR_NO_MEM,
            .size = CONFIG_ESP_UART_TX_QUEUE + sizeof(port_buf_t));

#if CONFIG_UART_ISR_IN_IRAM
  const int intr = ESP_INTR_FLAG_IRAM;
#else
  const int intr = 0;
#endif
  esp_err_t rc = uart_driver_install(c->uart, CONFIG_ESP_UART_ISR_RX_BUF, 0, CONFIG_ESP_UART_EVT_QUEUE_LEN,
                                     &c->events, intr);
  c->installed = rc == ESP_OK;
  const uart_config_t ucfg = {
      .baud_rate = (int)cfg->baud,
      .data_bits = UART_DATA_8_BITS,
      .parity = cfg->parity == SYS_UART_PARITY_EVEN  ? UART_PARITY_EVEN
                : cfg->parity == SYS_UART_PARITY_ODD ? UART_PARITY_ODD
                                                     : UART_PARITY_DISABLE,
      .stop_bits = cfg->stop_bits == 2u ? UART_STOP_BITS_2 : UART_STOP_BITS_1,
      .flow_ctrl = (uart_hw_flowcontrol_t)((sys_io_pin_valid(cfg->pins[2]) ? UART_HW_FLOWCTRL_RTS : 0) |
                                           (sys_io_pin_valid(cfg->pins[3]) ? UART_HW_FLOWCTRL_CTS : 0)),
      .rx_flow_ctrl_thresh = RX_FLOW_THRESH,
      .source_clk = UART_SCLK_DEFAULT,
  };
  rc = rc == ESP_OK ? uart_param_config(c->uart, &ucfg) : rc;
  rc = rc == ESP_OK ? uart_set_pin(c->uart, gpio_of(cfg->pins[0]), gpio_of(cfg->pins[1]), gpio_of(cfg->pins[2]),
                                   gpio_of(cfg->pins[3]))
                    : rc;
  rc = rc == ESP_OK ? uart_set_rx_timeout(c->uart, RX_TIMEOUT_SYMS) : rc;
  // ESP-IDF's 120 leaves 87 us at 921600: an interrupt held up longer loses bytes.
  rc = rc == ESP_OK ? uart_set_rx_full_threshold(c->uart, RX_FULL) : rc;
  ERR_CHECK(rc == ESP_OK, ERR_UART_INIT, .port = id);
  (void)uart_set_always_rx_timeout(c->uart, true);

  (void)xTaskCreatePinnedToCore(rx_task, "uart_rx", CONFIG_ESP_UART_RX_TASK_STACK, c, CONFIG_ESP_UART_RX_TASK_PRIO,
                                &c->rx_task, U_CORE_IO);
  (void)xTaskCreatePinnedToCore(tx_task, "uart_tx", CONFIG_ESP_UART_TX_TASK_STACK, c, CONFIG_ESP_UART_TX_TASK_PRIO,
                                &c->tx_task, U_CORE_IO);
  ERR_CHECK(c->rx_task != NULL && c->tx_task != NULL, ERR_NO_MEM,
            .size = CONFIG_ESP_UART_RX_TASK_STACK + CONFIG_ESP_UART_TX_TASK_STACK);
  return NULL;
}

/* ----------------------------------------------------------------------------
 * Type registration
 * ------------------------------------------------------------------------- */

/** @brief The op table (k_ops): the UART contract operations and the device reset. */
static const sys_device_op_t k_ops[] = {
    OP_ENTRY_W(CONTRACT_SYS_DEVICE, OP_RESET),  OP_ENTRY_R(CONTRACT_UART, OP_INFO),
    OP_ENTRY(CONTRACT_UART, OP_BAUD),           OP_ENTRY_W(CONTRACT_UART, OP_SEND),
    OP_ENTRY_R(CONTRACT_UART, OP_RECEIVE),      OP_ENTRY_W(CONTRACT_UART, OP_FLUSH),
    OP_ENTRY_W(CONTRACT_UART, OP_SUBSCRIBE),    OP_ENTRY_W(CONTRACT_UART, OP_TRANSACT),
    OP_ENTRY_W(CONTRACT_UART, OP_SEND_FRAME),   OP_ENTRY_W(CONTRACT_UART, OP_RX_HOOK),
};

SYS_DEVICE_TYPE_DEFINE(ESP_UART, esp_uart_cfg_t, create, suspend, resume, k_ops)
