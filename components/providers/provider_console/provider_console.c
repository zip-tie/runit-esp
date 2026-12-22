/**
 * @file provider_console.c
 * @brief The console provider (SYS_DATA_PROVIDER_TYPE_CONSOLE, provider_console.md): the board's console UART, and its
 * USB-Serial-JTAG when that is built in, as a framed provider. Each 0x00-delimited candidate that decodes with a good
 * CRC goes out of the provider's port; the bytes that are not frames (the console's text) are not sent.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "cmd.h"
#include "driver/uart.h"
#include "driver/uart_vfs.h"
#include "errors_esp.h"
#include "kconfig/provider_console.h"
#include "link_txq.h"
#include "provider_console.h"
#include "sdkconfig.h"
#include "sys_data_provider_driver.h"
#include "sys_uart_codec.h"
#include "utils.h"

#if (defined(CONFIG_ESP_CONSOLE_SECONDARY_USB_SERIAL_JTAG) && CONFIG_ESP_CONSOLE_SECONDARY_USB_SERIAL_JTAG) || \
    (defined(CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG) && CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG)
#define USB_JTAG 1
#include "driver/usb_serial_jtag.h"
#else
#define USB_JTAG 0
#endif

#define CONSOLE_PORT    CONFIG_ESP_CONSOLE_UART_NUM
#define USB_JTAG_TX_BUF 512u                        // the driver's TX buffer: a frame in a few writes
#define USB_JTAG_PIECE  (USB_JTAG_TX_BUF / 2u)      // the longest write the driver takes at once
#define UART_TX_BUF     4096u                       // the console's UART TX buffer: a burst waits there, not here
#define READ_CHUNK      64u
#define READ_WAIT_MS    1u

U_TASK_DEFINE(console_rx_task_h, CONFIG_PROVIDER_CONSOLE_RX_TASK_STACK);
U_TASK_DEFINE(console_tx_task_h, CONFIG_PROVIDER_CONSOLE_TX_TASK_STACK);
/** @brief Guards the provider slot: a frame goes out of the provider's port under it, and remove takes it to forget the provider. */
U_MUTEX_DEFINE(s_rx_lock);

/** @brief A line being read: its bytes up to the next 0x00. */
typedef struct {
  uint8_t buf[SYS_UART_WIRE_MAX];  /**< The bytes so far */
  uint32_t len;                    /**< Their count */
  bool overflow;                   /**< Longer than any frame: dropped at its 0x00 */
} line_rx_t;

/** @brief The provider: in the registry's slot. The console's line is static (s_console), made once. */
typedef struct {
  sys_data_provider_t base;
  uint8_t rx_flags;  // CMD_SEND_* of each frame it hears, out of the port
} provider_console_t;

/** @brief The console's line: its UART, its TX queue, and its RX lines. Made once; kept after the provider is removed. */
typedef struct {
  provider_console_t* provider;  /**< The provider now, under s_rx_lock; NULL: none */
  uart_port_t uart;              /**< The console's UART */
  link_txq_h txq;                /**< Made once: the console is never removed for good */
  uint8_t line[SYS_UART_LINE_MAX];  /**< The frame the TX task is writing */
  line_rx_t uart_rx;             /**< The UART's RX line */
#if USB_JTAG
  line_rx_t usb_rx;              /**< The USB-Serial-JTAG's RX line */
#endif
} console_port_t;

/** @brief The console's line, made by the first create. */
static console_port_t s_console;

/* ----------------------------------------------------------------------------
 * TX: the provider's send only queues the frame; tx_task writes it as the line takes it, the urgent ones first
 * ------------------------------------------------------------------------- */

#if USB_JTAG
/**
 * @brief Writes a frame to the USB-Serial-JTAG in pieces the driver takes, until the host stops reading.
 * @param data The frame's bytes
 * @param len  Their count
 */
static void write_usb(const uint8_t* data, uint32_t len) {
  uint32_t done = 0;
  while (done < len && usb_serial_jtag_is_connected()) {
    const uint32_t piece = len - done < USB_JTAG_PIECE ? len - done : USB_JTAG_PIECE;
    const int n = usb_serial_jtag_write_bytes(data + done, piece, MSEC(CONFIG_PROVIDER_CONSOLE_SEND_WAIT_MS));
    if (n <= 0) {
      return;
    }
    done += (uint32_t)n;
  }
}
#endif

/**
 * @brief Writes a frame to the console's UART when its TX buffer has room for all of it, and to the USB-Serial-JTAG too
 * when built in. The UART runs far slower than USB: a frame that does not fit its TX buffer now is not written there
 * (its host misses it, as a dropped frame), so a USB host is never held to the UART's pace.
 * @param p    The console's line
 * @param data The frame's bytes
 * @param len  Their count
 */
static void write_out(const console_port_t* p, const uint8_t* data, uint32_t len) {
  size_t room = 0;
  if (uart_get_tx_buffer_free_size(p->uart, &room) == ESP_OK && room >= len) {
    uart_write_bytes(p->uart, data, len);
  }
#if USB_JTAG
  write_usb(data, len);
#endif
}

/**
 * @brief The TX task: takes each frame off the TX queue and writes it, the urgent frames first.
 * @param arg The console's line (console_port_t*)
 */
static void tx_task(void* arg) {
  console_port_t* p = arg;
  while (true) {
    link_txq_item_t item;
    if (link_txq_take(p->txq, &item, LINK_TXQ_FOREVER)) {
      const uint32_t len = sys_uart_frame((cmd_in_t){.data = item.data, .len = item.len}, p->line);
      link_txq_done(p->txq, &item);  // framed into `line`: its room is free while the line is still busy with it
      write_out(p, p->line, len);
    }
  }
}

/**
 * @brief The port's input: the packet into the TX queue with its flags (NOWAIT: no room, dropped at once; else
 * CONFIG_PROVIDER_CONSOLE_SEND_WAIT_MS on the sender's task). What the queue does not take is lost.
 * @param self The port (not used)
 * @param from The sender's port ID (not used)
 * @param flags CMD_SEND_* of the packet
 * @param data  The packet
 * @param len   Its size
 */
static void console_in(data_matrix_port_t* self, data_matrix_port_id_t from, uint8_t flags, const uint8_t* data,
                       uint32_t len) {
  (void)self;
  (void)from;
  (void)link_txq_push(s_console.txq, (cmd_in_t){.data = data, .len = len}, (cmd_in_t){0}, flags,
                      CONFIG_PROVIDER_CONSOLE_SEND_WAIT_MS);
}

/* ----------------------------------------------------------------------------
 * RX: bytes -> the bytes up to each 0x00 -> COBS, CRC16 -> one frame to the provider's user
 * ------------------------------------------------------------------------- */

/**
 * @brief One candidate line: decoded and CRC-checked, a frame goes out of the provider's port whole. Anything else (the
 * ROM's text, a panic, typing, a line hit by noise) fails and is dropped without a word: the host's tool shows those
 * bytes as text.
 * @param p   The console's line
 * @param buf The candidate's bytes, decoded in place
 * @param len Their count
 */
static void rx_candidate(console_port_t* p, uint8_t* buf, uint32_t len) {
  const uint32_t n = sys_uart_unframe(buf, len);
  U_MUTEX_GUARD(s_rx_lock);
  provider_console_t* prov = p->provider;
  if (n > 0 && prov != NULL) {
    data_matrix_send(&prov->base.port, prov->rx_flags, buf, n);
  }
}

/**
 * @brief Feeds bytes to a line: a 0x00 ends the line, and a line that holds bytes and did not overflow is a candidate.
 * Other bytes are kept up to the buffer's size; past it the line overflows.
 * @param p     The console's line
 * @param rx    The line the bytes belong to (UART or USB-Serial-JTAG)
 * @param data  The bytes
 * @param count Their count
 */
static void rx_bytes(console_port_t* p, line_rx_t* rx, const uint8_t* data, int count) {
  for (int i = 0; i < count; i++) {
    if (data[i] == 0) {
      if (rx->len > 0 && !rx->overflow) {
        rx_candidate(p, rx->buf, rx->len);
      }
      rx->len = 0;
      rx->overflow = false;
    } else if (rx->len < sizeof(rx->buf)) {
      rx->buf[rx->len++] = data[i];
    } else {
      rx->overflow = true;
    }
  }
}

/**
 * @brief The RX task: reads the UART, and the USB-Serial-JTAG when it is connected, and feeds the bytes to their lines.
 * @param arg The console's line (console_port_t*)
 */
static void rx_task(void* arg) {
  console_port_t* p = arg;
  uint8_t chunk[READ_CHUNK];
  while (true) {
    // Wake on the first byte from UART0 (at most READ_WAIT_MS), then drain all buffered bytes with zero wait so short
    // frames are never held back by a multi-byte read timeout.
    int n = uart_read_bytes(p->uart, chunk, 1u, MSEC(READ_WAIT_MS));
    if (n > 0) {
      rx_bytes(p, &p->uart_rx, chunk, n);
      size_t avail = 0;
      while (uart_get_buffered_data_len(p->uart, &avail) == ESP_OK && avail > 0) {
        const size_t want = avail < sizeof(chunk) ? avail : sizeof(chunk);
        n = uart_read_bytes(p->uart, chunk, want, 0);
        if (n <= 0) {
          break;
        }
        rx_bytes(p, &p->uart_rx, chunk, n);
      }
    }
#if USB_JTAG
    if (usb_serial_jtag_is_connected()) {
      while ((n = usb_serial_jtag_read_bytes(chunk, sizeof(chunk), 0)) > 0) {
        rx_bytes(p, &p->usb_rx, chunk, n);
      }
    }
#endif
  }
}

/* ----------------------------------------------------------------------------
 * Provider driver registration (SYS_DATA_PROVIDER_TYPE_CONSOLE)
 * ------------------------------------------------------------------------- */

/**
 * @brief Makes the console provider. The console's line is made by the first create and stays after a remove.
 * @param p      The provider (provider_console_t*)
 * @param cfg_in The CREATE cfg (provider_console_cfg_t)
 * @return NULL, ERR_PROV_IN_USE while another provider holds the console, or the driver's error
 */
static err_h console_create(sys_data_provider_t* p, const void* cfg_in) {
  const provider_console_cfg_t* cfg = cfg_in;
  ERR_CHECK(s_console.provider == NULL, ERR_PROV_IN_USE, .provider = (uint8_t)p->port.id);
  if (!uart_is_driver_installed(CONSOLE_PORT)) {
    ERR_TRY_ESP(uart_driver_install(CONSOLE_PORT, CONFIG_PROVIDER_CONSOLE_DRIVER_RX_BUF, UART_TX_BUF, 0, NULL, 0));
    fflush(stdout);
    uart_vfs_dev_use_driver(CONSOLE_PORT);
  }
#if USB_JTAG
  if (!usb_serial_jtag_is_driver_installed()) {
    usb_serial_jtag_driver_config_t usb_cfg = {.tx_buffer_size = USB_JTAG_TX_BUF,
                                               .rx_buffer_size = CONFIG_PROVIDER_CONSOLE_DRIVER_RX_BUF};
    ERR_TRY_ESP(usb_serial_jtag_driver_install(&usb_cfg));
  }
#endif
  s_console.uart = CONSOLE_PORT;
  if (console_tx_task_h == NULL) {
    s_console.txq = link_txq_create(CONFIG_PROVIDER_CONSOLE_TX_QUEUE, LINK_TXQ_BYTES(2, CMD_FRAME_MAX));
    ERR_CHECK(s_console.txq != NULL, ERR_NO_MEM, .size = CONFIG_PROVIDER_CONSOLE_TX_QUEUE);
    U_TASK_START(console_tx_task_h, tx_task, &s_console, CONFIG_PROVIDER_CONSOLE_TX_TASK_PRIO);
  }
  provider_console_t* me = (provider_console_t*)p;
  me->rx_flags = cfg->rx_flags;
  p->state |= SYS_DATA_PROVIDER_STATE_WIRED | SYS_DATA_PROVIDER_STATE_FRAMED | SYS_DATA_PROVIDER_STATE_UP;
  {
    U_MUTEX_GUARD(s_rx_lock);
    s_console.provider = me;
  }
  if (console_rx_task_h == NULL) {
    U_TASK_START(console_rx_task_h, rx_task, &s_console, CONFIG_PROVIDER_CONSOLE_RX_TASK_PRIO);
  }
  return NULL;
}

/**
 * @brief Forgets the provider once a frame going out now has ended: the RX task never sends out of its port again.
 * The line stays (its drivers, its tasks, its queue) for the next create.
 * @param p The provider (not used: the console holds one provider at a time)
 */
static void console_remove(sys_data_provider_t* p) {
  (void)p;
  U_MUTEX_GUARD(s_rx_lock);
  s_console.provider = NULL;
}

SYS_DATA_PROVIDER_TYPE_DEFINE(SYS_DATA_PROVIDER_TYPE_CONSOLE, provider_console_cfg_t, provider_console_t,
                              console_create, console_remove, console_in, NULL, 0)
