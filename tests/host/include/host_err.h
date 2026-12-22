/**
 * @file host_err.h
 * @brief Unity assertions on a returned error: each one checks it and frees it. For the suites that build errors.
 *
 * Like those of host_assert.h, each fails with host_fail_at at the line it is written on, so HOST_EXPECT_FAIL can check
 * that it fails. A NULL error fails each of them. A failed one does not free the error.
 */
#pragma once

#include <stdint.h>

#include "errors.h"

#include "host_test.h"

/** @brief The outer node of `e` has `tag`. Frees `e`. */
#define TEST_ASSERT_ERR_IS(tag, e) host_err_is_at(__LINE__, (tag), (e))

/** @brief The outer node of `e` has `tag` and no cause. Frees `e`. */
#define TEST_ASSERT_ERR_ONLY(tag, e) host_err_only_at(__LINE__, (tag), (e))

/** @brief The root cause of `e` has `tag`. Frees `e`. */
#define TEST_ASSERT_ERR_ROOT(tag, e) host_err_root_at(__LINE__, (tag), (e))

/** @brief A node of `e`'s chain has `tag`. Frees `e`. */
#define TEST_ASSERT_ERR_HAS(tag, e) host_err_has_at(__LINE__, (tag), (e))

/** @cond */
static inline void host_err_present_at(unsigned line, uint32_t tag, err_h e) {
  if (e == NULL) {
    host_fail_at(line, "no error, expected tag 0x%08lX", (unsigned long)tag);
  }
}

static inline void host_err_tag_at(unsigned line, uint32_t tag, err_h e) {
  host_err_present_at(line, tag, e);
  if (err_tag(e) != tag) {
    host_fail_at(line, "error tag 0x%08lX, expected 0x%08lX", (unsigned long)err_tag(e), (unsigned long)tag);
  }
}

static inline void host_err_is_at(unsigned line, uint32_t tag, err_h e) {
  host_err_tag_at(line, tag, e);
  err_free(e);
}

static inline void host_err_only_at(unsigned line, uint32_t tag, err_h e) {
  host_err_tag_at(line, tag, e);
  if (err_cause(e) != NULL) {
    host_fail_at(line, "error has a cause, tag 0x%08lX, expected none", (unsigned long)err_tag(err_cause(e)));
  }
  err_free(e);
}

static inline void host_err_root_at(unsigned line, uint32_t tag, err_h e) {
  host_err_present_at(line, tag, e);
  if (err_root_tag(e) != tag) {
    host_fail_at(line, "root tag 0x%08lX, expected 0x%08lX", (unsigned long)err_root_tag(e), (unsigned long)tag);
  }
  err_free(e);
}

static inline void host_err_has_at(unsigned line, uint32_t tag, err_h e) {
  host_err_present_at(line, tag, e);
  if (err_find(e, tag) == NULL) {
    host_fail_at(line, "no tag 0x%08lX in the chain", (unsigned long)tag);
  }
  err_free(e);
}
/** @endcond */
