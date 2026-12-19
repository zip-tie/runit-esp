/**
 * @file data_matrix_setup.c
 * @brief Board connectivity wiring (runit.md "The board's data"): creates the system providers, attaches the
 * built-in sessions and links their sub-ports, raw streams and BLE/MQTT topics.
 */

#include "runit_connectivity.h"

#include <stdio.h>

#include "errors_esp.h"
#include "errors_id.h"
#include "esp_mac.h"
#include "kconfig/sys_mqtt.h"
#include "kconfig/sys_session.h"
#include "kconfig/sys_system.h"
#include "kconfig/sys_wifi.h"
#include "provider_ble.h"
#include "provider_console.h"
#include "provider_mqtt.h"
#include "router_id.h"
#include "runit_ids.h"
#include "sys_ble.h"
#include "sys_data_provider.h"
#include "sys_device_remote_id.h"
#include "sys_event_id.h"
#include "sys_log_id.h"
#include "sys_mqtt_link.h"
#include "sys_session.h"
#include "sys_session_events.h"
#include "sys_watch_id.h"
#include "sys_wifi.h"
#include "vm_id.h"
#include "utils.h"

/** @brief Console provider config: non-blocking receive into the session. */
static const provider_console_cfg_t k_console = {.rx_flags = CMD_SEND_NOWAIT};
/** @brief BLE session provider config; its characteristic lives in the runIT service created below. */
static const provider_ble_cfg_t k_ble = {
    .svc = RUNIT_BLE_SERVICE, .chr = RUNIT_BLE_SESSION, .flags = PROVIDER_BLE_FRAMED,
    .rx_flags = CMD_SEND_NOWAIT, .name = "runit"};
/** @brief BLE bridge provider config: framed link through this board to another board, no session at boot (runit.md "The bridge"). */
static const provider_ble_cfg_t k_ble_bridge = {
    .svc = RUNIT_BLE_SERVICE, .chr = RUNIT_BLE_BRIDGE, .flags = PROVIDER_BLE_FRAMED,
    .rx_flags = CMD_SEND_NOWAIT, .name = "bridge"};
/** @brief BLE raw logs characteristic config. */
static const provider_ble_cfg_t k_ble_logs = {
    .svc = RUNIT_BLE_SERVICE, .chr = RUNIT_BLE_LOGS, .name = "logs"};
/** @brief BLE raw telemetry characteristic config. */
static const provider_ble_cfg_t k_ble_telemetry = {
    .svc = RUNIT_BLE_SERVICE, .chr = RUNIT_BLE_TELEMETRY, .name = "telemetry"};
/** @brief MQTT session provider config; topics hold the board's MAC, filled at boot by mqtt_topics(). */
static provider_mqtt_cfg_t k_mqtt = {.flags = PROVIDER_MQTT_FRAMED, .rx_flags = CMD_SEND_NOWAIT};
/** @brief MQTT bridge provider config; topics filled at boot by mqtt_topics(). */
static provider_mqtt_cfg_t k_mqtt_bridge = {.flags = PROVIDER_MQTT_FRAMED, .rx_flags = CMD_SEND_NOWAIT};
/** @brief MQTT raw logs provider config; publish topic filled at boot by mqtt_topics(). */
static provider_mqtt_cfg_t k_mqtt_logs = {.flags = 0u, .rx_flags = 0u};
/** @brief MQTT raw telemetry provider config; publish topic filled at boot by mqtt_topics(). */
static provider_mqtt_cfg_t k_mqtt_telemetry = {.flags = 0u, .rx_flags = 0u};

/** @brief A provider of the board's own: its id, its type and the driver's CREATE config. */
typedef struct {
  uint8_t id;        /**< RUNIT_PROVIDER_* */
  uint8_t type;      /**< sys_data_provider_type_e */
  const void* cfg;   /**< Driver CREATE config */
  uint8_t cfg_len;   /**< Size of cfg in bytes */
} provider_row_t;

/** @brief Table of the board's built-in system providers created at boot. */
static const provider_row_t k_providers[] = {
    {RUNIT_PROVIDER_CONSOLE, SYS_DATA_PROVIDER_TYPE_CONSOLE, &k_console, sizeof(k_console)},
    {RUNIT_PROVIDER_BLE, SYS_DATA_PROVIDER_TYPE_BLE, &k_ble, sizeof(k_ble)},
    {RUNIT_PROVIDER_BLE_LOGS, SYS_DATA_PROVIDER_TYPE_BLE, &k_ble_logs, sizeof(k_ble_logs)},
    {RUNIT_PROVIDER_BLE_TELEMETRY, SYS_DATA_PROVIDER_TYPE_BLE, &k_ble_telemetry, sizeof(k_ble_telemetry)},
    {RUNIT_PROVIDER_BLE_BRIDGE, SYS_DATA_PROVIDER_TYPE_BLE, &k_ble_bridge, sizeof(k_ble_bridge)},
    {RUNIT_PROVIDER_MQTT, SYS_DATA_PROVIDER_TYPE_MQTT, &k_mqtt, sizeof(k_mqtt)},
    {RUNIT_PROVIDER_MQTT_LOGS, SYS_DATA_PROVIDER_TYPE_MQTT, &k_mqtt_logs, sizeof(k_mqtt_logs)},
    {RUNIT_PROVIDER_MQTT_TELEMETRY, SYS_DATA_PROVIDER_TYPE_MQTT, &k_mqtt_telemetry, sizeof(k_mqtt_telemetry)},
    {RUNIT_PROVIDER_MQTT_BRIDGE, SYS_DATA_PROVIDER_TYPE_MQTT, &k_mqtt_bridge, sizeof(k_mqtt_bridge)},
};

/** @brief Sub-port link direction bits: IN connects sub-port to module; OUT connects module to sub-port. */
#define IN  1u
#define OUT 2u

/** @brief A sub-port of a session and the directions in which it links to its module port. */
typedef struct {
  uint8_t module;  /**< MODULE_ID_* */
  uint8_t ways;    /**< Bitmask of IN and OUT */
} sub_row_t;

/**
 * @brief Sub-ports for the BLE and MQTT app sessions: commands, errors, events and remote-device frames; logs and
 * telemetry use their own raw outputs. REMOTE is IN only (answers route back by name); VM is OUT only (telemetry).
 */
static const sub_row_t k_ble_subs[] = {
    {MODULE_ID_ROUTER, IN}, {MODULE_ID_ERRORS, IN | OUT}, {MODULE_ID_SYS_EVENT, IN | OUT}, {MODULE_ID_REMOTE, IN},
    {MODULE_ID_VM, OUT}};

/** @brief Sub-ports for the console session: everything, including logs, watch entries and remote-device frames. */
static const sub_row_t k_console_subs[] = {
    {MODULE_ID_ROUTER, IN},      {MODULE_ID_ERRORS, IN | OUT}, {MODULE_ID_SYS_EVENT, IN | OUT},
    {MODULE_ID_WATCH, IN | OUT}, {MODULE_ID_LOG, OUT},         {MODULE_ID_REMOTE, IN},
    {MODULE_ID_VM, OUT}};

/**
 * @brief Sub-port template for a slave board's session (made at runtime by ATTACH with SYS_SESSION_SLAVE): slave
 * errors, events, watches and VM telemetry flow in toward the master/app.
 */
static const sys_session_sub_t k_slave_subs[] = {
    {MODULE_ID_ROUTER, SYS_SESSION_IN}, {MODULE_ID_ERRORS, SYS_SESSION_IN}, {MODULE_ID_SYS_EVENT, SYS_SESSION_IN},
    {MODULE_ID_WATCH, SYS_SESSION_IN},  {MODULE_ID_REMOTE, SYS_SESSION_IN}, {MODULE_ID_VM, SYS_SESSION_IN}};

/**
 * @brief Sub-port template for a master board's session (made at runtime by ATTACH with SYS_SESSION_MASTER): local
 * errors, events, watches and VM telemetry flow out to the master.
 */
static const sys_session_sub_t k_master_subs[] = {
    {MODULE_ID_ROUTER, SYS_SESSION_IN},  {MODULE_ID_ERRORS, SYS_SESSION_OUT}, {MODULE_ID_SYS_EVENT, SYS_SESSION_OUT},
    {MODULE_ID_WATCH, SYS_SESSION_OUT},  {MODULE_ID_REMOTE, SYS_SESSION_IN},  {MODULE_ID_VM, SYS_SESSION_OUT}};

/**
 * @brief A session of the board's own and its dead-man: the default (a safety one when there is a time), or, on BLE
 * with no default, BLE_SILENCE_MS with no safety, only to notice when the app is gone (runit.md "The app's BLE link").
 */
typedef struct {
  uint8_t provider;      /**< RUNIT_PROVIDER_* */
  const sub_row_t* subs; /**< Sub-port link table */
  uint8_t count;         /**< Number of entries in subs */
  uint16_t deadman_ms;   /**< Dead-man timeout in ms (0 disables) */
  uint8_t flags;         /**< SYS_SESSION_* flags */
} session_row_t;

/** @brief Default dead-man timeout and safety flags for built-in sessions. */
#define BLE_SILENCE_MS 5000u  /**< The app pings at a third of it (sys_session.md "The dead-man") */
#define DEADMAN_MS     CONFIG_SYS_SYSTEM_DEADMAN_DEFAULT_MS
#define DEADMAN_FLAGS  (DEADMAN_MS > 0 ? SYS_SESSION_SAFETY : 0u)
#define BLE_DEADMAN_MS (DEADMAN_MS > 0 ? DEADMAN_MS : BLE_SILENCE_MS)

/** @brief Built-in sessions attached at boot. */
static const session_row_t k_sessions[] = {
    {RUNIT_PROVIDER_CONSOLE, k_console_subs, ARRAY_LEN(k_console_subs), DEADMAN_MS,     DEADMAN_FLAGS},
    {RUNIT_PROVIDER_BLE,     k_ble_subs,     ARRAY_LEN(k_ble_subs),     BLE_DEADMAN_MS, DEADMAN_FLAGS},
    {RUNIT_PROVIDER_MQTT,    k_ble_subs,     ARRAY_LEN(k_ble_subs),     BLE_DEADMAN_MS, DEADMAN_FLAGS},
};

/** @brief Data-matrix port ID for a module. */
#define MODULE_PORT(module) DATA_MATRIX_PORT(DATA_MATRIX_PORT_MODULE, (module))

/**
 * @brief Connects two data-matrix ports with default link settings.
 * @param[in] from Source port ID.
 * @param[in] to   Destination port ID.
 * @return NULL on success, or data_matrix_connect() error.
 */
static err_h connect(data_matrix_port_id_t from, data_matrix_port_id_t to) {
  return data_matrix_connect(&(data_matrix_link_t){.from = from, .to = to});
}

/**
 * @brief Attaches one of the board's own sessions with its sub-ports and links each in its configured directions.
 * @param[in] row Session descriptor row.
 * @return NULL on success, or the attach/connect error.
 */
static err_h attach(const session_row_t* row) {
  uint8_t modules[CONFIG_SYS_SESSION_PORTS];
  for (uint32_t m = 0; m < row->count; m++) {
    modules[m] = row->subs[m].module;
  }
  ERR_TRY(sys_session_attach(row->provider, row->deadman_ms, row->flags, modules, row->count));
  for (uint32_t m = 0; m < row->count; m++) {
    const data_matrix_port_id_t sub = SYS_SESSION_PORT(row->provider, row->subs[m].module);
    const data_matrix_port_id_t module = MODULE_PORT(row->subs[m].module);
    if (row->subs[m].ways & IN) {
      ERR_TRY(connect(sub, module));
    }
    if (row->subs[m].ways & OUT) {
      ERR_TRY(connect(module, sub));
    }
  }
  return NULL;
}

/**
 * @brief Queued event handler for SESSION_EV_LEFT / SESSION_EV_GONE: drops the BLE link when the app disconnects or
 * goes silent, so the board resumes advertising immediately. Queued so BYE's reply leaves first.
 * @param[in] event Session event.
 * @param[in] ctx   Unused.
 * @return NULL.
 */
static err_h on_app_gone(const sys_event_t* event, void* ctx) {
  (void)ctx;
  const bool left = event->key.tag == SESSION_EV_LEFT;
  const uint8_t provider =
      left ? SYS_EVENT_DATA(event, SESSION_EV_LEFT)->provider : SYS_EVENT_DATA(event, SESSION_EV_GONE)->provider;
  if (provider == RUNIT_PROVIDER_BLE && (left || SYS_EVENT_DATA(event, SESSION_EV_GONE)->silent != 0u)) {
    sys_ble_disconnect();
  }
  return NULL;
}

/**
 * @brief Formats the board's MQTT topics using its Bluetooth MAC address.
 * @return NULL on success, or ERR_ESP_ERR if reading the MAC fails.
 */
static err_h mqtt_topics(void) {
  uint8_t mac[6];
  ERR_TRY_ESP(esp_read_mac(mac, ESP_MAC_BT));
  char text[13];
  snprintf(text, sizeof(text), "%02x%02x%02x%02x%02x%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  snprintf(k_mqtt.pub_topic.topic, sizeof(k_mqtt.pub_topic.topic), RUNIT_MQTT_TOPIC_SESSION, text);
  snprintf(k_mqtt.sub_topic.topic, sizeof(k_mqtt.sub_topic.topic), RUNIT_MQTT_TOPIC_SESSION, text);
  snprintf(k_mqtt_bridge.pub_topic.topic, sizeof(k_mqtt_bridge.pub_topic.topic), RUNIT_MQTT_TOPIC_BRIDGE, text);
  snprintf(k_mqtt_bridge.sub_topic.topic, sizeof(k_mqtt_bridge.sub_topic.topic), RUNIT_MQTT_TOPIC_BRIDGE, text);
  snprintf(k_mqtt_logs.pub_topic.topic, sizeof(k_mqtt_logs.pub_topic.topic), RUNIT_MQTT_TOPIC_LOGS, text);
  snprintf(k_mqtt_telemetry.pub_topic.topic, sizeof(k_mqtt_telemetry.pub_topic.topic), RUNIT_MQTT_TOPIC_TELEMETRY,
           text);
  return NULL;
}

// The board's data (RUNIT.MD "The board's data"): the providers, the sessions and their links, then BLE, once its
// characteristics are in the table. The modules' ports are registered by their modules before (runit.c).
err_h runit_data_matrix_setup(void) {
  ERR_TRY(sys_session_set_boards(k_slave_subs, ARRAY_LEN(k_slave_subs), k_master_subs, ARRAY_LEN(k_master_subs)));
  if (CONFIG_SYS_WIFI_DEFAULT_SSID[0] != '\0') {  // a built-in network, joined at boot
    ERR_TRY(sys_wifi_configure(CONFIG_SYS_WIFI_DEFAULT_SSID, CONFIG_SYS_WIFI_DEFAULT_PASSWORD));
    ERR_TRY(sys_wifi_connect());
  }
  ERR_TRY(mqtt_topics());
  ERR_TRY(sys_mqtt_link_init(CONFIG_SYS_MQTT_DEFAULT_BROKER_HOST, CONFIG_SYS_MQTT_DEFAULT_BROKER_PORT));
  ERR_TRY(sys_ble_service_create(RUNIT_BLE_SERVICE, true));  // the providers' characteristics join it
  for (uint32_t i = 0; i < ARRAY_LEN(k_providers); i++) {
    ERR_TRY(sys_data_provider_create_system(k_providers[i].id, k_providers[i].type, k_providers[i].cfg,
                                            k_providers[i].cfg_len));
  }
  for (uint32_t i = 0; i < ARRAY_LEN(k_sessions); i++) {
    ERR_TRY(attach(&k_sessions[i]));
  }
  uint16_t handle;
  ERR_TRY(sys_event_subscribe(SESSION_LEFT_FILTER, on_app_gone, NULL, SYS_EVENT_RUN_QUEUED_SYS, &handle));
  ERR_TRY(sys_event_subscribe(SESSION_GONE_FILTER, on_app_gone, NULL, SYS_EVENT_RUN_QUEUED_SYS, &handle));
  // The raw characteristics and raw MQTT topics, with no session: log lines as text, watches' entries as they are.
  ERR_TRY(connect(MODULE_PORT(MODULE_ID_LOG), DATA_MATRIX_PORT(DATA_MATRIX_PORT_PROVIDER, RUNIT_PROVIDER_BLE_LOGS)));
  ERR_TRY(connect(MODULE_PORT(MODULE_ID_WATCH),
                  DATA_MATRIX_PORT(DATA_MATRIX_PORT_PROVIDER, RUNIT_PROVIDER_BLE_TELEMETRY)));
  ERR_TRY(connect(MODULE_PORT(MODULE_ID_LOG), DATA_MATRIX_PORT(DATA_MATRIX_PORT_PROVIDER, RUNIT_PROVIDER_MQTT_LOGS)));
  ERR_TRY(connect(MODULE_PORT(MODULE_ID_WATCH),
                  DATA_MATRIX_PORT(DATA_MATRIX_PORT_PROVIDER, RUNIT_PROVIDER_MQTT_TELEMETRY)));
  // The board's own service: nothing is added or removed after its characteristics.
  ERR_TRY(sys_ble_service_lock(RUNIT_BLE_SERVICE));
  return sys_ble_start(RUNIT_BLE_SERVICE);
}
