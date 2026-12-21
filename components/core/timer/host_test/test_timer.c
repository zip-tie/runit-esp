/**
 * @file test_timer.c
 * @brief The board's timers (timer.md): when a callback runs, a restart and its phase, missed periods, which due
 *        timer runs first, stops, and callbacks that start or stop timers.
 *
 * The timers' task and its list stay from test to test (a file is one boot); every test stops its timers (tearDown).
 * Times are ticks (1 ms) from the test's start, taken in the callbacks.
 */
#include <string.h>

#include "board_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "host_freertos.h"
#include "host_test.h"

/** @brief A timer and what its callback saw. */
typedef struct probe {
  board_timer_t t;
  char name;                     /**< written to the order of calls */
  uint32_t calls;
  uint32_t at[16];               /**< the tick of each call, from the test's start */
  void (*then)(struct probe* p); /**< what the callback does after it counted, NULL: nothing */
} probe_t;

static probe_t a, b, c;
static TickType_t s_start;
static char s_order[32];
static uint32_t s_order_len;

static void count(void* ctx) {
  probe_t* p = ctx;
  if (p->calls < sizeof p->at / sizeof p->at[0]) {
    p->at[p->calls] = (uint32_t)(xTaskGetTickCount() - s_start);
  }
  p->calls++;
  if (s_order_len < sizeof s_order - 1) {
    s_order[s_order_len++] = p->name;
  }
  if (p->then != NULL) {
    p->then(p);
  }
}

static void probe_init(probe_t* p, char name) {
  memset(p, 0, sizeof *p);
  p->name = name;
  board_timer_init(&p->t, count, p);
}

void setUp(void) {
  probe_init(&a, 'a');
  probe_init(&b, 'b');
  probe_init(&c, 'c');
  memset(s_order, 0, sizeof s_order);
  s_order_len = 0;
  host_idle();
  s_start = xTaskGetTickCount();
}

void tearDown(void) {
  board_timer_stop(&a.t);
  board_timer_stop(&b.t);
  board_timer_stop(&c.t);
  host_idle();
}

/* ---- once ------------------------------------------------------------------------------------------------------- */

void test_timer_once_runs_its_callback_once_when_its_time_has_come(void) {
  board_timer_once(&a.t, 5);

  host_ms(4);
  TEST_ASSERT_EQUAL_UINT32(0, a.calls);
  host_ms(1);
  TEST_ASSERT_EQUAL_UINT32(1, a.calls);
  TEST_ASSERT_EQUAL_UINT32(5, a.at[0]);
  host_ms(50);
  TEST_ASSERT_EQUAL_UINT32(1, a.calls);
}

void test_timer_once_of_0_runs_without_time_passing(void) {
  board_timer_once(&a.t, 0);

  host_idle();

  TEST_ASSERT_EQUAL_UINT32(1, a.calls);
  TEST_ASSERT_EQUAL_UINT32(0, a.at[0]);
}

void test_timer_callback_gets_the_ctx_of_its_timer(void) {
  /* count() files each call under the probe its ctx points to: a's calls land in a only. */
  board_timer_once(&a.t, 2);
  board_timer_once(&b.t, 3);

  host_ms(3);

  TEST_ASSERT_EQUAL_UINT32(1, a.calls);
  TEST_ASSERT_EQUAL_UINT32(2, a.at[0]);
  TEST_ASSERT_EQUAL_UINT32(1, b.calls);
  TEST_ASSERT_EQUAL_UINT32(3, b.at[0]);
}

void test_timer_once_on_a_running_once_starts_it_again_from_now(void) {
  board_timer_once(&a.t, 10);
  host_ms(6);

  board_timer_once(&a.t, 10);

  host_ms(50);
  TEST_ASSERT_EQUAL_UINT32(1, a.calls);
  TEST_ASSERT_EQUAL_UINT32(16, a.at[0]);
}

void test_timer_once_on_a_periodic_timer_runs_it_once_from_now(void) {
  board_timer_start(&a.t, 10);
  host_ms(6);

  board_timer_once(&a.t, 10);

  host_ms(50);
  TEST_ASSERT_EQUAL_UINT32(1, a.calls);
  TEST_ASSERT_EQUAL_UINT32(16, a.at[0]);
}

/* ---- periodic --------------------------------------------------------------------------------------------------- */

void test_timer_start_runs_every_period_the_first_time_one_period_from_now(void) {
  board_timer_start(&a.t, 10);

  host_ms(35);

  TEST_ASSERT_EQUAL_UINT32(3, a.calls);
  TEST_ASSERT_EQUAL_UINT32(10, a.at[0]);
  TEST_ASSERT_EQUAL_UINT32(20, a.at[1]);
  TEST_ASSERT_EQUAL_UINT32(30, a.at[2]);
}

void test_timer_start_of_0_ms_runs_every_tick(void) {
  board_timer_start(&a.t, 0);

  host_ms(3);

  TEST_ASSERT_EQUAL_UINT32(3, a.calls);
  TEST_ASSERT_EQUAL_UINT32(1, a.at[0]);
  TEST_ASSERT_EQUAL_UINT32(2, a.at[1]);
  TEST_ASSERT_EQUAL_UINT32(3, a.at[2]);
}

void test_timer_start_again_with_the_same_period_keeps_its_phase(void) {
  board_timer_start(&a.t, 10);
  host_ms(6);

  board_timer_start(&a.t, 10);

  host_ms(4);
  TEST_ASSERT_EQUAL_UINT32(1, a.calls);
  TEST_ASSERT_EQUAL_UINT32(10, a.at[0]);
}

void test_timer_start_with_another_period_starts_again_from_now(void) {
  board_timer_start(&a.t, 10);
  host_ms(6);

  board_timer_start(&a.t, 20);

  host_ms(19);
  TEST_ASSERT_EQUAL_UINT32(0, a.calls);
  host_ms(1);
  TEST_ASSERT_EQUAL_UINT32(1, a.calls);
  TEST_ASSERT_EQUAL_UINT32(26, a.at[0]);
}

void test_timer_start_on_a_running_once_starts_it_again_from_now(void) {
  board_timer_once(&a.t, 10);
  host_ms(6);

  board_timer_start(&a.t, 10);

  host_ms(20);
  TEST_ASSERT_EQUAL_UINT32(2, a.calls);
  TEST_ASSERT_EQUAL_UINT32(16, a.at[0]);
  TEST_ASSERT_EQUAL_UINT32(26, a.at[1]);
}

/* ---- late ------------------------------------------------------------------------------------------------------- */

void test_timer_late_by_less_than_a_period_stays_in_its_phase(void) {
  board_timer_start(&a.t, 10);

  host_ticks_pass(13); /* no task ran meanwhile */
  host_idle();
  host_ms(7);

  TEST_ASSERT_EQUAL_UINT32(2, a.calls);
  TEST_ASSERT_EQUAL_UINT32(13, a.at[0]);
  TEST_ASSERT_EQUAL_UINT32(20, a.at[1]);
}

void test_timer_late_by_a_whole_period_skips_it_and_runs_a_period_after_now(void) {
  board_timer_start(&a.t, 10);

  host_ticks_pass(20); /* due at 10, and at 20 again */
  host_idle();
  host_ms(10);

  TEST_ASSERT_EQUAL_UINT32(2, a.calls);
  TEST_ASSERT_EQUAL_UINT32(20, a.at[0]);
  TEST_ASSERT_EQUAL_UINT32(30, a.at[1]);
}

void test_timer_late_by_many_periods_runs_once_not_in_a_burst(void) {
  board_timer_start(&a.t, 10);

  host_ticks_pass(35);
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(1, a.calls);
  host_ms(10);

  TEST_ASSERT_EQUAL_UINT32(2, a.calls);
  TEST_ASSERT_EQUAL_UINT32(35, a.at[0]);
  TEST_ASSERT_EQUAL_UINT32(45, a.at[1]);
}

/* ---- which timer, and when the task wakes ----------------------------------------------------------------------- */

void test_timer_of_the_due_timers_the_one_that_waited_longest_runs_first(void) {
  /* The list puts the newest first: c, b, a. The longest wait is a's, the shortest c's. */
  board_timer_once(&a.t, 2);
  board_timer_once(&b.t, 4);
  board_timer_once(&c.t, 6);

  host_ticks_pass(10);
  host_idle();

  TEST_ASSERT_EQUAL_STRING("abc", s_order);
}

void test_timer_of_the_due_timers_the_longest_waiting_runs_first_wherever_it_is_listed(void) {
  board_timer_once(&a.t, 6);
  board_timer_once(&b.t, 2);
  board_timer_once(&c.t, 4);

  host_ticks_pass(10);
  host_idle();

  TEST_ASSERT_EQUAL_STRING("bca", s_order);
}

void test_timer_task_wakes_for_the_nearest_timer_of_many(void) {
  board_timer_once(&a.t, 30);
  board_timer_once(&b.t, 10);
  board_timer_once(&c.t, 20);

  host_ms(30);

  TEST_ASSERT_EQUAL_STRING("bca", s_order);
  TEST_ASSERT_EQUAL_UINT32(10, b.at[0]);
  TEST_ASSERT_EQUAL_UINT32(20, c.at[0]);
  TEST_ASSERT_EQUAL_UINT32(30, a.at[0]);
}

void test_timer_start_wakes_the_task_asleep_until_a_later_timer(void) {
  board_timer_once(&a.t, 100);
  host_ms(10);

  board_timer_once(&b.t, 5);

  host_ms(5);
  TEST_ASSERT_EQUAL_UINT32(1, b.calls);
  TEST_ASSERT_EQUAL_UINT32(15, b.at[0]);
}

void test_timer_start_wakes_the_task_asleep_with_no_timer(void) {
  host_ms(10); /* the task sleeps with nothing to wait for */

  board_timer_once(&a.t, 3);

  host_ms(3);
  TEST_ASSERT_EQUAL_UINT32(1, a.calls);
  TEST_ASSERT_EQUAL_UINT32(13, a.at[0]);
}

/* ---- stop ------------------------------------------------------------------------------------------------------- */

void test_timer_stop_ends_the_calls(void) {
  board_timer_start(&a.t, 10);
  host_ms(15);

  board_timer_stop(&a.t);

  host_ms(50);
  TEST_ASSERT_EQUAL_UINT32(1, a.calls);
}

void test_timer_stop_of_a_once_before_its_time_ends_it(void) {
  board_timer_once(&a.t, 10);
  host_ms(5);

  board_timer_stop(&a.t);

  host_ms(50);
  TEST_ASSERT_EQUAL_UINT32(0, a.calls);
}

void test_timer_stop_of_a_stopped_timer_does_nothing(void) {
  board_timer_stop(&a.t); /* never started */
  board_timer_once(&a.t, 1);
  host_ms(1);
  board_timer_stop(&a.t); /* a once that ran */
  board_timer_stop(&a.t);

  board_timer_start(&a.t, 5);

  host_ms(5);
  TEST_ASSERT_EQUAL_UINT32(2, a.calls);
  TEST_ASSERT_EQUAL_UINT32(6, a.at[1]);
}

void test_timer_stop_takes_out_only_its_timer_wherever_it_is_listed(void) {
  board_timer_start(&a.t, 10);
  board_timer_start(&b.t, 10);
  board_timer_start(&c.t, 10); /* listed c, b, a */

  board_timer_stop(&b.t); /* the middle */
  host_ms(10);
  TEST_ASSERT_EQUAL_UINT32(1, a.calls);
  TEST_ASSERT_EQUAL_UINT32(0, b.calls);
  TEST_ASSERT_EQUAL_UINT32(1, c.calls);

  board_timer_stop(&a.t); /* the last */
  host_ms(10);
  TEST_ASSERT_EQUAL_UINT32(1, a.calls);
  TEST_ASSERT_EQUAL_UINT32(2, c.calls);

  board_timer_stop(&c.t); /* the first, now alone */
  board_timer_start(&b.t, 10);
  host_ms(10);
  TEST_ASSERT_EQUAL_UINT32(2, c.calls);
  TEST_ASSERT_EQUAL_UINT32(1, b.calls);
}

/* ---- callbacks that change timers ------------------------------------------------------------------------------- */

static void stop_itself_at_two(probe_t* p) {
  if (p->calls == 2) {
    board_timer_stop(&p->t);
  }
}

void test_timer_callback_that_stops_its_own_timer_is_not_called_again(void) {
  a.then = stop_itself_at_two;
  board_timer_start(&a.t, 5);

  host_ms(50);

  TEST_ASSERT_EQUAL_UINT32(2, a.calls);
}

static void start_b_once(probe_t* p) {
  (void)p;
  board_timer_once(&b.t, 3);
}

void test_timer_callback_that_starts_another_timer_starts_it_from_its_own_time(void) {
  a.then = start_b_once;
  board_timer_once(&a.t, 5);

  host_ms(20);

  TEST_ASSERT_EQUAL_UINT32(1, b.calls);
  TEST_ASSERT_EQUAL_UINT32(8, b.at[0]);
}

static void stop_b(probe_t* p) {
  (void)p;
  board_timer_stop(&b.t);
}

void test_timer_callback_that_stops_another_due_timer_keeps_it_from_running(void) {
  a.then = stop_b;
  board_timer_once(&a.t, 2);
  board_timer_once(&b.t, 4);

  host_ticks_pass(10); /* both due; a has waited longer */
  host_idle();

  TEST_ASSERT_EQUAL_STRING("a", s_order);
}

/* ---- the task ----------------------------------------------------------------------------------------------------- */

void test_timer_task_is_started_once_whatever_the_starts(void) {
  board_timer_once(&a.t, 1); /* the first start of the file may be this one: the task exists after it */
  host_idle();
  const UBaseType_t tasks = uxTaskGetNumberOfTasks();

  board_timer_start(&a.t, 5);
  board_timer_once(&b.t, 3);
  board_timer_start(&c.t, 7);
  board_timer_start(&c.t, 9);
  host_ticks_pass(20);
  host_idle();

  TEST_ASSERT_EQUAL_UINT32(tasks, uxTaskGetNumberOfTasks());
  TEST_ASSERT_EQUAL_UINT32(1, b.calls);
}

/* ---- safety timers ----------------------------------------------------------------------------------------------- */

static void block_40(probe_t* p) {
  (void)p;
  vTaskDelay(pdMS_TO_TICKS(40));  // first-ok: the callback under test blocks, in the simulated time
}

void test_a_safety_timer_runs_on_time_while_an_ordinary_callback_blocks(void) {
  a.then = block_40;
  board_timer_init_safety(&b.t, count, &b);
  board_timer_once(&a.t, 5);
  board_timer_start(&b.t, 10);

  host_ms(40);

  TEST_ASSERT_EQUAL_UINT32(1, a.calls);
  TEST_ASSERT_EQUAL_UINT32(4, b.calls);
  TEST_ASSERT_EQUAL_UINT32(10, b.at[0]);
  TEST_ASSERT_EQUAL_UINT32(40, b.at[3]);
  board_timer_stop(&b.t);
  host_ms(20);
  TEST_ASSERT_EQUAL_UINT32(4, b.calls);
}
