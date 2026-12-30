/**
 * @file sys_log.c
 * @brief Log output and error records: the ESP_LOG hook that queues lines, the timer that sends them to LOGS, the error
 * history and the send of error records to ERRORS. The options are read and written as one atomic word.
 */
#include "sys_log.h"

#include <string.h>

#include "board_timer.h"
#include "data_matrix.h"
#include "err_log.h"
#include "err_record.h"
#include "errors_id.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/ringbuf.h"
#include "freertos/task.h"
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

/** @brief The module's state: the options, the console hook and the history cursor. */
static struct {
  portMUX_TYPE lock;  // protects s_history, history_next and history_count
  union {
    sys_log_cfg_t cfg;
    uint32_t cfg_word;  // the three options at once: read and written with atomics only, every log line reads them
  };
  vprintf_like_t console;  // what ESP_LOG wrote to before the hook
  uint32_t history_next;
  uint32_t history_count;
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

/** @brief A queued line, as its task wrote it: room for a whole frame, so that the timer makes the frame in place. */
typedef struct {
  TaskHandle_t task;              /**< Who wrote it: a line in two parts is joined by it */
  uint32_t len;                   /**< The text's length, after the CMD_HEAD bytes of room for the header */
  uint8_t packet[CMD_FRAME_MAX];  /**< The header's room, then the text */
} line_t;

_Static_assert(CONFIG_SYS_LOG_QUEUE_BYTES >= 3u * sizeof(line_t), "the queue holds no two lines");

/**
 * @brief The lines on their way to LOGS. A task formats its line here, in PSRAM, and the timers' task sends it: a log
 * line takes no buffer and no send on the stack of the task that writes it.
 */
U_RINGBUFFER_PSRAM_DEFINE(log_lines, CONFIG_SYS_LOG_QUEUE_BYTES, RINGBUF_TYPE_NOSPLIT);

/** @brief The start of a line written with no end, put before the rest its task writes next. The timers' task's own. */
static struct {
  TaskHandle_t task;  /**< Whose line it starts, NULL: none is kept */
  uint32_t len;
  char text[PART_MAX];
} s_part;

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
 * @param[in] head  The record
 * @param[in] body  Empty: what comes in is in one part
 */
static void errors_in(data_matrix_port_t* self, data_matrix_port_id_t from, cmd_send_flag_e flags, cmd_in_t head,
                      cmd_in_t body) {
  data_matrix_send_except(self, from, flags, head, body);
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
  data_matrix_send(port, (uint8_t)(CMD_SEND_NOWAIT | urgent), (cmd_in_t){packet, CMD_HEAD + len}, (cmd_in_t){0});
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
 * @param[in]     task Who wrote the line
 * @param[in,out] line The line as written, with room for CMD_DATA_MAX bytes; it is rewritten when joined
 * @param[in]     len  Its length, not 0
 * @return The line's length to send now, 0 when it was kept
 */
static size_t join_part(TaskHandle_t task, char* line, size_t len) {
  if (line[len - 1u] != '\n' && len < PART_MAX) {
    memcpy(s_part.text, line, len);
    s_part.len = (uint32_t)len;
    s_part.task = task;
    return 0;
  }
  if (s_part.task == task) {
    if (s_part.len + len < CMD_DATA_MAX) {
      memmove(&line[s_part.len], line, len);
      memcpy(line, s_part.text, s_part.len);
      len += s_part.len;
    }
    s_part.task = NULL;
  }
  return len;
}

static void send_line(void* ctx);

/** @brief Sends the queued lines, one a call: started by every line, and by itself until none is left. */
static board_timer_t s_send = BOARD_TIMER(send_line, NULL);

/**
 * @brief Sends the oldest queued line out of LOGS. One a call, so that a flood of lines lets the other timers run.
 * @param[in] ctx Unused
 */
static void send_line(void* ctx) {
  (void)ctx;
  size_t size = 0;
  line_t* item = xRingbufferReceive(log_lines, &size, NO_WAIT);
  if (item == NULL) {
    return;
  }
  char* line = (char*)item->packet + CMD_HEAD;
  const size_t len = item->len > 0 ? clean_line(line, join_part(item->task, line, item->len)) : 0;
  if (len > 0) {
    push(&s_logs, 0, item->packet, (uint32_t)len);
  }
  vRingbufferReturnItem(log_lines, item);
  board_timer_once(&s_send, 0);
}

/**
 * @brief The ESP_LOG hook: writes the line to the console when mirror_serial is set, and queues it for LOGS when the
 * scheduler runs, outside an ISR and a send of this task, and LOGS is linked. A line the queue has no room for is lost.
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
  void* room = NULL;
  if (xTaskGetSchedulerState() == taskSCHEDULER_RUNNING && !xPortInIsrContext() && !s_sending &&
      data_matrix_linked(&s_logs) && xRingbufferSendAcquire(log_lines, &room, sizeof(line_t), NO_WAIT) == pdTRUE) {
    line_t* item = room;
    const int n = vsnprintf((char*)item->packet + CMD_HEAD, CMD_DATA_MAX, fmt, copy);
    item->task = xTaskGetCurrentTaskHandle();
    item->len = n <= 0 ? 0u : (uint32_t)n < CMD_DATA_MAX ? (uint32_t)n : CMD_DATA_MAX - 1u;
    (void)xRingbufferSendComplete(log_lines, item);
    board_timer_once(&s_send, 0);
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
