/**
 * @file package_core.h
 * @brief What every package may use of the core (package.h, "An interface"): errors, time, memory, the log, check sums, and the functions of C
 * that have to be the firmware's own.
 */

#pragma once

#include "board_log.h"
#include "board_mem.h"
#include "board_random.h"
#include "board_time.h"
#include "crc.h"
#include "errors.h"
#include "package.h"

/** @brief The version of this interface. */
#define PACKAGE_CORE_VERSION 1u

/**
 * @brief The rows. The second half is the C library's and the compiler's: standard signatures, functions the firmware has
 * anyway. The four of memory are those the compiler calls by itself; the maths and the reading of numbers set errno,
 * which is a task's, so they cannot be a package's own. Any other function of C without a state is linked into the
 * package. One atomic is enough: a device's ops and its timer's steps run under its lock, a block in the program's pass,
 * so only a flag shared with an ISR needs one.
 */
#define PACKAGE_CORE_ROWS(X)     \
  /* Errors */                   \
  X(err__new)                    \
  X(err_free)                    \
  X(err_drop)                    \
  X(err_report)                  \
  /* Time */                     \
  X(board_time_delay_ms)         \
  X(board_time_delay_us)         \
  X(board_time_uptime_ms)        \
  X(board_time_uptime_us)        \
  X(board_time_unix_ms)          \
  X(board_time_set)              \
  /* Memory, random numbers */   \
  X(board_mem_alloc)             \
  X(board_mem_calloc)            \
  X(board_mem_free)              \
  X(board_random_u32)            \
  /* C: memory, text */          \
  X(memcpy)                      \
  X(memmove)                     \
  X(memset)                      \
  X(memcmp)                      \
  X(snprintf)                    \
  X(strtol)                      \
  X(strtof)                      \
  /* C: a flag that an ISR clears */ \
  X(__atomic_exchange_4)         \
  /* C: maths */                 \
  X(sqrtf)                       \
  X(expf)                        \
  X(logf)                        \
  X(powf)                        \
  X(sinf)                        \
  X(cosf)                        \
  X(atan2f)                      \
  /* A look into an error, a line in the log */ \
  X(err_find)                    \
  X(err_data)                    \
  X(err_root_tag)                \
  X(board_log)                   \
  /* Check sums */               \
  X(crc32_ieee)                  \
  X(crc16_ccitt)                 \
  /* C: more maths */            \
  X(fmodf)                       \
  X(log10f)                      \
  X(tanf)                        \
  X(asinf)                       \
  X(acosf)
