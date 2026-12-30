/**
 * @file test_port.c
 * @brief A UART port (device_esp_uart.md, sys_uart_contract.md): what goes out on a framed and on a raw line, what comes
 *        in by the line's mode and after a loss, the order of urgent sends, room and SPARE, and a port that is reset,
 *        removed or not made.
 *
 * Controller 1 is fake_uart.c's; the port's pin is a tgpio's. While CTS holds the line (`stuck`) the TX task stays with
 * the frame it has, and what is sent then waits in the port's queue.
 */
#include "host_err.h"
#include "../../../../sys/devices_contracts/sys_io_contract/host_test/iotest.h"

#include "fake_uart.h"
#include "kconfig/device_esp_uart.h"
#include "sys_uart_contract.h"

#define ESP_UART 0x004Du
#define GPIO     1
#define PORT     2
#define UART     1

/** @brief The port's CREATE config, as device_esp_uart.c has it: 16 B on the wire. */
typedef struct __attribute__((packed)) {
  uint8_t uart_num;
  sys_uart_mode_e mode;
  uint32_t baud;
  sys_uart_parity_e parity;
  uint8_t stop_bits;
  sys_io_pin_t pins[4];
} port_cfg_t;

_Static_assert(sizeof(port_cfg_t) == 16, "the port's create struct");

static err_h create_port(sys_uart_mode_e mode) {
  const port_cfg_t cfg = {.uart_num = UART, .mode = mode, .baud = 115200, .stop_bits = 1,
                          .pins = {pin_of(GPIO, 3), SYS_IO_PIN_NONE, SYS_IO_PIN_NONE, SYS_IO_PIN_NONE}};
  return create_raw(PORT, ESP_UART, 0, &cfg, sizeof cfg);
}

static void make_port(sys_uart_mode_e mode) {
  TEST_ASSERT_NULL(create_port(mode));
  host_idle();
}

void setUp(void) {
  dev_setup();
  io_reset();
  fake_uart_clear(UART);
  mk_gpio(GPIO, TGPIO_TYPE_ID, (tgpio_cfg_t){.count = 8});
}

void tearDown(void) {
  g_uart[UART].stuck = false;
  host_ms(200);
  dev_teardown();
}

/** @brief SEND_FRAME of `len` bytes, the first of them `first`. */
static err_h send(uint8_t first, uint32_t len, cmd_send_flag_e flags, uint16_t wait_ms) {
  uint8_t bytes[600] = {first};
  const sys_uart_send_frame_t args = {.frame = {.data = bytes, .len = len}, .wait_ms = wait_ms, .flags = flags};
  return sys_device_write(PORT, CONTRACT_UART_OP_SEND_FRAME, &args, sizeof args);
}

/** @brief CTS holds the line with one frame on it: every send from now on stays in the queue. */
static void hold_line(void) {
  g_uart[UART].stuck = true;
  TEST_ASSERT_NULL(send('h', 1, 0, 0));
  host_idle();
}

/** @brief The line brings bytes, then a pause, and the RX task has read them. */
static void hear(const uint8_t* bytes, uint32_t len) {
  fake_uart_hears(UART, bytes, len);
  host_ms(5);
}

/** @brief The message receive() took. */
static uint8_t s_msg[CMD_FRAME_MAX];

/** @brief RECEIVE without waiting: the next message in s_msg, and its length; 0 when there is none. */
static uint32_t receive(void) {
  cmd_out_t out = {.data = s_msg, .cap = sizeof s_msg};
  const sys_uart_receive_t key = {.wait_ms = 0};
  TEST_ASSERT_NULL(sys_device_call(PORT, CMD_DIR_READ, CONTRACT_UART_OP_RECEIVE,
                                   (cmd_in_t){.data = (const uint8_t*)&key, .len = sizeof key}, &out));
  return out.len;
}

/* ---- the line --------------------------------------------------------------------------------------------------- */

void test_framed_port_sends_cobs_and_crc_between_zeros(void) {
  make_port(SYS_UART_MODE_FRAMED);
  const sys_uart_send_frame_t args = {.frame = {.data = (const uint8_t*)"123456789", .len = 9}};

  TEST_ASSERT_NULL(sys_device_write(PORT, CONTRACT_UART_OP_SEND_FRAME, &args, sizeof args));
  host_ms(5);

  /* the CRC16-CCITT check value 0x29B1, low byte first */
  const uint8_t want[] = {0x00, 0x0C, '1', '2', '3', '4', '5', '6', '7', '8', '9', 0xB1, 0x29, 0x00};
  TEST_ASSERT_EQUAL_UINT32(sizeof want, g_uart[UART].line_len);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(want, g_uart[UART].line, sizeof want);
}

void test_frame_in_two_parts_goes_out_as_one_and_its_length_is_of_both(void) {
  make_port(SYS_UART_MODE_RAW);
  static const uint8_t k_long[CMD_FRAME_MAX];
  sys_uart_send_frame_t args = {.frame = {.data = (const uint8_t*)"ab", .len = 2},
                                .body = {.data = (const uint8_t*)"cde", .len = 3}};

  TEST_ASSERT_NULL(sys_device_write(PORT, CONTRACT_UART_OP_SEND_FRAME, &args, sizeof args));
  host_ms(5);

  TEST_ASSERT_EQUAL_UINT32(5, g_uart[UART].line_len);
  TEST_ASSERT_EQUAL_HEX8_ARRAY("abcde", g_uart[UART].line, 5);

  args.body = (cmd_in_t){.data = k_long, .len = CMD_FRAME_MAX - 1};
  TEST_ASSERT_ERR_ROOT(ERR_BAD_ARG, sys_device_write(PORT, CONTRACT_UART_OP_SEND_FRAME, &args, sizeof args));
}

void test_raw_port_sends_the_bytes_as_they_are(void) {
  make_port(SYS_UART_MODE_RAW);
  const uint8_t bytes[] = {0x00, 0xFF, 0x0A, 0x00};
  const sys_uart_send_frame_t args = {.frame = {.data = bytes, .len = sizeof bytes}};

  TEST_ASSERT_NULL(sys_device_write(PORT, CONTRACT_UART_OP_SEND_FRAME, &args, sizeof args));
  host_ms(5);

  TEST_ASSERT_EQUAL_UINT32(sizeof bytes, g_uart[UART].line_len);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(bytes, g_uart[UART].line, sizeof bytes);
}

void test_long_frame_goes_whole_as_the_fifo_takes_it(void) {
  make_port(SYS_UART_MODE_RAW);

  TEST_ASSERT_NULL(send('a', CMD_FRAME_MAX, 0, 0));
  host_ms(20);

  TEST_ASSERT_EQUAL_UINT32(512, g_uart[UART].line_len);
  TEST_ASSERT_EQUAL_UINT32(4, g_uart[UART].writes); /* 128 at a time */
}

void test_frame_the_line_brings_back_is_received(void) {
  make_port(SYS_UART_MODE_FRAMED);
  TEST_ASSERT_NULL(send('a', 40, 0, 0));
  host_ms(5);

  hear(g_uart[UART].line, g_uart[UART].line_len);

  TEST_ASSERT_EQUAL_UINT32(40, receive());
  TEST_ASSERT_EQUAL_UINT8('a', s_msg[0]);
}

/* ---- what comes in ---------------------------------------------------------------------------------------------- */

/** @brief "123456789" on a framed line; a frame of a peer that sends no 0x00 before it starts at its second byte. */
static const uint8_t k_line[] = {0x00, 0x0C, '1', '2', '3', '4', '5', '6', '7', '8', '9', 0xB1, 0x29, 0x00};

void test_framed_port_takes_each_frame_among_text(void) {
  make_port(SYS_UART_MODE_FRAMED);
  uint8_t bytes[300];
  memset(bytes, 't', sizeof bytes); /* more than the RX task reads at once */
  memcpy(bytes + 10, k_line, sizeof k_line);
  memcpy(bytes + 200, k_line, sizeof k_line);

  hear(bytes, sizeof bytes);

  for (int i = 0; i < 2; i++) {
    TEST_ASSERT_EQUAL_UINT32(9, receive());
    TEST_ASSERT_EQUAL_MEMORY("123456789", s_msg, 9);
  }
  TEST_ASSERT_EQUAL_UINT32(0, receive());
}

void test_framed_port_after_an_overflow_waits_for_a_zero(void) {
  make_port(SYS_UART_MODE_FRAMED);

  hear(k_line, 5);
  fake_uart_overflows(UART);
  host_ms(5);
  hear(k_line + 1, sizeof k_line - 1u); /* what follows a loss may be the end of anything */
  TEST_ASSERT_EQUAL_UINT32(0, receive());

  hear(k_line, sizeof k_line);
  TEST_ASSERT_EQUAL_UINT32(9, receive());
}

void test_framed_port_behind_its_line_is_put_right(void) {
  make_port(SYS_UART_MODE_FRAMED);
  hear(k_line, 5);
  g_uart[UART].behind = true;
  hear(k_line, sizeof k_line); /* kept back, and lost */

  hear(k_line, sizeof k_line);

  TEST_ASSERT_EQUAL_UINT32(9, receive());
  TEST_ASSERT_EQUAL_UINT32(0, receive());
}

void test_flush_drops_the_frame_being_joined(void) {
  make_port(SYS_UART_MODE_FRAMED);

  hear(k_line, 5);
  TEST_ASSERT_NULL(sys_device_write(PORT, CONTRACT_UART_OP_FLUSH, NULL, 0));
  hear(k_line + 1, sizeof k_line - 1u);

  TEST_ASSERT_EQUAL_UINT32(9, receive());
  TEST_ASSERT_EQUAL_UINT32(0, receive());
}

void test_raw_line_port_gives_lines_without_their_ends(void) {
  make_port(SYS_UART_MODE_RAW_LINE);

  hear((const uint8_t*)"one\r\n\ntw", 8);
  hear((const uint8_t*)"o\n", 2);

  TEST_ASSERT_EQUAL_UINT32(3, receive());
  TEST_ASSERT_EQUAL_MEMORY("one", s_msg, 3);
  TEST_ASSERT_EQUAL_UINT32(3, receive());
  TEST_ASSERT_EQUAL_MEMORY("two", s_msg, 3);
  TEST_ASSERT_EQUAL_UINT32(0, receive());
}

void test_raw_port_gives_what_came_before_a_pause_and_full_messages(void) {
  make_port(SYS_UART_MODE_RAW);
  uint8_t bytes[CMD_FRAME_MAX + 3u] = {0x00, 0x0A};

  hear(bytes, 2);
  TEST_ASSERT_EQUAL_UINT32(2, receive());
  TEST_ASSERT_EQUAL_HEX8_ARRAY(bytes, s_msg, 2);

  hear(bytes, sizeof bytes);
  TEST_ASSERT_EQUAL_UINT32(CMD_FRAME_MAX, receive());
  TEST_ASSERT_EQUAL_UINT32(3, receive());
}

void test_raw_message_whose_pause_was_not_told_ends_when_the_line_stays_silent(void) {
  make_port(SYS_UART_MODE_RAW);

  fake_uart_hears_no_pause(UART, (const uint8_t*)"abc", 3);
  host_ms(5);
  TEST_ASSERT_EQUAL_UINT32(0, receive());
  host_ms(300);

  TEST_ASSERT_EQUAL_UINT32(3, receive());
  TEST_ASSERT_EQUAL_MEMORY("abc", s_msg, 3);
}

void test_raw_message_on_the_slowest_line_stays_whole(void) {
  make_port(SYS_UART_MODE_RAW);
  const uint32_t bits = 12; /* of a byte with a parity bit and two stop bits */
  const uint32_t between_ms = (uint32_t)g_uart[UART].rx_full * bits * 1000u / SYS_UART_BAUD_MIN;

  fake_uart_hears_no_pause(UART, (const uint8_t*)"ab", 2);
  host_ms(between_ms);
  fake_uart_hears_no_pause(UART, (const uint8_t*)"cd", 2);
  host_ms(between_ms);
  hear((const uint8_t*)"e", 1);

  TEST_ASSERT_EQUAL_UINT32(5, receive());
  TEST_ASSERT_EQUAL_MEMORY("abcde", s_msg, 5);
}

void test_the_fifo_has_a_millisecond_of_room_at_921600_when_it_raises_its_interrupt(void) {
  make_port(SYS_UART_MODE_FRAMED);
  const int bytes_a_ms = 921600 / 10 / 1000;

  TEST_ASSERT_GREATER_THAN_INT(0, g_uart[UART].rx_full);
  TEST_ASSERT_LESS_OR_EQUAL_INT((int)FAKE_UART_FIFO - bytes_a_ms, g_uart[UART].rx_full);
}

/* ---- the queue -------------------------------------------------------------------------------------------------- */

void test_urgent_frame_goes_before_the_queued_ones(void) {
  make_port(SYS_UART_MODE_RAW);
  hold_line();
  TEST_ASSERT_NULL(send('a', 1, 0, 0));
  TEST_ASSERT_NULL(send('b', 1, 0, 0));
  TEST_ASSERT_NULL(send('X', 1, CMD_SEND_URGENT, 0));

  g_uart[UART].stuck = false;
  host_ms(100);

  TEST_ASSERT_EQUAL_UINT32(4, g_uart[UART].line_len);
  TEST_ASSERT_EQUAL_MEMORY("hXab", g_uart[UART].line, 4);
}

void test_spare_frames_leave_half_of_the_queue(void) {
  make_port(SYS_UART_MODE_RAW);
  hold_line();
  uint32_t spare = 0;
  err_h e = NULL;
  while ((e = send('t', 248, CMD_SEND_SPARE | CMD_SEND_NOWAIT, 0)) == NULL) { /* 256 bytes each */
    spare++;
  }
  TEST_ASSERT_ERR_HAS(ERR_UART_BUSY, e);

  TEST_ASSERT_EQUAL_UINT32(CONFIG_ESP_UART_TX_QUEUE / 2 / 256, spare);
  TEST_ASSERT_NULL(send('a', 248, 0, 0));
}

void test_send_waits_for_room_as_long_as_it_says(void) {
  make_port(SYS_UART_MODE_RAW);
  hold_line();
  err_h e = NULL;
  while ((e = send('f', 512, 0, 0)) == NULL) {
  }
  TEST_ASSERT_ERR_HAS(ERR_UART_BUSY, e);
  const TickType_t start = xTaskGetTickCount();

  TEST_ASSERT_ERR_HAS(ERR_UART_BUSY, send('a', 512, 0, 70));

  TEST_ASSERT_EQUAL_UINT32(70, xTaskGetTickCount() - start);
}

/* ---- reset, remove, a create that fails -------------------------------------------------------------------------- */

void test_reset_drops_what_is_queued(void) {
  make_port(SYS_UART_MODE_RAW);
  hold_line();
  TEST_ASSERT_NULL(send('a', 1, 0, 0));
  TEST_ASSERT_NULL(send('X', 1, CMD_SEND_URGENT, 0));

  TEST_ASSERT_NULL(op_write(PORT, CONTRACT_SYS_DEVICE_OP_RESET));
  g_uart[UART].stuck = false;
  host_ms(200);

  TEST_ASSERT_EQUAL_UINT32(1, g_uart[UART].line_len); /* the one on the line already */
}

void test_remove_ends_a_port_that_has_nothing_to_send(void) {
  TEST_ASSERT_NO_LEAK({
    make_port(SYS_UART_MODE_FRAMED);
    TEST_ASSERT_NULL(op_write(PORT, CONTRACT_SYS_DEVICE_OP_REMOVE));
    host_ms(5);
  });
  TEST_ASSERT_FALSE(g_uart[UART].installed);
}

void test_remove_ends_a_port_whose_line_stands_still(void) {
  TEST_ASSERT_NO_LEAK({
    make_port(SYS_UART_MODE_FRAMED);
    hold_line();
    TEST_ASSERT_NULL(send('a', 100, 0, 0));
    TEST_ASSERT_NULL(op_write(PORT, CONTRACT_SYS_DEVICE_OP_REMOVE));
    host_ms(5);
  });
  TEST_ASSERT_FALSE(g_uart[UART].installed);
}

void test_port_without_memory_gives_back_what_it_made(void) {
  bool made = false;
  uint32_t failed = 0;
  for (int after = 0; !made; after++) { /* every allocation of create() fails once */
    const size_t before = host_heap_in_use(0);
    host_heap_fail_after(after);
    const err_h e = create_port(SYS_UART_MODE_FRAMED);
    host_heap_fail_after(-1);
    made = e == NULL;
    err_free(e);
    host_ms(200);
    if (!made) {
      failed++;
      TEST_ASSERT_EQUAL_size_t(before, host_heap_in_use(0));
      TEST_ASSERT_FALSE(g_uart[UART].installed);
    }
  }
  TEST_ASSERT_GREATER_OR_EQUAL_UINT32(5, failed); /* the TX queue's three, the buffers, the tasks */
}
