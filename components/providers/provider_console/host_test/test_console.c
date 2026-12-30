/**
 * @file test_console.c
 * @brief The console provider (provider_console.md): a frame out on the UART and on USB, the order of urgent frames,
 *        what a slow or a missing host costs, and a frame in. On a chip with a USB-Serial-JTAG and on one without
 *        (the variant esp32), where the tests of the USB do nothing.
 *
 * The console is made once (a SYSTEM provider, as on the board) and stays: a test leaves its queue empty. The UART is
 * fake_uart.c's, the USB fake_usb.c's.
 */
#include "../../../sys/sys_data_provider/host_test/provtest.h"

#include "fake_uart.h"
#include "fake_usb.h"
#include "host_packet.h"
#include "kconfig/provider_console.h"
#include "provider_console.h"
#include "esp_private/esp_gpio_reserve.h"
#include "link_frame.h"

#define CONSOLE 1
#define UART    CONFIG_ESP_CONSOLE_UART_NUM
#ifdef CONFIG_ESP_CONSOLE_SECONDARY_USB_SERIAL_JTAG
#define HAS_USB true
#else
#define HAS_USB false
#endif
/** @brief At the start of a test of the USB: it ends here on a chip that has none. */
#define NEEDS_USB()  \
  do {               \
    if (!HAS_USB) {  \
      return;        \
    }                \
  } while (0)

static struct {
  uint32_t packets;
  cmd_send_flag_e flags;
  uint8_t data[64];
  uint32_t len;
} s_in;

static uint64_t s_reserved; /**< The pins reserved in ESP-IDF */

uint64_t esp_gpio_reserve(uint64_t gpio_mask) {
  const uint64_t before = s_reserved;
  s_reserved |= gpio_mask;
  return before;
}

/** @brief The port the console's frames go to. */
static void taker_in(data_matrix_port_t* self, data_matrix_port_id_t from, cmd_send_flag_e flags, cmd_in_t head,
                     cmd_in_t body) {
  uint8_t data[HOST_PACKET_MAX];
  const uint32_t len = host_packet_join(data, head, body);
  (void)self, (void)from;
  s_in.packets++;
  s_in.flags = flags;
  s_in.len = len;
  memcpy(s_in.data, data, len < sizeof s_in.data ? len : sizeof s_in.data);
}

static data_matrix_port_t s_taker = {.id = DATA_MATRIX_PORT(DATA_MATRIX_PORT_MODULE, 0x7D), .in = taker_in};

void setUp(void) {
  prov_setup();
  if (s_kept == 0) {
    const provider_console_cfg_t cfg = {.rx_flags = CMD_SEND_NOWAIT};
    TEST_ASSERT_NULL(sys_data_provider_create(CONSOLE, SYS_DATA_PROVIDER_TYPE_CONSOLE, true, &cfg, sizeof cfg));
    TEST_ASSERT_NULL(data_matrix_register(&s_taker));
    TEST_ASSERT_NULL(data_matrix_connect(&(data_matrix_link_t){.from = port_of(CONSOLE), .to = s_taker.id}));
    s_kept = 1;
  }
  host_idle();
  fake_uart_clear(UART);
  g_usb = (fake_usb_t){.installed = true, .connected = true};
  host_ms(2); /* the console sees the USB host */
  memset(&s_in, 0, sizeof s_in);
}

void tearDown(void) {
  g_usb.stuck = false;
  host_ms(2 * CONFIG_PROVIDER_CONSOLE_SEND_WAIT_MS); /* a write that waits ends, and what it held up goes */
  prov_teardown();
}

/** @brief What went out on USB and on the UART's line, for next_frame. */
#define ON_USB  g_usb.got, g_usb.got_len
#define ON_UART g_uart[UART].line, g_uart[UART].line_len

/** @brief The next frame from `*at` of the `len` bytes of `got`: its first byte, and `*at` after it. -1: none. */
static int next_frame(const uint8_t* got, uint32_t len, uint32_t* at) {
  uint8_t buf[LINK_FRAME_CODE_MAX];
  link_frame_rx_t rx;
  link_frame_rx_init(&rx, LINK_FRAME_STREAM, buf, sizeof buf);
  cmd_in_t in = {.data = got + *at, .len = len - *at};
  const link_frame_got_e ready = link_frame_rx(&rx, &in);
  *at = len - in.len;
  return ready == LINK_FRAME_READY ? buf[0] : -1;
}

static void push(uint8_t first, uint32_t len, cmd_send_flag_e flags) {
  uint8_t bytes[600] = {first};
  TEST_ASSERT_TRUE(send(CONSOLE, flags, bytes, len));
}

/* ---- out -------------------------------------------------------------------------------------------------------- */

void test_console_reserves_its_uart_pins(void) {
  TEST_ASSERT_EQUAL_HEX64((1ULL << CONFIG_ESP_CONSOLE_UART_TX_GPIO) | (1ULL << CONFIG_ESP_CONSOLE_UART_RX_GPIO),
                          s_reserved);
}

void test_frame_goes_on_the_uart_and_on_usb(void) {
  NEEDS_USB();
  TEST_ASSERT_TRUE(send(CONSOLE, 0, (const uint8_t*)"123456789", 9));
  host_ms(5);

  /* the CRC16-CCITT check value 0x29B1, low byte first */
  const uint8_t want[] = {0x00, 0x0C, '1', '2', '3', '4', '5', '6', '7', '8', '9', 0xB1, 0x29, 0x00};
  TEST_ASSERT_EQUAL_UINT32(sizeof want, g_uart[UART].line_len);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(want, g_uart[UART].line, sizeof want);
  TEST_ASSERT_EQUAL_UINT32(sizeof want, g_usb.got_len);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(want, g_usb.got, sizeof want);
}

void test_urgent_frame_goes_before_the_queued_ones(void) {
  push('a', 4, 0);
  push('b', 4, 0);
  push('X', 4, CMD_SEND_URGENT);

  host_ms(5);

  uint32_t at = 0;
  TEST_ASSERT_EQUAL_INT('X', next_frame(ON_UART, &at));
  TEST_ASSERT_EQUAL_INT('a', next_frame(ON_UART, &at));
  TEST_ASSERT_EQUAL_INT('b', next_frame(ON_UART, &at));
  TEST_ASSERT_EQUAL_UINT32(g_uart[UART].line_len, at);
}

void test_longest_frame_goes_to_usb_whole(void) {
  NEEDS_USB();
  push('a', CMD_FRAME_MAX, 0);
  host_ms(5);

  uint32_t at = 0;
  TEST_ASSERT_EQUAL_INT('a', next_frame(ON_USB, &at));
}

void test_queue_takes_frames_for_as_long_as_they_go_out(void) {
  for (int i = 0; i < 40; i++) { /* the queue holds 15 of them */
    fake_uart_clear(UART);
    g_usb.got_len = 0;
    push((uint8_t)(i + 1), 512, CMD_SEND_NOWAIT);
    host_ms(1);

    uint32_t at = 0;
    TEST_ASSERT_EQUAL_INT(i + 1, next_frame(ON_UART, &at));
  }
}

void test_uart_without_room_misses_the_frame_and_usb_has_it(void) {
  NEEDS_USB();
  g_uart[UART].tx_free = 5;

  push('a', 4, 0);
  host_ms(5);

  TEST_ASSERT_EQUAL_UINT32(0, g_uart[UART].line_len);
  TEST_ASSERT_GREATER_THAN_UINT32(0, g_usb.got_len);
}

void test_frames_without_a_usb_host_go_on_the_uart(void) {
  NEEDS_USB();
  g_usb.connected = false;

  push('a', 4, 0);
  host_ms(5);

  TEST_ASSERT_GREATER_THAN_UINT32(0, g_uart[UART].line_len);
  TEST_ASSERT_EQUAL_UINT32(0, g_usb.got_len);
}

void test_frame_waits_for_a_usb_host_that_seems_gone_for_a_tick(void) {
  NEEDS_USB();
  g_usb.connected = false;
  push('a', 4, 0);
  host_ms(1);

  g_usb.connected = true;
  host_ms(5);

  uint32_t at = 0;
  TEST_ASSERT_EQUAL_INT('a', next_frame(ON_USB, &at));
}

void test_without_a_usb_host_only_the_first_frame_waits_for_one(void) {
  NEEDS_USB();
  g_usb.connected = false;
  push('a', 4, 0);
  host_ms(20);
  fake_uart_clear(UART);

  for (int i = 0; i < 10; i++) {
    push('b', 4, 0);
  }
  host_ms(1);

  TEST_ASSERT_EQUAL_UINT32(10, g_uart[UART].writes);
}

void test_usb_host_that_comes_back_gets_the_next_frame(void) {
  NEEDS_USB();
  g_usb.connected = false;
  push('a', 4, 0);
  host_ms(20);

  g_usb.connected = true;
  push('b', 4, 0);
  host_ms(5);

  uint32_t at = 0;
  TEST_ASSERT_EQUAL_INT('b', next_frame(ON_USB, &at));
}

void test_usb_host_that_does_not_read_holds_up_only_the_first_frame(void) {
  NEEDS_USB();
  g_usb.stuck = true;
  for (int i = 0; i < 4; i++) {
    push('a', 4, 0);
  }

  host_ms(CONFIG_PROVIDER_CONSOLE_SEND_WAIT_MS + 5);

  TEST_ASSERT_EQUAL_UINT32(4, g_uart[UART].writes);
}

void test_usb_host_that_reads_again_gets_the_next_frame(void) {
  NEEDS_USB();
  g_usb.stuck = true;
  push('a', 4, 0);
  host_ms(CONFIG_PROVIDER_CONSOLE_SEND_WAIT_MS + 5);

  g_usb.stuck = false;
  push('b', 4, 0);
  host_ms(5);

  uint32_t at = 0;
  TEST_ASSERT_EQUAL_INT('b', next_frame(ON_USB, &at));
}

void test_nowait_frame_is_lost_at_once_when_the_queue_is_full(void) {
  NEEDS_USB();
  g_usb.stuck = true;
  push('h', 4, 0);
  host_idle(); /* the TX task has it, and waits for USB */
  for (int i = 0; i < CONFIG_PROVIDER_CONSOLE_TX_QUEUE / 520; i++) { /* a frame of 512 takes 520 */
    push('f', 512, CMD_SEND_NOWAIT);
  }
  const TickType_t start = xTaskGetTickCount();

  push('z', 512, CMD_SEND_NOWAIT);
  TEST_ASSERT_EQUAL_UINT32(0, xTaskGetTickCount() - start);

  g_usb.stuck = false;
  host_ms(2 * CONFIG_PROVIDER_CONSOLE_SEND_WAIT_MS);
  uint32_t at = 0;
  while (at < g_usb.got_len) {
    TEST_ASSERT_NOT_EQUAL_INT('z', next_frame(ON_USB, &at));
  }
}

/* ---- in --------------------------------------------------------------------------------------------------------- */

void test_frame_between_text_goes_out_of_the_port(void) {
  uint8_t line[LINK_FRAME_LINE_BYTES(5)];
  link_frame_tx_t tx = {.frame = {.data = (const uint8_t*)"hello", .len = 5}, .kind = LINK_FRAME_STREAM};
  const uint32_t len = link_frame_next(&tx, line, sizeof line);

  fake_uart_hears(UART, (const uint8_t*)"boot: ok\r\n", 10);
  fake_uart_hears(UART, line, len);
  fake_uart_hears(UART, (const uint8_t*)"more text", 9);
  host_ms(5);

  TEST_ASSERT_EQUAL_UINT32(1, s_in.packets);
  TEST_ASSERT_EQUAL_HEX8(CMD_SEND_NOWAIT, s_in.flags);
  TEST_ASSERT_EQUAL_UINT32(5, s_in.len);
  TEST_ASSERT_EQUAL_MEMORY("hello", s_in.data, 5);
}

void test_uart_behind_its_line_is_put_right(void) {
  uint8_t line[LINK_FRAME_LINE_BYTES(5)];
  link_frame_tx_t tx = {.frame = {.data = (const uint8_t*)"hello", .len = 5}, .kind = LINK_FRAME_STREAM};
  const uint32_t len = link_frame_next(&tx, line, sizeof line);
  g_uart[UART].behind = true;
  fake_uart_hears(UART, line, len); /* kept back, and lost */
  host_ms(5);

  fake_uart_hears(UART, line, len);
  host_ms(5);

  TEST_ASSERT_EQUAL_UINT32(1, s_in.packets);
  TEST_ASSERT_EQUAL_MEMORY("hello", s_in.data, 5);
}

/** @brief The bytes on the line of a frame of `len` bytes, 'a' + i % 26, into `line`. */
static uint32_t frame_of(uint8_t* line, uint32_t cap, uint32_t len) {
  uint8_t bytes[CMD_FRAME_MAX];
  for (uint32_t i = 0; i < len; i++) {
    bytes[i] = (uint8_t)('a' + i % 26u);
  }
  link_frame_tx_t tx = {.frame = {.data = bytes, .len = len}, .kind = LINK_FRAME_STREAM};
  return link_frame_next(&tx, line, cap);
}

void test_a_frame_goes_out_as_soon_as_the_uart_has_it(void) {
  uint8_t line[LINK_FRAME_LINE_BYTES(5)];
  fake_uart_hears(UART, line, frame_of(line, sizeof line, 5));

  host_idle(); /* no time passes: the driver's event wakes the task */

  TEST_ASSERT_EQUAL_UINT32(1, s_in.packets);
}

void test_the_longest_frame_that_came_in_many_pieces_goes_out_whole(void) {
  static uint8_t line[LINK_FRAME_LINE_BYTES(CMD_FRAME_MAX)];
  const uint32_t len = frame_of(line, sizeof line, CMD_FRAME_MAX);
  for (uint32_t at = 0; at < len; at += 120) { /* more events than the driver's queue holds */
    fake_uart_hears(UART, line + at, len - at < 120 ? len - at : 120);
  }

  host_idle();

  TEST_ASSERT_EQUAL_UINT32(1, s_in.packets);
  TEST_ASSERT_EQUAL_UINT32(CMD_FRAME_MAX, s_in.len);
  TEST_ASSERT_EQUAL_MEMORY("abcdefghijklmnopqrstuvwxyzabc", s_in.data, 29);
}

void test_the_frame_after_an_overflow_goes_out(void) {
  uint8_t line[LINK_FRAME_LINE_BYTES(5)];
  const uint32_t len = frame_of(line, sizeof line, 5);
  fake_uart_hears(UART, line, 4); /* the rest of it was lost */
  host_idle();
  fake_uart_overflows(UART);
  host_idle();

  fake_uart_hears(UART, line, len);
  host_idle();

  TEST_ASSERT_EQUAL_UINT32(1, s_in.packets);
  TEST_ASSERT_EQUAL_UINT32(5, s_in.len);
}

void test_the_uarts_fifo_has_a_millisecond_of_room_when_it_raises_its_interrupt(void) {
  const int bytes_a_ms = CONFIG_ESP_CONSOLE_UART_BAUDRATE / 10 / 1000;

  TEST_ASSERT_GREATER_THAN_INT(0, g_uart[UART].rx_full);
  TEST_ASSERT_LESS_OR_EQUAL_INT((int)FAKE_UART_FIFO - bytes_a_ms, g_uart[UART].rx_full);
}

void test_a_uart_that_says_nothing_is_still_put_right(void) {
  g_uart[UART].behind = true;

  host_ms(100);

  TEST_ASSERT_FALSE(g_uart[UART].behind);
}

void test_an_idle_uart_is_hardly_read(void) {
  if (HAS_USB) {
    return; /* the USB has no event, so the task looks every ms */
  }
  g_uart[UART].reads = 0;

  host_ms(1000);

  TEST_ASSERT_LESS_OR_EQUAL_UINT32(10, g_uart[UART].reads);
}
