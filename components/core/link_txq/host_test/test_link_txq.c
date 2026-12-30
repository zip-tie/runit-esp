/**
 * @file test_link_txq.c
 * @brief The transmit queue of a link (link_txq.md): the order of the lanes, a frame made from two parts, the half that
 *        SPARE leaves free, waiting for room, the writer's sleep and wake, and the memory it takes.
 *
 * Every test makes its queue and frees it. In a lane a frame of n bytes takes n rounded up to 4, and 8 more: 32 bytes
 * take 40.
 */
#include <string.h>

#include "board_mem.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "link_txq.h"

#include "host_test.h"

static link_txq_h s_q;

/** @brief What a task of a test saw: the test asserts it after the task ran. */
static struct {
  bool returned;    /**< The call came back */
  bool ok;          /**< What it returned */
  uint8_t first;    /**< The first byte of the frame taken */
  TickType_t ticks; /**< How long the call took */
} s_seen;

static const uint8_t k_zeros[600];

void setUp(void) {
  s_q = NULL;
  memset(&s_seen, 0, sizeof s_seen);
}

void tearDown(void) {
  link_txq_free(s_q);
}

/** @brief Makes the test's queue. */
static void make(uint32_t bytes, uint32_t urgent_bytes) {
  s_q = link_txq_create(bytes, urgent_bytes);
  TEST_ASSERT_NOT_NULL(s_q);
}

/** @brief Queues `len` bytes, the first of them `first`, without a second part. */
static bool push(uint8_t first, uint32_t len, cmd_send_flag_e flags, uint32_t wait_ms) {
  uint8_t bytes[600] = {first};
  return link_txq_push(s_q, &(cmd_in_t){bytes, len}, 1, flags, wait_ms);
}

/** @brief Takes the next frame without waiting and gives it back: its first byte, or -1 when nothing is queued. */
static int next(void) {
  link_txq_item_t item;
  if (!link_txq_take(s_q, &item, 0)) {
    return -1;
  }
  const int first = item.data[0];
  link_txq_done(s_q, &item);
  return first;
}

/** @brief A writer that takes one frame, for as long as it takes, then ends. */
static void writer_task(void* arg) {
  const uint32_t wait_ms = (uint32_t)(uintptr_t)arg;
  const TickType_t start = xTaskGetTickCount();
  link_txq_item_t item;
  s_seen.ok = link_txq_take(s_q, &item, wait_ms);
  s_seen.ticks = xTaskGetTickCount() - start;
  if (s_seen.ok) {
    s_seen.first = item.data[0];
    link_txq_done(s_q, &item);
  }
  s_seen.returned = true;
  vTaskDelete(NULL);
}

/** @brief A sender that queues one frame of 24 bytes, 'S', and waits up to 100 ms for room, then ends. */
static void sender_task(void* arg) {
  (void)arg;
  s_seen.ok = push('S', 24, 0, 100);
  s_seen.returned = true;
  vTaskDelete(NULL);
}

/** @brief Starts the writer of s_q and lets it go to sleep. */
static void start_writer(uint32_t wait_ms) {
  TEST_ASSERT_EQUAL(pdPASS, xTaskCreate(writer_task, "writer", 4096, (void*)(uintptr_t)wait_ms, 5, NULL));
  host_idle();
  TEST_ASSERT_FALSE(s_seen.returned);
}

/* ---- the frames and their order --------------------------------------------------------------------------------- */

void test_take_gives_the_two_parts_as_one_frame(void) {
  make(256, 0);
  const uint8_t head[] = {1, 2, 3};
  const uint8_t body[] = {4, 5};

  TEST_ASSERT_TRUE(link_txq_push(s_q, (const cmd_in_t[]){{head, 3}, {0}, {body, 2}}, 3, 0, 0));

  link_txq_item_t item;
  TEST_ASSERT_TRUE(link_txq_take(s_q, &item, 0));
  const uint8_t want[] = {1, 2, 3, 4, 5};
  TEST_ASSERT_EQUAL_UINT32(5, item.len);
  TEST_ASSERT_EQUAL_MEMORY(want, item.data, 5);
  link_txq_done(s_q, &item);
}

void test_take_gives_urgent_frames_first_and_each_lane_in_order(void) {
  make(256, 256);
  TEST_ASSERT_TRUE(push('a', 4, 0, 0));
  TEST_ASSERT_TRUE(push('b', 4, 0, 0));
  TEST_ASSERT_TRUE(push('X', 4, CMD_SEND_URGENT, 0));
  TEST_ASSERT_TRUE(push('Y', 4, CMD_SEND_URGENT, 0));

  TEST_ASSERT_EQUAL_INT('X', next());
  TEST_ASSERT_EQUAL_INT('Y', next());
  TEST_ASSERT_EQUAL_INT('a', next());
  TEST_ASSERT_EQUAL_INT('b', next());
  TEST_ASSERT_EQUAL_INT(-1, next());
}

void test_urgent_frame_goes_in_turn_without_an_urgent_lane(void) {
  make(256, 0);
  TEST_ASSERT_TRUE(push('a', 4, 0, 0));
  TEST_ASSERT_TRUE(push('X', 4, CMD_SEND_URGENT, 0));

  TEST_ASSERT_EQUAL_INT('a', next());
  TEST_ASSERT_EQUAL_INT('X', next());
}

void test_clear_drops_both_lanes(void) {
  make(256, 256);
  TEST_ASSERT_TRUE(push('a', 4, 0, 0));
  TEST_ASSERT_TRUE(push('X', 4, CMD_SEND_URGENT, 0));

  link_txq_clear(s_q);

  TEST_ASSERT_EQUAL_INT(-1, next());
}

/* ---- the size of a frame ---------------------------------------------------------------------------------------- */

void test_bytes_counts_the_rounding_and_the_header(void) {
  TEST_ASSERT_EQUAL_UINT32(12, LINK_TXQ_BYTES(1, 1));
  TEST_ASSERT_EQUAL_UINT32(12, LINK_TXQ_BYTES(1, 4));
  TEST_ASSERT_EQUAL_UINT32(1048, LINK_TXQ_BYTES(2, 514)); /* two frames of 512 bytes with a CRC16 */
}

void test_lane_for_two_frames_takes_that_length_and_no_more(void) {
  make(LINK_TXQ_BYTES(2, 512), 0);
  TEST_ASSERT_EQUAL_UINT32(512, link_txq_max_len(s_q, 0));

  TEST_ASSERT_TRUE(push('a', 512, 0, 0));
  TEST_ASSERT_TRUE(push('b', 512, 0, 0));

  TEST_ASSERT_EQUAL_INT('a', next());
  TEST_ASSERT_EQUAL_INT('b', next());
}

void test_push_refuses_a_too_long_frame_at_once(void) {
  make(LINK_TXQ_BYTES(2, 512), 0);
  const TickType_t start = xTaskGetTickCount();

  /* 513 in two parts: their sum counts */
  TEST_ASSERT_FALSE(link_txq_push(s_q, (const cmd_in_t[]){{k_zeros, 512}, {k_zeros, 1}}, 2, 0, 100));

  TEST_ASSERT_EQUAL_UINT32(0, xTaskGetTickCount() - start);
}

void test_max_len_is_the_lane_of_the_flags(void) {
  make(256, 64);

  TEST_ASSERT_EQUAL_UINT32(120, link_txq_max_len(s_q, 0)); /* half of the lane, less the header */
  TEST_ASSERT_EQUAL_UINT32(24, link_txq_max_len(s_q, CMD_SEND_URGENT));
}

/* ---- SPARE ------------------------------------------------------------------------------------------------------ */

void test_spare_leaves_half_for_the_others(void) {
  make(256, 0);
  for (int i = 0; i < 3; i++) { /* 3 * 40 = 120 of the 128 */
    TEST_ASSERT_TRUE(push('t', 32, CMD_SEND_SPARE, 0));
  }

  TEST_ASSERT_FALSE(push('t', 32, CMD_SEND_SPARE, 0));

  for (int i = 0; i < 3; i++) { /* 240 of 256 */
    TEST_ASSERT_TRUE(push('a', 32, 0, 0));
  }
  TEST_ASSERT_FALSE(push('a', 32, 0, 0));
}

void test_spare_takes_exactly_half(void) {
  make(160, 0);
  TEST_ASSERT_TRUE(push('t', 32, CMD_SEND_SPARE, 0));
  TEST_ASSERT_FALSE(push('t', 36, CMD_SEND_SPARE, 0)); /* 84 of 80 with its header, 76 without */
  TEST_ASSERT_TRUE(push('t', 32, CMD_SEND_SPARE, 0));  /* 80 of 80 */

  TEST_ASSERT_FALSE(push('t', 1, CMD_SEND_SPARE, 0));
}

void test_spare_is_refused_at_once_even_with_a_wait(void) {
  make(160, 0);
  TEST_ASSERT_TRUE(push('a', 32, 0, 0));
  TEST_ASSERT_TRUE(push('a', 32, 0, 0));
  const TickType_t start = xTaskGetTickCount();

  TEST_ASSERT_FALSE(push('t', 32, CMD_SEND_SPARE, 100));

  TEST_ASSERT_EQUAL_UINT32(0, xTaskGetTickCount() - start);
}

void test_spare_counts_its_own_lane(void) {
  make(160, 160);
  for (int i = 0; i < 4; i++) {
    TEST_ASSERT_TRUE(push('a', 32, 0, 0)); /* the normal lane is full */
  }

  TEST_ASSERT_TRUE(push('X', 32, CMD_SEND_URGENT | CMD_SEND_SPARE, 0));
}

void test_spare_counts_the_frames_the_writer_holds(void) {
  make(64, 0);
  TEST_ASSERT_TRUE(push('a', 24, 0, 0));
  TEST_ASSERT_TRUE(push('b', 24, 0, 0)); /* 64 of 64 */
  link_txq_item_t a, b;
  TEST_ASSERT_TRUE(link_txq_take(s_q, &a, 0));
  TEST_ASSERT_TRUE(link_txq_take(s_q, &b, 0));
  const TickType_t start = xTaskGetTickCount();

  /* nothing is queued, but there is no room: refused, not left to wait */
  TEST_ASSERT_FALSE(push('t', 4, CMD_SEND_SPARE, 100));

  TEST_ASSERT_EQUAL_UINT32(0, xTaskGetTickCount() - start);
  link_txq_done(s_q, &a);
  link_txq_done(s_q, &b);
  TEST_ASSERT_TRUE(push('t', 4, CMD_SEND_SPARE, 0));
}

void test_spare_counts_the_padding_of_a_wrap(void) {
  make(128, 0);
  TEST_ASSERT_TRUE(push('a', 40, 0, 0)); /* bytes 0..47 */
  TEST_ASSERT_TRUE(push('b', 40, 0, 0)); /* bytes 48..95 */
  TEST_ASSERT_EQUAL_INT('a', next());
  TEST_ASSERT_EQUAL_INT('b', next());
  /* The 32 bytes left at the end are too few for 48: they are padding, the frame is at 0..47. In use: 80, half: 64. */
  TEST_ASSERT_TRUE(push('c', 40, 0, 0));

  TEST_ASSERT_FALSE(push('t', 4, CMD_SEND_SPARE, 0));

  TEST_ASSERT_EQUAL_INT('c', next());
  TEST_ASSERT_TRUE(push('t', 4, CMD_SEND_SPARE, 0));
}

/* ---- room ------------------------------------------------------------------------------------------------------- */

void test_push_with_nowait_fails_at_once_when_full(void) {
  make(64, 0);
  TEST_ASSERT_TRUE(push('a', 24, 0, 0));
  TEST_ASSERT_TRUE(push('b', 24, 0, 0));
  const TickType_t start = xTaskGetTickCount();

  TEST_ASSERT_FALSE(push('c', 24, CMD_SEND_NOWAIT, 100));

  TEST_ASSERT_EQUAL_UINT32(0, xTaskGetTickCount() - start);
}

void test_push_gives_up_after_its_wait(void) {
  make(64, 0);
  TEST_ASSERT_TRUE(push('a', 24, 0, 0));
  TEST_ASSERT_TRUE(push('b', 24, 0, 0));
  const TickType_t start = xTaskGetTickCount();

  TEST_ASSERT_FALSE(push('c', 24, 0, 50));

  TEST_ASSERT_EQUAL_UINT32(50, xTaskGetTickCount() - start);
}

void test_waiting_push_gets_the_room_when_the_writer_is_done(void) {
  make(64, 0);
  TEST_ASSERT_TRUE(push('a', 24, 0, 0));
  TEST_ASSERT_TRUE(push('b', 24, 0, 0));
  TEST_ASSERT_EQUAL(pdPASS, xTaskCreate(sender_task, "sender", 4096, NULL, 5, NULL));
  link_txq_item_t a;
  TEST_ASSERT_TRUE(link_txq_take(s_q, &a, 0));
  host_ms(10);
  TEST_ASSERT_FALSE(s_seen.returned); /* taken is not free yet */

  link_txq_done(s_q, &a);
  host_idle();

  TEST_ASSERT_TRUE(s_seen.returned);
  TEST_ASSERT_TRUE(s_seen.ok);
  TEST_ASSERT_EQUAL_INT('b', next());
  TEST_ASSERT_EQUAL_INT('S', next());
}

void test_full_normal_lane_does_not_hold_up_an_urgent_frame(void) {
  make(64, 64);
  TEST_ASSERT_TRUE(push('a', 24, 0, 0));
  TEST_ASSERT_TRUE(push('b', 24, 0, 0));

  TEST_ASSERT_TRUE(push('X', 24, CMD_SEND_URGENT, 0));

  TEST_ASSERT_EQUAL_INT('X', next());
}

/* ---- the writer's sleep ----------------------------------------------------------------------------------------- */

void test_push_wakes_the_sleeping_writer(void) {
  make(256, 0);
  start_writer(LINK_TXQ_FOREVER);

  TEST_ASSERT_TRUE(push('a', 4, 0, 0));
  host_idle();

  TEST_ASSERT_TRUE(s_seen.returned);
  TEST_ASSERT_TRUE(s_seen.ok);
  TEST_ASSERT_EQUAL_UINT8('a', s_seen.first);
}

void test_take_gives_up_after_its_wait(void) {
  make(256, 0);
  start_writer(50);

  host_ticks(60);

  TEST_ASSERT_TRUE(s_seen.returned);
  TEST_ASSERT_FALSE(s_seen.ok);
  TEST_ASSERT_EQUAL_UINT32(50, s_seen.ticks);
}

void test_wake_ends_the_writers_sleep_without_a_frame(void) {
  make(256, 0);
  start_writer(LINK_TXQ_FOREVER);

  link_txq_wake(s_q);
  host_idle();

  TEST_ASSERT_TRUE(s_seen.returned);
  TEST_ASSERT_FALSE(s_seen.ok);
}

void test_wake_before_the_sleep_is_not_lost(void) {
  make(256, 0);
  link_txq_wake(s_q); /* the owner stops a writer that is on its way to sleep */
  const TickType_t start = xTaskGetTickCount();

  link_txq_item_t item;
  TEST_ASSERT_FALSE(link_txq_take(s_q, &item, 100));

  TEST_ASSERT_EQUAL_UINT32(0, xTaskGetTickCount() - start);
}

void test_take_without_a_wait_does_not_sleep(void) {
  make(256, 0);
  const TickType_t start = xTaskGetTickCount();

  TEST_ASSERT_EQUAL_INT(-1, next());

  TEST_ASSERT_EQUAL_UINT32(0, xTaskGetTickCount() - start);
}

/* ---- memory ----------------------------------------------------------------------------------------------------- */

void test_create_rounds_a_size_up_to_4(void) {
  make(78, 0); /* 80: half is 40, one frame of 32 bytes */

  TEST_ASSERT_TRUE(push('t', 32, CMD_SEND_SPARE, 0));
}

void test_lanes_take_no_internal_ram(void) {
  const uint32_t before = board_mem_free_size(BOARD_MEM_INTERNAL);

  make(4096, 2048);

  TEST_ASSERT_LESS_THAN_UINT32(1024, before - board_mem_free_size(BOARD_MEM_INTERNAL)); /* what they are run with */
}

void test_free_gives_all_memory_back(void) {
  TEST_ASSERT_NO_LEAK({
    link_txq_h q = link_txq_create(256, 64);
    TEST_ASSERT_NOT_NULL(q);
    link_txq_free(q);
  });
}

void test_free_of_no_queue_does_nothing(void) {
  TEST_ASSERT_NO_LEAK(link_txq_free(NULL));
}

void test_create_keeps_nothing_when_the_heap_has_no_room(void) {
  for (int after = 0; after < 3; after++) { /* the queue, then the bytes of each lane: each of the three fails once */
    TEST_ASSERT_NO_LEAK({
      host_heap_fail_after(after);
      TEST_ASSERT_NULL(link_txq_create(256, 64));
      host_heap_fail_after(-1);
    });
  }
}
