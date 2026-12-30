

/**
 * @file err_log.c
 * @brief A chain as log lines (err_log.h): one line per node, at the chain's level. A line is one ESP_LOG call and
 * only a node's payload is made into text here: any task may report an error, so what this takes is on every task's
 * stack.
 */

#include "err_log.h"

#include <stdio.h>
#include <string.h>
#include "err_internal.h"
#include "esp_err.h"
#include "esp_log.h"
#include "kconfig/errors.h"

#define TAG __FILE_NAME__

/** @brief Room for a node's payload as text: " data:" and " xx" per byte, or an ESP-IDF code, " (0x12345678)". */
#define PAYLOAD_TEXT_MAX (sizeof(" data:") + 3u * ERR_DATA_MAX)
_Static_assert(PAYLOAD_TEXT_MAX >= sizeof(" (0x12345678)"), "no room for an ESP-IDF code");

/**
 * @brief The call site at the end of a line, " @ file:line func()", or nothing for a node without one: its strings are
 * empty then, and "%.0lu" writes nothing for 0.
 */
#if CONFIG_ERRORS_INFO
#define SITE_FORMAT "%s%s%s%.0lu%s%s%s"
#define SITE_ARGS(at)                                                                                      \
  , (at) != NULL ? " @ " : "", (at) != NULL ? (at)->file : "", (at) != NULL ? ":" : "",                    \
      (at) != NULL ? (unsigned long)(at)->line : 0ul, (at) != NULL ? " " : "", (at) != NULL ? (at)->func : "", \
      (at) != NULL ? "()" : ""
#else
#define SITE_FORMAT ""
#define SITE_ARGS(at)
#endif

/** @brief Whether the chain lines are printed; set by err_log_enable, on at boot. */
static volatile bool s_enabled = true;

/** @brief The names of err_sev_e, by value. */
static const char* const k_sev_names[] = {"NONE", "LOW", "MEDIUM", "HIGH", "CRITICAL"};

/**
 * @brief The name of a severity.
 * @param sev The severity, err_sev_e.
 * @return Its name from k_sev_names, "?" past the known ones.
 */
static const char* sev_name(err_sev_e sev) {
  return sev < sizeof(k_sev_names) / sizeof(k_sev_names[0]) ? k_sev_names[sev] : "?";
}

/**
 * @brief A node's payload as text: an ESP-IDF code in hex, anything else as " data: xx xx".
 * @param[out] text PAYLOAD_TEXT_MAX bytes; empty for a node with no payload or of an unknown tag.
 * @param      e    The node.
 * @param      info Its tag, or NULL.
 */
static void payload_text(char* text, err_h e, const err_tag_info_t* info) {
  static const char k_hex[] = "0123456789abcdef";
  text[0] = '\0';
  if (e->tag == ERR_ESP_ERR) {
    snprintf(text, PAYLOAD_TEXT_MAX, " (0x%x)", (unsigned)ERR_DATA(e, ERR_ESP_ERR)->code);
  } else if (info != NULL && info->size > 0) {
    char* at = text + strlen(strcpy(text, " data:"));
    for (uint8_t i = 0; i < info->size; i++) {
      *at++ = ' ';
      *at++ = k_hex[e->data[i] >> 4];
      *at++ = k_hex[e->data[i] & 0x0Fu];
    }
    *at = '\0';
  }
}

/**
 * @brief Logs one node as one line: [index] NAME (MODULE.code) SEV, the payload, the call site.
 * @param level The chain's level.
 * @param index The node's place in the chain, from 0.
 * @param e     The node, not NULL.
 */
static void log_node(esp_log_level_t level, uint32_t index, err_h e) {
  const err_tag_info_t* info = err_tag_info(e->tag);
  if (info == NULL) {
    ESP_LOG_LEVEL(level, TAG, "[%lu] unknown tag 0x%08lx" SITE_FORMAT, (unsigned long)index,
                  (unsigned long)e->tag SITE_ARGS(e->info));
    return;
  }
  char payload[PAYLOAD_TEXT_MAX];
  payload_text(payload, e, info);
  const bool esp = e->tag == ERR_ESP_ERR;
  ESP_LOG_LEVEL(level, TAG, "[%lu] %s (%s.%u) %s%s%s%s" SITE_FORMAT, (unsigned long)index, info->name,
                err_module(ERR_MODULE(e->tag))->name, (unsigned)ERR_CODE(e->tag), sev_name(info->sev), esp ? " " : "",
                esp ? esp_err_to_name(ERR_DATA(e, ERR_ESP_ERR)->code) : "", payload SITE_ARGS(e->info));
}

void err_log(err_h chain) {
  err_log_ctx(chain, NULL);
}

void err_log_enable(bool on) {
  s_enabled = on;
}

void err_log_ctx(err_h chain, const char* context) {
  if (chain == NULL || !s_enabled) {
    return;
  }

  err_sev_e sev = err_chain_sev(chain);
  esp_log_level_t level = sev >= ERR_SEV_HIGH ? ESP_LOG_ERROR : sev == ERR_SEV_MEDIUM ? ESP_LOG_WARN : ESP_LOG_INFO;
  if (context != NULL) {
    ESP_LOG_LEVEL(level, TAG, "%s", context);
  }

  uint32_t index = 0;
  uint32_t left = ERR_CHAIN_MAX;
  err_h e = chain;
  for (; e != NULL && left > 0; e = e->next, left--) {
    log_node(level, index++, e);
  }
  if (e != NULL) {
    ESP_LOG_LEVEL(level, TAG, "chain longer than the pool - corrupted (cycle?), stopped");
  }
}
