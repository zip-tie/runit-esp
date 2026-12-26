/**
 * @file provider_console.c
 * @brief The console provider (SYS_DATA_PROVIDER_TYPE_CONSOLE, provider_console.md): the board's console UART, and its
 * USB-Serial-JTAG when that is built in, as a framed provider. Each frame that comes in (link_frame.h) goes out of the
 * provider's port; the bytes that are not frames (the console's text) are not sent.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>

#include "cmd.h"
#include "driver/uart.h"
#include "driver/uart_vfs.h"
#include "errors_esp.h"
#include "esp_private/esp_gpio_reserve.h"
#include "kconfig/provider_console.h"
#include "link_frame.h"
#include "link_txq.h"
#include "provider_console.h"
#include "sdkconfig.h"
#include "sys_data_provider_driver.h"
#include "uart_fifo.h"
#include "utils.h"

#if (defined(CONFIG_ESP_CONSOLE_SECONDARY_USB_SERIAL_JTAG) && CONFIG_ESP_CONSOLE_SECONDARY_USB_SERIAL_JTAG) || \
    (defined(CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG) && CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG)
#define USB_JTAG 1
#include "driver/usb_serial_jtag.h"
#else
#define USB_JTAG 0
#endif

#define CONSOLE_PORT    CONFIG_ESP_CONSOLE_UART_NUM
#define CONSOLE_PINS    ((1ULL << CONFIG_ESP_CONSOLE_UART_TX_GPIO) | (1ULL << CONFIG_ESP_CONSOLE_UART_RX_GPIO))
#define USB_JTAG_TX_BUF 512u                        // the driver's TX buffer: a frame in a few writes
#define USB_JTAG_PIECE  (USB_JTAG_TX_BUF / 2u)      // the longest write the driver takes at once
#define USB_GONE_MS     5u                          // no USB host for this long: none is there
#define UART_TX_BUF     4096u                       // the console's UART TX buffer: a burst waits there, not here
#define UART_RX_FULL    16                          // bytes in the 128 of the receive FIFO that raise the interrupt: 1.2 ms of room at 921600
#define UART_EVENTS     1u                          // the driver's event only wakes the RX task, which then reads all there is
#define READ_CHUNK      64u
#if USB_JTAG
#define RX_POLL_MS      1u                          // the USB-Serial-JTAG has no event: it is read this often
#else
#define RX_POLL_MS      100u                        // the UART's receiver is looked after at least this often (uart_fifo.h)
#endif

U_TASK_DEFINE(console_rx_task_h, CONFIG_PROVIDER_CONSOLE_RX_TASK_STACK);
U_TASK_DEFINE(console_tx_task_h, CONFIG_PROVIDER_CONSOLE_TX_TASK_STACK);
/** @brief Guards the provider slot: a frame goes out of the provider's port under it, and remove takes it to forget the provider. */
U_MUTEX_DEFINE(s_rx_lock);

/** @brief A line being read: the frame being joined from its bytes. */
typedef struct {
  link_frame_rx_t frame;
  uint8_t buf[LINK_FRAME_CODE_MAX];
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
  QueueHandle_t events;          /**< Its driver's events: bytes came in (UART_EVENTS) */
  link_txq_h txq;                /**< Made once: the console is never removed for good */
  uint8_t line[LINK_FRAME_LINE_MAX];  /**< The frame the TX task is writing */
  line_rx_t uart_rx;             /**< The UART's RX line */
#if USB_JTAG
  line_rx_t usb_rx;              /**< The USB-Serial-JTAG's RX line */
  volatile bool usb_gone;        /**< The TX task found no USB host and waits for none, until the RX task sees one */
  bool usb_full;                 /**< The host let a write wait its whole time: the next ones wait for nothing until it takes one */
#endif
} console_port_t;

/** @brief The console's line, made by the first create. */
static U_PSRAM_BSS console_port_t s_console;

/* ----------------------------------------------------------------------------
 * TX: the provider's send only queues the frame; tx_task writes it as the line takes it, the urgent ones first
 * ------------------------------------------------------------------------- */

#if USB_JTAG
/**
 * @brief Whether a USB host is there. ESP-IDF says no for a tick now and then while one is (it adds up the ticks with no
 * start of frame over the whole time, not in a row), so a no counts only when it lasts.
 * @param p The console's line
 * @return false when there is none; found out once, then answered at once until the RX task sees one
 */
static bool usb_host(console_port_t* p) {
  for (uint32_t ms = 0; !usb_serial_jtag_is_connected(); ms++) {
    if (p->usb_gone || ms == USB_GONE_MS) {
      p->usb_gone = true;
      return false;
    }
    vTaskDelay(MSEC(1));
  }
  return true;
}

/**
 * @brief Writes a frame to the USB-Serial-JTAG in pieces the driver takes, until the host stops reading. A host that is
 * there and does not read (a cable with no program at its end) holds up one frame only, not the UART's next ones.
 * @param p    The console's line
 * @param data The frame's bytes
 * @param len  Their count
 */
static void write_usb(console_port_t* p, const uint8_t* data, uint32_t len) {
  uint32_t done = 0;
  while (done < len && usb_host(p)) {
    const uint32_t piece = len - done < USB_JTAG_PIECE ? len - done : USB_JTAG_PIECE;
    const int n = usb_serial_jtag_write_bytes(data + done, piece, p->usb_full ? 0 : MSEC(CONFIG_PROVIDER_CONSOLE_SEND_WAIT_MS));
    p->usb_full = n <= 0;
    if (p->usb_full) {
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
static void write_out(console_port_t* p, const uint8_t* data, uint32_t len) {
  size_t room = 0;
  if (uart_get_tx_buffer_free_size(p->uart, &room) == ESP_OK && room >= len) {
    uart_write_bytes(p->uart, data, len);
  }
#if USB_JTAG
  write_usb(p, data, len);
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
      link_frame_tx_t tx = {.frame = {.data = item.data, .len = item.len}, .kind = LINK_FRAME_STREAM};
      const uint32_t len = link_frame_next(&tx, p->line, sizeof(p->line));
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
 * @param head  The packet, or its first part
 * @param body  The rest of a packet in two parts
 */
static void console_in(data_matrix_port_t* self, data_matrix_port_id_t from, uint8_t flags, cmd_in_t head,
                       cmd_in_t body) {
  (void)self;
  (void)from;
  (void)link_txq_push(s_console.txq, (const cmd_in_t[]){head, body}, 2, flags, CONFIG_PROVIDER_CONSOLE_SEND_WAIT_MS);
}

/* ----------------------------------------------------------------------------
 * RX: bytes -> one frame to the provider's user
 * ------------------------------------------------------------------------- */

/** @brief Starts a line: no byte of it has come in yet. */
static void rx_init(line_rx_t* rx) {
  link_frame_rx_init(&rx->frame, LINK_FRAME_STREAM, rx->buf, sizeof(rx->buf));
}

/**
 * @brief Feeds bytes to a line: each frame in them goes out of the provider's port whole. Anything else (the ROM's text,
 * a panic, typing, a line hit by noise) is dropped without a word: the host's tool shows those bytes as text.
 * @param p     The console's line
 * @param rx    The line the bytes belong to (UART or USB-Serial-JTAG)
 * @param data  The bytes
 * @param count Their count
 */
static void rx_bytes(console_port_t* p, line_rx_t* rx, const uint8_t* data, uint32_t count) {
  cmd_in_t in = {.data = data, .len = count};
  while (link_frame_rx(&rx->frame, &in) == LINK_FRAME_READY) {
    U_MUTEX_GUARD(s_rx_lock);
    provider_console_t* prov = p->provider;
    if (prov != NULL) {
      data_matrix_send(&prov->base.port, prov->rx_flags, (cmd_in_t){rx->buf, rx->frame.len}, (cmd_in_t){0});
    }
  }
}

/**
 * @brief The RX task: sleeps until the UART's driver has an event, reads all it holds, and the USB-Serial-JTAG when it is
 * connected, and feeds the bytes to their lines. Any event is a reason to read, also a full buffer (the driver goes on
 * once there is room); what an overflow cut is no whole frame, and dropped.
 * @param arg The console's line (console_port_t*)
 */
static void rx_task(void* arg) {
  console_port_t* p = arg;
  uint8_t chunk[READ_CHUNK];
  uart_event_t event;
  int n = 0;
  while (true) {
    (void)xQueueReceive(p->events, &event, MSEC(RX_POLL_MS));
    while ((n = uart_read_bytes(p->uart, chunk, sizeof(chunk), 0)) > 0) {
      rx_bytes(p, &p->uart_rx, chunk, (uint32_t)n);
    }
    if (uart_fifo_repair(p->uart)) {
      link_frame_rx_skip(&p->uart_rx.frame);
    }
#if USB_JTAG
    if (usb_serial_jtag_is_connected()) {
      p->usb_gone = false;
      while ((n = usb_serial_jtag_read_bytes(chunk, sizeof(chunk), 0)) > 0) {
        rx_bytes(p, &p->usb_rx, chunk, (uint32_t)n);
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
    ERR_TRY_ESP(uart_driver_install(CONSOLE_PORT, CONFIG_PROVIDER_CONSOLE_DRIVER_RX_BUF, UART_TX_BUF, UART_EVENTS,
                                    &s_console.events, 0));
    // ESP-IDF's 120 leaves 87 us at 921600: an interrupt held up longer lost bytes, so a command got no answer.
    ERR_TRY_ESP(uart_set_rx_full_threshold(CONSOLE_PORT, UART_RX_FULL));
    fflush(stdout);
    uart_vfs_dev_use_driver(CONSOLE_PORT);
    // ESP-IDF sets these pins up at boot and reserves them for nobody. A device on them would take the console's TX, and what
    // its line hears the console would hear too.
    (void)esp_gpio_reserve(CONSOLE_PINS);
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
    U_TASK_START(console_tx_task_h, tx_task, &s_console, CONFIG_PROVIDER_CONSOLE_TX_TASK_PRIO, U_CORE_IO);
  }
  provider_console_t* me = (provider_console_t*)p;
  me->rx_flags = cfg->rx_flags;
  p->state |= SYS_DATA_PROVIDER_STATE_WIRED | SYS_DATA_PROVIDER_STATE_FRAMED | SYS_DATA_PROVIDER_STATE_UP;
  {
    U_MUTEX_GUARD(s_rx_lock);
    s_console.provider = me;
  }
  if (console_rx_task_h == NULL) {
    rx_init(&s_console.uart_rx);
#if USB_JTAG
    rx_init(&s_console.usb_rx);
#endif
    U_TASK_START(console_rx_task_h, rx_task, &s_console, CONFIG_PROVIDER_CONSOLE_RX_TASK_PRIO, U_CORE_IO);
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
