/**
 * @file test_critical_guard.c
 * @brief U_CRITICAL_GUARD: the section is held to the end of its block and left on every way out.
 */
#include "host_test.h"
#include "utils.h"

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;

/** @brief A wait fails the test while a section is held: how these tests see one. */
static void assert_held(void) {
  HOST_EXPECT_FAIL("waits inside a critical section", (void)ulTaskNotifyTake(pdTRUE, 1));
}

/** @brief Leaving a section nobody holds fails the test: how these tests see that the guard left it. */
static void assert_left(void) {
  HOST_EXPECT_FAIL("not held", portEXIT_CRITICAL(&s_mux));
}

static int value_read_in_the_section(void) {
  assert_held();
  return 7;
}

static int return_from_a_section(void) {
  U_CRITICAL_GUARD(&s_mux);
  return value_read_in_the_section();
}

void test_critical_guard_holds_the_section_to_the_end_of_its_block(void) {
  {
    U_CRITICAL_GUARD(&s_mux);
    assert_held();
  }

  assert_left();
}

void test_critical_guard_leaves_on_return_after_the_value_is_made(void) {
  const int value = return_from_a_section();

  TEST_ASSERT_EQUAL_INT(7, value);
  assert_left();
}

void test_critical_guard_leaves_on_break(void) {
  int turns = 0;

  for (;;) {
    U_CRITICAL_GUARD(&s_mux);
    turns++;
    break;
  }

  TEST_ASSERT_EQUAL_INT(1, turns);
  assert_left();
}
