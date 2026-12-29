/**
 * @file test_store.c
 * @brief Host tests of sys_actions storage API (sys_actions.c): init onboard records, set/framing validation,
 *        idempotent write skip, info/read/dump/copy/remove/remove_all, sorted list pagination and key filtering,
 *        and firmware-version / corrupt-blob guards.
 */
#include <string.h>

#include "cmd.h"
#include "crc.h"
#include "fake_nvs.h"
#include "kconfig/sys_actions.h"
#include "nvs_store.h"
#include "sys_actions.h"
#include "sys_actions_errors.h"

#include "host_err.h"
#include "host_test.h"

#define REC(n) SYS_ACTIONS_ID(SYS_ACTIONS_CLASS_USER, (n))

static const uint8_t k_one[] = {3, 0, 0x10, 0x01, 0x02};
static const uint8_t k_two[] = {3, 0, 0x10, 0x01, 0x02, 4, 0, 0x20, 0x01, 0x03, 0x04};

void setUp(void) {
  fake_nvs_reset();
  TEST_ASSERT_NULL(nvs_store_init(CONFIG_SYS_ACTIONS_PARTITION));
  TEST_ASSERT_NULL(sys_actions_init());
}

void tearDown(void) {
  sys_actions_abort();
}

void test_init_installs_onboard_records_and_set_skips_identical_write(void) {
  sys_actions_info_t info = {0};
  TEST_ASSERT_NULL(sys_actions_info(SYS_ACTIONS_ONBOARD_RESUME, &info));
  TEST_ASSERT_EQUAL_UINT16(1, info.count);
  TEST_ASSERT_NULL(sys_actions_info(SYS_ACTIONS_ONBOARD_SUSPEND, &info));
  TEST_ASSERT_NULL(sys_actions_info(SYS_ACTIONS_ONBOARD_RESET, &info));
  TEST_ASSERT_NULL(sys_actions_info(SYS_ACTIONS_ONBOARD_HARD_RESET, &info));

  TEST_ASSERT_NULL(sys_actions_set(REC(1), k_one, sizeof k_one));
  const uint32_t writes_before = fake_nvs_calls(FAKE_NVS_SET);
  TEST_ASSERT_NULL(sys_actions_set(REC(1), k_one, sizeof k_one));
  TEST_ASSERT_EQUAL_UINT32(writes_before, fake_nvs_calls(FAKE_NVS_SET));

  /* Same length, different content must still write to NVS. */
  const uint8_t k_one_alt[] = {3, 0, 0x10, 0x01, 0x99};
  TEST_ASSERT_NULL(sys_actions_set(REC(1), k_one_alt, sizeof k_one_alt));
  TEST_ASSERT_EQUAL_UINT32(writes_before + 1u, fake_nvs_calls(FAKE_NVS_SET));

  TEST_ASSERT_NULL(sys_actions_set(REC(1), k_two, sizeof k_two));
  TEST_ASSERT_EQUAL_UINT32(writes_before + 2u, fake_nvs_calls(FAKE_NVS_SET));
}

void test_set_validates_args_and_frame_boundaries(void) {
  TEST_ASSERT_ERR_IS(ERR_ACTION_BAD_ID, sys_actions_set(SYS_ACTIONS_ID_NONE, k_one, sizeof k_one));
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_actions_set(REC(1), NULL, sizeof k_one));
  TEST_ASSERT_ERR_IS(ERR_ACTION_EMPTY, sys_actions_set(REC(1), k_one, 0));
  TEST_ASSERT_ERR_IS(ERR_ACTION_TOO_BIG, sys_actions_set(REC(1), k_one, CONFIG_SYS_ACTIONS_MAX_BYTES + 1));

  /* Malformed frames: 1-byte tail, zero length, length past end, length > CMD_DATA_MAX. */
  const uint8_t trunc_len[] = {3};
  TEST_ASSERT_ERR_IS(ERR_ACTION_BAD_FRAME, sys_actions_set(REC(1), trunc_len, sizeof trunc_len));
  const uint8_t zero_len[] = {0, 0};
  TEST_ASSERT_ERR_IS(ERR_ACTION_BAD_FRAME, sys_actions_set(REC(1), zero_len, sizeof zero_len));
  const uint8_t past_end[] = {4, 0, 1, 2, 3};
  TEST_ASSERT_ERR_IS(ERR_ACTION_BAD_FRAME, sys_actions_set(REC(1), past_end, sizeof past_end));
  uint8_t too_big[2 + CMD_DATA_MAX + 1];
  const uint16_t big_len = CMD_DATA_MAX + 1;
  memcpy(too_big, &big_len, 2);
  TEST_ASSERT_ERR_IS(ERR_ACTION_BAD_FRAME, sys_actions_set(REC(1), too_big, sizeof too_big));

  /* Boundary valid frames: 1-byte payload and exact CMD_DATA_MAX payload. */
  const uint8_t min_frame[] = {1, 0, 0x42};
  TEST_ASSERT_NULL(sys_actions_set(REC(1), min_frame, sizeof min_frame));
  uint8_t max_frame[2 + CMD_DATA_MAX];
  const uint16_t max_len = CMD_DATA_MAX;
  memcpy(max_frame, &max_len, 2);
  memset(max_frame + 2, 0x55, CMD_DATA_MAX);
  TEST_ASSERT_NULL(sys_actions_set(REC(1), max_frame, sizeof max_frame));
}

typedef struct {
  uint32_t calls;
  uint32_t lens[4];
  uint8_t first[4];
  bool lasts[4];
  bool fail_first;
} dump_ctx_t;

static err_h on_dump(const uint8_t* frame, uint16_t len, bool last, void* ctx) {
  dump_ctx_t* d = ctx;
  if (d->calls < 4) {
    d->lens[d->calls] = len;
    d->first[d->calls] = frame[0];
    d->lasts[d->calls] = last;
  }
  d->calls++;
  return d->fail_first ? ERR_NEW(ERR_BAD_ARG) : NULL;
}

void test_info_read_dump_and_copy(void) {
  TEST_ASSERT_NULL(sys_actions_set(REC(2), k_two, sizeof k_two));

  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_actions_info(REC(2), NULL));
  sys_actions_info_t info = {0};
  TEST_ASSERT_NULL(sys_actions_info(REC(2), &info));
  TEST_ASSERT_EQUAL_UINT16(sizeof k_two, info.bytes);
  TEST_ASSERT_EQUAL_UINT16(2, info.count);
  TEST_ASSERT_EQUAL_HEX32(crc32_ieee(0, k_two, sizeof k_two), info.crc32);

  /* Read slices, exact end, past end, NULL args. */
  uint8_t buf[16];
  uint32_t got = 0;
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_actions_read(REC(2), 0, NULL, sizeof buf, &got));
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_actions_read(REC(2), 0, buf, sizeof buf, NULL));
  TEST_ASSERT_NULL(sys_actions_read(REC(2), 0, buf, 5, &got));
  TEST_ASSERT_EQUAL_UINT32(5, got);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(k_two, buf, 5);
  TEST_ASSERT_NULL(sys_actions_read(REC(2), 5, buf, sizeof buf, &got));
  TEST_ASSERT_EQUAL_UINT32(sizeof k_two - 5u, got);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(k_two + 5, buf, sizeof k_two - 5u);
  TEST_ASSERT_NULL(sys_actions_read(REC(2), sizeof k_two, buf, sizeof buf, &got));
  TEST_ASSERT_EQUAL_UINT32(0, got);
  TEST_ASSERT_ERR_IS(ERR_BAD_OFFSET, sys_actions_read(REC(2), sizeof k_two + 1, buf, sizeof buf, &got));

  /* Dump delivers every frame with `last` on the final one; stops on callback error. */
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_actions_dump(REC(2), NULL, NULL));
  dump_ctx_t d = {0};
  TEST_ASSERT_NULL(sys_actions_dump(REC(2), on_dump, &d));
  TEST_ASSERT_EQUAL_UINT32(2, d.calls);
  TEST_ASSERT_EQUAL_UINT32(3, d.lens[0]);
  TEST_ASSERT_EQUAL_HEX8(0x10, d.first[0]);
  TEST_ASSERT_FALSE(d.lasts[0]);
  TEST_ASSERT_EQUAL_UINT32(4, d.lens[1]);
  TEST_ASSERT_EQUAL_HEX8(0x20, d.first[1]);
  TEST_ASSERT_TRUE(d.lasts[1]);

  d = (dump_ctx_t){.fail_first = true};
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_actions_dump(REC(2), on_dump, &d));
  TEST_ASSERT_EQUAL_UINT32(1, d.calls);

  /* Copy duplicates to another ID. */
  TEST_ASSERT_NULL(sys_actions_copy(REC(2), REC(3)));
  TEST_ASSERT_NULL(sys_actions_read(REC(3), 0, buf, sizeof buf, &got));
  TEST_ASSERT_EQUAL_UINT32(sizeof k_two, got);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(k_two, buf, sizeof k_two);
}

void test_list_sorting_filtering_remove_and_remove_all(void) {
  TEST_ASSERT_NULL(sys_actions_remove_all());

  /* Store 10 records in unsorted order (including hex digits a..f and high nibbles) plus invalid NVS keys. */
  const uint32_t hex_id = 0x1a2b3c4fu;
  const uint32_t order[] = {REC(9), REC(2), REC(7), REC(1), REC(5), hex_id, REC(3), REC(8), REC(4), REC(6)};
  for (uint32_t i = 0; i < 10; i++) {
    TEST_ASSERT_NULL(sys_actions_set(order[i], k_one, sizeof k_one));
  }
  nvs_store_ns_t ns;
  TEST_ASSERT_NULL(nvs_store_open(CONFIG_SYS_ACTIONS_PARTITION, "actions", &ns));
  const uint8_t junk[] = {1, 2, 3};
  TEST_ASSERT_NULL(nvs_store_set(ns, "x00000001", junk, sizeof junk));
  TEST_ASSERT_NULL(nvs_store_set(ns, "a1234", junk, sizeof junk));
  TEST_ASSERT_NULL(nvs_store_set(ns, "a0000000g", junk, sizeof junk));
  TEST_ASSERT_NULL(nvs_store_set(ns, "a00000000", junk, sizeof junk));

  uint32_t ids[4];
  uint16_t count = 0;
  uint16_t total = 0;
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_actions_list(0, NULL, 4, &count, &total));
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_actions_list(0, ids, 4, NULL, &total));
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_actions_list(0, ids, 0, &count, &total));

  /* cap == 1 must work and return the smallest ID. */
  TEST_ASSERT_NULL(sys_actions_list(0, ids, 1, &count, &total));
  TEST_ASSERT_EQUAL_UINT16(10, total);
  TEST_ASSERT_EQUAL_UINT16(1, count);
  TEST_ASSERT_EQUAL_HEX32(REC(1), ids[0]);

  TEST_ASSERT_NULL(sys_actions_list(0, ids, 4, &count, &total));
  TEST_ASSERT_EQUAL_UINT16(10, total);
  TEST_ASSERT_EQUAL_UINT16(4, count);
  TEST_ASSERT_EQUAL_HEX32(REC(1), ids[0]);
  TEST_ASSERT_EQUAL_HEX32(REC(2), ids[1]);
  TEST_ASSERT_EQUAL_HEX32(REC(3), ids[2]);
  TEST_ASSERT_EQUAL_HEX32(REC(4), ids[3]);

  TEST_ASSERT_NULL(sys_actions_list(REC(8), ids, 4, &count, NULL));
  TEST_ASSERT_EQUAL_UINT16(3, count);
  TEST_ASSERT_EQUAL_HEX32(REC(8), ids[0]);
  TEST_ASSERT_EQUAL_HEX32(REC(9), ids[1]);
  TEST_ASSERT_EQUAL_HEX32(hex_id, ids[2]);

  TEST_ASSERT_NULL(sys_actions_remove(REC(5)));
  TEST_ASSERT_ERR_IS(ERR_ACTION_NOT_FOUND, sys_actions_remove(REC(5)));
  TEST_ASSERT_ERR_IS(ERR_ACTION_BAD_ID, sys_actions_remove(SYS_ACTIONS_ID_NONE));

  /* remove_all clears > 8 records across multiple passes. */
  TEST_ASSERT_NULL(sys_actions_remove_all());
  TEST_ASSERT_NULL(sys_actions_list(0, ids, 4, &count, &total));
  TEST_ASSERT_EQUAL_UINT16(0, count);
  TEST_ASSERT_EQUAL_UINT16(0, total);
}

void test_wrong_firmware_version_and_corrupt_blob(void) {
  nvs_store_ns_t ns;
  TEST_ASSERT_NULL(nvs_store_open(CONFIG_SYS_ACTIONS_PARTITION, "actions", &ns));

  uint8_t wrong_ver[2 + sizeof k_one] = {(uint8_t)(SYS_ACTIONS_FIRMWARE_VERSION + 1), 0};
  memcpy(wrong_ver + 2, k_one, sizeof k_one);
  TEST_ASSERT_NULL(nvs_store_set(ns, "a00000042", wrong_ver, sizeof wrong_ver));

  const uint32_t id = 0x42u;
  TEST_ASSERT_ERR_IS(ERR_ACTION_FIRMWARE, sys_actions_copy(id, REC(99)));
  uint8_t buf[16];
  uint32_t got = 0;
  TEST_ASSERT_NULL(sys_actions_read(id, 0, buf, sizeof buf, &got));
  TEST_ASSERT_EQUAL_UINT32(sizeof k_one, got);
  sys_actions_info_t info = {0};
  TEST_ASSERT_NULL(sys_actions_info(id, &info));
  TEST_ASSERT_EQUAL_UINT8(0, info.runs);
  TEST_ASSERT_NULL(sys_actions_set(id, k_one, sizeof k_one));
  TEST_ASSERT_NULL(sys_actions_info(id, &info));
  TEST_ASSERT_EQUAL_UINT8(1, info.runs);

  /* Corrupt blob <= 2 bytes fails load with ERR_ACTION_BAD_FRAME. */
  const uint8_t tiny[2] = {1, 0};
  TEST_ASSERT_NULL(nvs_store_set(ns, "a00000043", tiny, sizeof tiny));
  TEST_ASSERT_ERR_IS(ERR_ACTION_BAD_FRAME, sys_actions_read(0x43u, 0, buf, sizeof buf, &got));
}
