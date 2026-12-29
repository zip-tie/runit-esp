/**
 * @file sys_mqtt_errors.h
 * @brief Error definitions for the MQTT subsystem (MODULE_ID_MQTT).
 *
 * Client and provider error definitions declared via X-Macros for automatic
 * generation of enum tags, packed payload types, compile-time assertions,
 * duplicate ID checks, and logger metadata.
 */

#pragma once

#include "errors.h"
#include "sys_mqtt_id.h"

/**
 * @brief The MQTT subsystem's error map: one X-Macro row per error (tag, ID, severity, payload).
 * @param X Called once per row with (M, tag, ID, severity, payload).
 * @param M The map's first argument, passed through to X.
 */
#define ERR_SYS_MQTT_MAP(X, M)                                                                                        \
  X(M, ERR_MQTT_BAD_ARG,        1,  ERR_SEV_HIGH,   {}) /* NULL pointer, invalid topic, or illegal parameter */       \
  X(M, ERR_MQTT_NOT_CONNECTED,  2,  ERR_SEV_HIGH,   {}) /* operation requested while client is not CONNECTED */       \
  X(M, ERR_MQTT_CONNECT_FAIL,   3,  ERR_SEV_HIGH,   { uint8_t return_code; }) /* broker rejected CONNECT */           \
  X(M, ERR_MQTT_TIMEOUT,        4,  ERR_SEV_MEDIUM, { uint32_t timeout_ms; }) /* no answer within the Keep-Alive */   \
  X(M, ERR_MQTT_BUFFER_FULL,    5,  ERR_SEV_MEDIUM, { uint32_t needed_len; uint32_t buffer_len; })                    \
  X(M, ERR_MQTT_SUB_FAIL,       6,  ERR_SEV_MEDIUM, { uint16_t msg_id; uint8_t return_code; }) /* SUBACK 0x80 */      \
  X(M, ERR_MQTT_PROTOCOL,       7,  ERR_SEV_HIGH,   { uint8_t packet_type; }) /* malformed packet or bad length */    \
  X(M, ERR_MQTT_TRANSPORT,      8,  ERR_SEV_HIGH,   { int32_t code; }) /* send or receive failed (-errno) */          \
  X(M, ERR_MQTT_MUTEX_TIMEOUT,  9,  ERR_SEV_HIGH,   { uint32_t wait_ms; }) /* failed to acquire TX mutex */           \
  X(M, ERR_MQTT_NO_MEM,         10, ERR_SEV_HIGH,   {}) /* no memory for the mutex, the send queue or the task */     \
  X(M, ERR_MQTT_PROVIDER_FULL,  11, ERR_SEV_MEDIUM, { uint8_t count; }) /* all provider slots are taken */            \
  X(M, ERR_MQTT_TOPIC_TOO_LONG, 13, ERR_SEV_MEDIUM, { uint16_t len; uint16_t max_len; })                              \
  X(M, ERR_MQTT_BAD_TOPIC,      14, ERR_SEV_MEDIUM, {}) /* a wildcard where the topic cannot have one */              \
  X(M, ERR_MQTT_RX_TOO_LONG,    15, ERR_SEV_MEDIUM, { uint32_t len; uint32_t max_len; }) /* a packet longer than the RX buffer: reported, then skipped */ \
  X(M, ERR_MQTT_NO_CHANNEL,     16, ERR_SEV_MEDIUM, { uint8_t id; }) /* a send on a channel that is not open or publishes on no topic */

ERR_TAGS_DECLARE(MODULE_ID_MQTT, ERR_SYS_MQTT_MAP)
