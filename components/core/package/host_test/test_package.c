/**
 * @file test_package.c
 * @brief The interfaces (package.h): each is found by its module, with its rows in the order they are listed.
 */
#include "package.h"

#include "host_test.h"

int tp_function(void) {
  return 7;
}

uint32_t tp_variable = 5;

#define TP_FIRST_VERSION 3u
#define TP_FIRST_ROWS(X) X(tp_function) X(tp_variable)
PACKAGE_INTERFACE_DEFINE(TP_FIRST, 0x70, NULL)

#define TP_SECOND_VERSION 1u
#define TP_SECOND_ROWS(X) X(tp_variable)
PACKAGE_INTERFACE_DEFINE(TP_SECOND, 0x71, NULL)

void test_interface_is_found_by_its_module(void) {
  const package_interface_t* first = package_interface_of(0x70);
  const package_interface_t* second = package_interface_of(0x71);

  TEST_ASSERT_NOT_NULL(first);
  TEST_ASSERT_EQUAL_UINT8(3, first->version);
  TEST_ASSERT_EQUAL_UINT16(2, first->count);
  TEST_ASSERT_NOT_NULL(second);
  TEST_ASSERT_EQUAL_UINT16(1, second->count);
}

void test_interface_of_another_module_is_null(void) {
  TEST_ASSERT_NULL(package_interface_of(0x72));
}

void test_rows_are_the_addresses_of_functions_and_variables(void) {
  const package_interface_t* first = package_interface_of(0x70);

  TEST_ASSERT_EQUAL_PTR((const void*)(uintptr_t)tp_function, first->rows[0]);
  TEST_ASSERT_EQUAL_PTR(&tp_variable, first->rows[1]);
}
