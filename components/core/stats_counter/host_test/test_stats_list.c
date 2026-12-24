/**
 * @file test_stats_list.c
 * @brief The registered counters read together: stats_counter_list and the command LIST (stats_counter_router.h).
 */
#include <string.h>

#include "stats_counter_router.h"

#include "host_err.h"
#include "host_test.h"

#define MODULE_A 0x71u
#define MODULE_B 0x72u

static stats_counter_t s_alone;
static struct {
  stats_counter_t lanes[2];
} s_state;

STATS_COUNTER_REGISTER(STATS_T_ALONE, MODULE_A, 1, s_alone)
STATS_COUNTER_REGISTER(STATS_T_LANE_0, MODULE_B, 1, s_state.lanes[0])
STATS_COUNTER_REGISTER(STATS_T_LANE_1, MODULE_B, 2, s_state.lanes[1])

#define COUNTERS 3u

void setUp(void) {
  s_alone = (stats_counter_t){0};
  memset(&s_state, 0, sizeof s_state);
}

void tearDown(void) {}

/** @brief The count of the counter `code` in `rows`; fails when it is not there once. */
static uint32_t count_of(const stats_counter_row_t* rows, uint32_t n, uint32_t code) {
  uint32_t found = 0;
  uint32_t count = 0;
  for (uint32_t i = 0; i < n; i++) {
    if (rows[i].code == code) {
      found++;
      count = rows[i].count;
    }
  }
  TEST_ASSERT_EQUAL_UINT32(1, found);
  return count;
}

static err_h list(uint8_t* data, uint32_t cap, uint32_t* len) {
  const uint8_t req[] = {MODULE_ID_STATS, CMD_DIR_READ, STATS_OP_LIST};
  cmd_out_t out = {.data = data, .cap = cap};
  err_h err = router_route((cmd_in_t){req, sizeof req}, &out);
  *len = out.len;
  return err;
}

void test_code_is_the_module_and_the_number_in_it(void) {
  TEST_ASSERT_EQUAL_HEX32(0x00710001u, STATS_T_ALONE);
  TEST_ASSERT_EQUAL_HEX32(0x00720002u, STATS_T_LANE_1);
}

void test_list_gives_every_registered_counter_by_its_code(void) {
  stats_counter_add(&s_alone, 7);
  stats_counter_add(&s_state.lanes[1], 2);

  stats_counter_row_t rows[COUNTERS];
  TEST_ASSERT_EQUAL_UINT32(COUNTERS, stats_counter_list(rows, COUNTERS));

  TEST_ASSERT_EQUAL_UINT32(7, count_of(rows, COUNTERS, STATS_T_ALONE));
  TEST_ASSERT_EQUAL_UINT32(0, count_of(rows, COUNTERS, STATS_T_LANE_0));
  TEST_ASSERT_EQUAL_UINT32(2, count_of(rows, COUNTERS, STATS_T_LANE_1));
}

void test_a_take_and_a_list_do_not_disturb_each_other(void) {
  stats_counter_row_t rows[COUNTERS];
  stats_counter_add(&s_alone, 3);
  (void)stats_counter_list(rows, COUNTERS);

  TEST_ASSERT_EQUAL_UINT32(3, stats_counter_take(&s_alone));
  stats_counter_add(&s_alone, 1);
  (void)stats_counter_list(rows, COUNTERS);

  TEST_ASSERT_EQUAL_UINT32(4, count_of(rows, COUNTERS, STATS_T_ALONE));
}

void test_the_command_answers_the_total_and_the_rows(void) {
  uint8_t data[CMD_DATA_MAX];
  uint32_t len = 0;
  stats_counter_add(&s_state.lanes[0], 5);

  TEST_ASSERT_NULL(list(data, sizeof data, &len));

  TEST_ASSERT_EQUAL_UINT32(1u + COUNTERS * sizeof(stats_counter_row_t), len);
  TEST_ASSERT_EQUAL_UINT8(COUNTERS, data[0]);
  stats_counter_row_t rows[COUNTERS];
  memcpy(rows, data + 1, sizeof rows);
  TEST_ASSERT_EQUAL_UINT32(5, count_of(rows, COUNTERS, STATS_T_LANE_0));
}

void test_the_command_with_little_room_says_how_many_there_are(void) {
  uint8_t data[1u + 2u * sizeof(stats_counter_row_t) + 3u];
  memset(data, 0xA5, sizeof data);
  uint32_t len = 0;

  TEST_ASSERT_NULL(list(data, sizeof data, &len));

  TEST_ASSERT_EQUAL_UINT8(COUNTERS, data[0]);
  TEST_ASSERT_EQUAL_UINT32(1u + 2u * sizeof(stats_counter_row_t), len);
  TEST_ASSERT_EQUAL_HEX8(0xA5, data[len]);

  TEST_ASSERT_ERR_ROOT(ERR_CMD_OUT_FULL, list(data, 0, &len));
}
