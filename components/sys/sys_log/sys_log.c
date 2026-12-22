/**
 * @file sys_log.c
 * @brief Log output and error records: the ESP_LOG hook that sends lines to LOGS, the error history and the send of
 * error records to ERRORS. The options are read and written as one atomic word.
 */
#include "sys_log.h"

#include <string.h>

#include "data_matrix.h"
#include "err_log.h"
#include "err_record.h"
#include "errors_id.h"
#include "esp_log.h"
#include "kconfig/sys_log.h"
#include "sdkconfig.h"
#include "sys_log_router.h"
#include "utils.h"

#define ANSI_ESC  '\x1b'
#define LEVEL_MAX CONFIG_LOG_MAXIMUM_LEVEL
#define PART_MAX  32u  // the longest start of a line kept for its rest (the Wi-Fi driver's "I (t) wifi:")

_Static_assert(sizeof(sys_log_cfg_t) <= sizeof(uint32_t), "the options must fit the word they are swapped as");
_Static_assert(CONFIG_LOG_DEFAULT_LEVEL <= LEVEL_MAX, "the default log level is above the compile-time ceiling");
_Static_assert(ERR_RECORD_MAX <= CMD_DATA_MAX, "an error record must fit a frame");

/** @brief The module's state: the options, the console hook, the history cursor and a line part in progress. */
static struct {
  portMUX_TYPE lock;  // protects s_history, history_next, history_count and part
  union {
    sys_log_cfg_t cfg;
    uint32_t cfg_word;  // the three options at once: read and written with atomics only, every log line reads them
  };
  vprintf_like_t console;  // what ESP_LOG wrote to before the hook
  uint32_t history_next;
  uint32_t history_count;
  struct {
    TaskHandle_t task;  // whose line it starts
    uint8_t len;
    char text[PART_MAX];
  } part;  // the start of a line written with no end, put before the rest its task writes next; under lock
} s_log = {
    .lock = portMUX_INITIALIZER_UNLOCKED,
    .cfg = {.level = CONFIG_LOG_DEFAULT_LEVEL, .mirror_serial = 0, .trace_errors = 1},
};

/**
 * @brief The last error records, the oldest overwritten; under s_log.lock. Kept apart from s_log, whose lock and
 * initialized options stay in internal RAM, so that the records go to PSRAM.
 */
static struct {
  uint8_t bytes[ERR_RECORD_MAX];
  uint8_t len;
} s_history[CONFIG_SYS_LOG_ERRORS_KEPT] U_PSRAM_BSS;

/**
 * @brief Removes ANSI colour sequences (ESC [ ... letter) and trailing CR/LF in place.
 * @param[in,out] s   The line
 * @param[in]     len Its length
 * @return The length of the cleaned line
 */
static size_t clean_line(char* s, size_t len) {
  size_t out = 0;
  for (size_t i = 0; i < len; i++) {
    if (s[i] == ANSI_ESC) {
      while (i < len && !((s[i] >= 'A' && s[i] <= 'Z') || (s[i] >= 'a' && s[i] <= 'z'))) {
        i++;
      }
      continue;  // skips the final letter too
    }
    s[out++] = s[i];
  }
  while (out > 0 && (s[out - 1] == '\n' || s[out - 1] == '\r')) {
    out--;
  }
  return out;
}

/* ----------------------------------------------------------------------------
 * The ports: the log lines out (LOGS), the error records out and in (ERRORS)
 * ------------------------------------------------------------------------- */

/** @brief Set while this task sends a line or a record: what it logs or reports meanwhile is dropped. */
static __thread bool s_sending;  // this task is sending a line or a record: what it logs or reports meanwhile is dropped

/**
 * @brief Another board's record: passed on to every port linked from ERRORS but the one it came from.
 * @param[in] self  The port it arrived on (ERRORS)
 * @param[in] from  The port it came from
 * @param[in] flags The packet's flags
 * @param[in] data  The record
 * @param[in] len   Its length
 */
static void errors_in(data_matrix_port_t* self, data_matrix_port_id_t from, uint8_t flags, const uint8_t* data,
                      uint32_t len) {
  data_matrix_send_except(self, from, flags, data, len);
}

/** @brief The LOGS port: the log lines as text, out only. */
static data_matrix_port_t s_logs = {.id = DATA_MATRIX_PORT(DATA_MATRIX_PORT_MODULE, MODULE_ID_LOG)};
/** @brief The ERRORS port: this board's records out (urgent), other boards' in (errors_in). */
static data_matrix_port_t s_errors = {.id = DATA_MATRIX_PORT(DATA_MATRIX_PORT_MODULE, MODULE_ID_ERRORS),
                                      .in = errors_in};

/**
 * @brief Sends `packet` without waiting: its data is already written after the CMD_HEAD bytes of room for the header,
 * which gets [hdr PUSH, key]. A full port drops it: waiting or reporting it would loop.
 * @param[in]     port   The port to send to
 * @param[in]     urgent The urgency flag: CMD_SEND_URGENT, or 0
 * @param[in,out] packet The frame: header room, then the data
 * @param[in]     len    The data's length
 */
static void push(data_matrix_port_t* port, uint8_t urgent, uint8_t* packet, uint32_t len) {
  cmd_push_head(packet, (uint8_t)port->id, urgent);
  s_sending = true;
  data_matrix_send(port, (uint8_t)(CMD_SEND_NOWAIT | urgent), packet, CMD_HEAD + len);
  s_sending = false;
}

/**
 * @brief Reads the options in force with one atomic word load.
 * @return A copy of the options
 */
static sys_log_cfg_t read_cfg(void) {
  const union {
    uint32_t word;
    sys_log_cfg_t cfg;
  } now = {.word = __atomic_load_n(&s_log.cfg_word, __ATOMIC_RELAXED)};
  return now.cfg;
}

/**
 * @brief Joins a line written in parts: a start with no end (the Wi-Fi driver writes "I (t) wifi:", then the message)
 * is kept, and the rest the same task writes next comes after it, so the line goes out whole.
 * @param[in,out] line The line as written; it is rewritten when joined
 * @param[in]     len  Its length
 * @return The line's length to send now, 0 when it was kept
 */
static size_t join_part(char* line, size_t len) {
  const TaskHandle_t me = xTaskGetCurrentTaskHandle();
  const bool start = line[len - 1u] != '\n' && len < PART_MAX;
  U_CRITICAL_GUARD(&s_log.lock);
  if (start) {
    memcpy(s_log.part.text, line, len);
    s_log.part.len = (uint8_t)len;
    s_log.part.task = me;
    len = 0;
  } else if (s_log.part.task == me) {
    if (s_log.part.len + len < CMD_DATA_MAX) {
      memmove(&line[s_log.part.len], line, len);
      memcpy(line, s_log.part.text, s_log.part.len);
      len += s_log.part.len;
    }
    s_log.part.task = NULL;
  }
  return len;
}

/**
 * @brief The ESP_LOG hook: writes the line to the console when mirror_serial is set, and sends it to LOGS when the
 * scheduler runs, outside an ISR and a send of this task, and LOGS is linked.
 * @param[in] fmt  The printf format of the line
 * @param[in] args The format's arguments
 * @return What the console wrote, or 0 without a console
 */
static int log_vprintf(const char* fmt, va_list args) {
  const sys_log_cfg_t cfg = read_cfg();
  va_list copy;
  va_copy(copy, args);
  const int ret = (cfg.mirror_serial && s_log.console != NULL) ? s_log.console(fmt, args) : 0;

  // Only from tasks, after the scheduler runs, not a line made while this task sends one (push), and only when LOGS is
  // linked: an unlinked port would drop it, so it is not even formatted.
  if (xTaskGetSchedulerState() == taskSCHEDULER_RUNNING && !xPortInIsrContext() && !s_sending &&
      data_matrix_linked(&s_logs)) {
    uint8_t packet[CMD_FRAME_MAX];  // the header, then the line: one frame
    char* line = (char*)packet + CMD_HEAD;
    const int n = vsnprintf(line, CMD_DATA_MAX, fmt, copy);
    if (n > 0) {
      const size_t len = clean_line(line, join_part(line, (size_t)n < CMD_DATA_MAX ? (size_t)n : CMD_DATA_MAX - 1u));
      if (len > 0) {
        push(&s_logs, 0, packet, (uint32_t)len);
      }
    }
  }
  va_end(copy);
  return ret;
}

/**
 * @brief Applies the options: the error-chain trace and the ESP_LOG level of every tag.
 * @param[in] cfg The options
 */
static void apply(const sys_log_cfg_t* cfg) {
  err_log_enable(cfg->trace_errors != 0);
  esp_log_level_set("*", (esp_log_level_t)cfg->level);
}

err_h sys_log_init(void) {
  ERR_TRY(data_matrix_register(&s_logs));
  ERR_TRY(data_matrix_register(&s_errors));
  s_log.console = esp_log_set_vprintf(log_vprintf);
  const sys_log_cfg_t cfg = read_cfg();
  apply(&cfg);
  return NULL;
}

err_h sys_log_set(const sys_log_cfg_t* cfg) {
  ERR_CHECK(cfg != NULL, ERR_BAD_ARG);
  ERR_CHECK_RANGE(cfg->level, 0, LEVEL_MAX);
  ERR_CHECK(cfg->mirror_serial <= 1 && cfg->trace_errors <= 1, ERR_BAD_ARG);
  union {
    uint32_t word;
    sys_log_cfg_t cfg;
  } next = {.word = 0};
  next.cfg = *cfg;
  __atomic_store_n(&s_log.cfg_word, next.word, __ATOMIC_RELAXED);
  apply(cfg);
  return NULL;
}

void sys_log_get(sys_log_cfg_t* out) {
  *out = read_cfg();
}

void sys_log_report(err_h chain, const cmd_req_t* cmd) {
  uint8_t packet[CMD_HEAD + ERR_RECORD_MAX];  // the header, then the record: one frame
  uint8_t* record = packet + CMD_HEAD;
  const uint32_t len = err_record_cmd(cmd, chain, record, ERR_RECORD_MAX);
  if (len == 0) {
    return;
  }
  {
    U_CRITICAL_GUARD(&s_log.lock);
    memcpy(s_history[s_log.history_next].bytes, record, len);
    s_history[s_log.history_next].len = (uint8_t)len;
    s_log.history_next = (s_log.history_next + 1u) % CONFIG_SYS_LOG_ERRORS_KEPT;
    if (s_log.history_count < CONFIG_SYS_LOG_ERRORS_KEPT) {
      s_log.history_count++;
    }
  }
  if (!s_sending) {
    push(&s_errors, CMD_SEND_URGENT, packet, len);
  }
}

uint32_t sys_log_error_get(uint32_t index, uint8_t* out, uint32_t* total) {
  uint32_t len = 0;
  U_CRITICAL_GUARD(&s_log.lock);
  *total = s_log.history_count;
  if (index < s_log.history_count) {
    const uint32_t n = CONFIG_SYS_LOG_ERRORS_KEPT;
    const uint32_t at = (s_log.history_next + n - s_log.history_count + index) % n;  // index 0 = oldest
    len = s_history[at].len;
    memcpy(out, s_history[at].bytes, len);
  }
  return len;
}
