/**
 * @file test_onewire.c
 * @brief Host tests of the exact pulse, the timed edges and the 1-Wire bus on them (sys_io_driver.h, sys_io_onewire.h): the bus is a
 *        few chips that answer the search as real ones do, each slot at its times.
 */
#include "host_err.h"
#include "iotest.h"
#include "sys_io_onewire.h"

#define GPIO  3u
#define PIN   2u
#define CHIPS 3u

/* ---- The chips ---- */

static uint8_t s_rom[CHIPS][SYS_IO_ONEWIRE_ROM];
static uint32_t s_present;  // bit per chip
static uint32_t s_in;       // still in the search
static uint32_t s_bits;     // since the reset
static uint8_t s_written[16];
static bool s_stuck;        // something holds the wire low
static uint32_t s_wrong;    // slots with times no chip understands

static bool rom_bit(size_t chip, uint32_t bit) {
  return (s_rom[chip][bit / 8u] >> (bit % 8u) & 1u) != 0;
}

static bool slot(uint8_t pin, const io_pulse_args_t* p) {
  TEST_ASSERT_EQUAL_UINT8(PIN, pin);
  TEST_ASSERT_EQUAL_UINT8(0, p->level);
  if (p->drive_us >= 480u) {
    s_wrong += p->sample_us - p->drive_us < 60u || p->sample_us - p->drive_us > 75u;  // where every presence pulse is
    s_in = s_present;
    s_bits = 0;
    return !s_stuck && s_present == 0;
  }
  const bool read = p->sample_us != 0;
  s_wrong += read ? p->drive_us < 1u || p->sample_us > 15u : !((p->drive_us >= 1u && p->drive_us <= 15u) || (p->drive_us >= 60u && p->drive_us <= 120u));
  const uint32_t at = s_bits++;
  if (s_stuck) {
    return false;
  }
  if (!read && at < 8u * sizeof s_written && p->drive_us <= 15u) {
    s_written[at / 8u] |= (uint8_t)(1u << (at % 8u));
  }
  if (at < 8u || at >= 8u + 3u * 64u) {
    return true;
  }
  const uint32_t bit = (at - 8u) / 3u, part = (at - 8u) % 3u;
  bool high = true;
  for (size_t i = 0; i < CHIPS; i++) {
    if (s_in >> i & 1u) {
      if (part == 2u && rom_bit(i, bit) != (p->drive_us <= 15u)) {
        s_in &= ~(1u << i);
      }
      high = high && rom_bit(i, bit) != (part == 1u);
    }
  }
  return high;
}

static sys_io_claim_t s_bus;

void setUp(void) {
  dev_setup();
  io_reset();
  mk_gpio(GPIO, TGPIO_TYPE_ID, (tgpio_cfg_t){.count = 8});
  mk_gpio(4, TFIXED_TYPE_ID, (tgpio_cfg_t){.count = 8});
  tgpio_pulse = slot;
  s_bus = (sys_io_claim_t){.pin = pin_of(GPIO, PIN), .locked = 1};
  s_present = s_bits = s_wrong = 0;
  s_stuck = false;
  memset(s_written, 0, sizeof s_written);
  for (size_t i = 0; i < CHIPS; i++) {
    static const uint8_t k_serial[CHIPS][7] = {{0x28, 0xFF, 1}, {0x28, 0x7F, 1, 0, 0, 0, 0x80}, {0x10, 0xFF, 1}};
    memcpy(s_rom[i], k_serial[i], 7);
    s_rom[i][7] = sys_io_onewire_crc8(s_rom[i], 7);
  }
}

void tearDown(void) {
  dev_teardown();
  io_reset();
}

/* ---- The bus ---- */

void test_the_check_sum(void) {
  static const uint8_t k_rom[] = {0x02, 0x1C, 0xB8, 0x01, 0x00, 0x00, 0x00, 0xA2};  // Maxim's application note 27
  TEST_ASSERT_EQUAL_HEX8(0xA2, sys_io_onewire_crc8(k_rom, 7));
  TEST_ASSERT_EQUAL_HEX8(0, sys_io_onewire_crc8(k_rom, 8));
}

void test_a_reset_tells_whether_someone_is_there(void) {
  bool present = true;
  TEST_ASSERT_NULL(sys_io_onewire_reset(&s_bus, &present));
  TEST_ASSERT_FALSE(present);
  s_present = 1;
  TEST_ASSERT_NULL(sys_io_onewire_reset(&s_bus, &present));
  TEST_ASSERT_TRUE(present);
  TEST_ASSERT_EQUAL_UINT32(0, s_wrong);
}

void test_bytes_go_lowest_bit_first(void) {
  const uint8_t out[] = {0xCC, 0x44, 0x01};
  TEST_ASSERT_NULL(sys_io_onewire_write(&s_bus, out, sizeof out));
  TEST_ASSERT_EQUAL_HEX8_ARRAY(out, s_written, sizeof out);
  TEST_ASSERT_EQUAL_UINT32(0, s_wrong);
}

void test_the_search_finds_every_chip_in_the_order_of_the_addresses(void) {
  uint8_t rom[4][SYS_IO_ONEWIRE_ROM];
  size_t found = 0;
  s_present = 7;
  TEST_ASSERT_NULL(sys_io_onewire_search(&s_bus, rom, 4, &found));
  TEST_ASSERT_EQUAL_size_t(3, found);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(s_rom[2], rom[0], 8);  // family 0x10: its bit 3 is 0
  TEST_ASSERT_EQUAL_HEX8_ARRAY(s_rom[1], rom[1], 8);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(s_rom[0], rom[2], 8);
  TEST_ASSERT_EQUAL_UINT32(0, s_wrong);
}

void test_the_search_stops_when_it_has_enough(void) {
  uint8_t rom[2][SYS_IO_ONEWIRE_ROM];
  size_t found = 0;
  s_present = 7;
  TEST_ASSERT_NULL(sys_io_onewire_search(&s_bus, rom, 2, &found));
  TEST_ASSERT_EQUAL_size_t(2, found);
}

void test_an_empty_bus_and_a_shorted_one(void) {
  uint8_t rom[2][SYS_IO_ONEWIRE_ROM];
  size_t found = 9;
  TEST_ASSERT_NULL(sys_io_onewire_search(&s_bus, rom, 2, &found));
  TEST_ASSERT_EQUAL_size_t(0, found);
  s_stuck = true;
  TEST_ASSERT_ERR_HAS(ERR_IO_BAD_READING, sys_io_onewire_search(&s_bus, rom, 2, &found));
}

/* ---- The pin it is on ---- */

void test_a_timed_pin_is_claimed_at_rest(void) {
  tgpio_trace[0] = '\0';
  TEST_ASSERT_NULL(create_user(10, ucfg(TU_TIMED, pin_of(GPIO, PIN), 1, 0, 0)));
  TEST_ASSERT_EQUAL_STRING("M3.2=5 K3.2 L3.2=1 ", tgpio_trace);
}

void test_a_pin_that_is_not_on_time_is_refused(void) {
  tgpio_trace[0] = '\0';
  TEST_ASSERT_ERR_HAS(ERR_DEV_UNKNOWN_OP, create_user(10, ucfg(TU_TIMED, pin_of(4, 1), 1, 0, 0)));
  TEST_ASSERT_EQUAL_STRING("", tgpio_trace);
}

void test_edges_are_let_go_before_the_pin(void) {
  uint32_t us[2];
  sys_io_edges_t edges = {.us = us, .max = 2, .mode = SYS_IO_INTR_MODE_BOTH_EDGES};
  TEST_ASSERT_NULL(create_user(10, ucfg(TU_TIMED, pin_of(GPIO, PIN), 1, 0, 0)));
  tuser_edges = &edges;
  TEST_ASSERT_NULL(op_write(10, OWN_TU_OP_EDGES));
  TEST_ASSERT_EQUAL_PTR(&edges, tgpio_edges[PIN]);
  TEST_ASSERT_NULL(op_write(10, CONTRACT_SYS_DEVICE_OP_REMOVE));
  TEST_ASSERT_NULL(tgpio_edges[PIN]);
  TEST_ASSERT_EQUAL_HEX64(0, locked_of(GPIO));
}
