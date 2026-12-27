/**
 * @file sys_io_onewire.c
 * @brief The 1-Wire bus on a pin (sys_io_onewire.h): each slot is one exact pulse of the pin's device (the IO contract's PULSE), the
 * rest of the slot a wait that may be longer.
 */
#include "sys_io_onewire.h"

#include <string.h>

#include "board_time.h"

/* The times of a slot, in microseconds. */
#define RESET_LOW     480u  // at least 480
#define RESET_LOOK    550u  // the chips answer 15 to 60 after the reset, for 60 to 240: 70 after it is in every answer
#define RESET_REST    410u  // the reset's high time is at least 480
#define WRITE_1_LOW   6u    // 1 to 15
#define WRITE_1_REST  64u
#define WRITE_0_LOW   60u   // 60 to 120
#define WRITE_0_REST  10u
#define READ_LOW      3u    // at least 1
#define READ_LOOK     12u   // the bit is there for 15 from the slot's start
#define READ_REST     58u

#define SEARCH_ROM    0xF0u
#define ROM_BITS      (8u * SYS_IO_ONEWIRE_ROM)

err_h sys_io_onewire_reset(const sys_io_claim_t* p, bool* present) {
  bool high = true;
  ERR_TRY(sys_io_claim_pulse(p, false, RESET_LOW, RESET_LOOK, &high));
  board_time_delay_us(RESET_REST);
  *present = !high;
  return NULL;
}

static err_h write_bit(const sys_io_claim_t* p, bool bit) {
  ERR_TRY(sys_io_claim_pulse(p, false, bit ? WRITE_1_LOW : WRITE_0_LOW, 0, NULL));
  board_time_delay_us(bit ? WRITE_1_REST : WRITE_0_REST);
  return NULL;
}

static err_h read_bit(const sys_io_claim_t* p, bool* bit) {
  ERR_TRY(sys_io_claim_pulse(p, false, READ_LOW, READ_LOOK, bit));
  board_time_delay_us(READ_REST);
  return NULL;
}

err_h sys_io_onewire_write(const sys_io_claim_t* p, const uint8_t* data, size_t len) {
  for (size_t i = 0; i < 8u * len; i++) {
    ERR_TRY(write_bit(p, (data[i / 8u] >> (i % 8u) & 1u) != 0));
  }
  return NULL;
}

err_h sys_io_onewire_read(const sys_io_claim_t* p, uint8_t* data, size_t len) {
  memset(data, 0, len);
  for (size_t i = 0; i < 8u * len; i++) {
    bool bit = false;
    ERR_TRY(read_bit(p, &bit));
    data[i / 8u] |= (uint8_t)((bit ? 1u : 0u) << (i % 8u));
  }
  return NULL;
}

/**
 * @brief One pass of the search: the address after `rom`. At each bit the chips still in it answer the bit, then its opposite, and the
 * bus gives the AND of both: 0 and 0 is a fork. The pass takes the way of the last one up to its last fork taken to 0, takes 1 there,
 * and 0 at each later fork.
 * @param[in]     p    The bus
 * @param[in,out] rom  The last address found; the new one
 * @param[in,out] fork The bit of the last fork taken to 0, plus one; 0: none is left, this is the last chip
 * @param[out]    any  false: nobody answered
 * @return The error of the pin's device
 */
static err_h search_pass(const sys_io_claim_t* p, uint8_t rom[SYS_IO_ONEWIRE_ROM], size_t* fork, bool* any) {
  const uint8_t command = SEARCH_ROM;
  size_t last_zero = 0;
  ERR_TRY(sys_io_onewire_reset(p, any));
  if (!*any) {
    return NULL;
  }
  ERR_TRY(sys_io_onewire_write(p, &command, 1));
  for (size_t i = 0; i < ROM_BITS; i++) {
    const uint8_t mask = (uint8_t)(1u << (i % 8u));
    bool is_1 = false, is_0 = false;
    ERR_TRY(read_bit(p, &is_1));
    ERR_TRY(read_bit(p, &is_0));
    if (is_1 && is_0) {
      *any = false;  // nobody is left in the pass
      return NULL;
    }
    bool way = is_1;
    if (is_1 == is_0) {
      way = i + 1u < *fork ? (rom[i / 8u] & mask) != 0 : i + 1u == *fork;
      last_zero = way ? last_zero : i + 1u;
    }
    rom[i / 8u] = (uint8_t)(way ? rom[i / 8u] | mask : rom[i / 8u] & ~mask);
    ERR_TRY(write_bit(p, way));
  }
  *fork = last_zero;
  return NULL;
}

err_h sys_io_onewire_search(const sys_io_claim_t* p, uint8_t rom[][SYS_IO_ONEWIRE_ROM], size_t max, size_t* found) {
  uint8_t at[SYS_IO_ONEWIRE_ROM] = {0};
  size_t fork = 0;
  bool retried = false;
  *found = 0;
  while (*found < max) {
    uint8_t next[SYS_IO_ONEWIRE_ROM];
    size_t next_fork = fork;
    bool any = false;
    memcpy(next, at, sizeof(next));
    ERR_TRY(search_pass(p, next, &next_fork, &any));
    if (!any && *found == 0) {
      return NULL;
    }
    // A bus held low reads as an address of zeros, whose check sum fits: no chip has the family 0.
    if (!any || next[0] == 0 || sys_io_onewire_crc8(next, sizeof(next)) != 0) {
      ERR_CHECK(!retried, ERR_IO_BAD_READING, .id = p->pin.device, .pin = p->pin.pin);
      retried = true;
      continue;
    }
    retried = false;
    memcpy(at, next, sizeof(at));
    memcpy(rom[(*found)++], next, sizeof(next));
    fork = next_fork;
    if (fork == 0) {
      return NULL;
    }
  }
  return NULL;
}

uint8_t sys_io_onewire_crc8(const uint8_t* data, size_t len) {
  uint8_t crc = 0;
  for (size_t i = 0; i < len; i++) {
    crc ^= data[i];
    for (unsigned bit = 0; bit < 8; bit++) {
      crc = (uint8_t)(crc & 1u ? crc >> 1 ^ 0x8Cu : crc >> 1);  // the polynomial, the lowest bit first
    }
  }
  return crc;
}
