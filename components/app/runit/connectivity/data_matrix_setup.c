/**
 * @file data_matrix_setup.c
 * @brief Board connectivity wiring (runit.md "The board's data"): creates the system providers, attaches the
 * built-in sessions and links their sub-ports, raw streams and BLE/MQTT topics.
 */

#include "runit_connectivity.h"

#include <stdio.h>

#include "err_log.h"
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
/** @brief BLE logs characteristic config: framed, so a line longer than a packet arrives whole; no session. */
static const provider_ble_cfg_t k_ble_logs = {
    .svc = RUNIT_BLE_SERVICE, .chr = RUNIT_BLE_LOGS, .flags = PROVIDER_BLE_FRAMED, .name = "logs"};
/** @brief BLE telemetry characteristic config: framed, so an entry longer than a packet arrives whole; no session. */
static const provider_ble_cfg_t k_ble_telemetry = {
    .svc = RUNIT_BLE_SERVICE, .chr = RUNIT_BLE_TELEMETRY, .flags = PROVIDER_BLE_FRAMED, .name = "telemetry"};
/** @brief MQTT session provider config; topics hold the board's MAC, filled at boot by mqtt_topics(). */
static provider_mqtt_cfg_t k_mqtt = {.flags = PROVIDER_MQTT_FRAMED, .rx_flags = CMD_SEND_NOWAIT};
/** @brief MQTT bridge provider config; topics filled at boot by mqtt_topics(). */
static provider_mqtt_cfg_t k_mqtt_bridge = {.flags = PROVIDER_MQTT_FRAMED, .rx_flags = CMD_SEND_NOWAIT};
/** @brief MQTT raw logs provider config; publish topic filled at boot by mqtt_topics(). */
static provider_mqtt_cfg_t k_mqtt_logs = {.flags = 0u, .rx_flags = 0u};
/** @brief MQTT raw telemetry provider config; publish topic filled at boot by mqtt_topics(). */
static provider_mqtt_cfg_t k_mqtt_telemetry = {.flags = 0u, .rx_flags = 0u};

/** @brief A provider of the board's own: its id, the driver's CREATE config and the module it carries raw, if any. */
typedef struct {
  uint8_t id;        /**< RUNIT_PROVIDER_* */
  const void* cfg;   /**< Driver CREATE config */
  uint8_t cfg_len;   /**< Size of cfg in bytes */
  uint8_t raw;       /**< MODULE_ID_* whose stream leaves by it as it is, with no session; 0: none */
} provider_row_t;

/** @brief The BLE providers, each a characteristic of the runIT service. */
static const provider_row_t k_ble_providers[] = {
    {RUNIT_PROVIDER_BLE, &k_ble, sizeof(k_ble), 0},
    {RUNIT_PROVIDER_BLE_LOGS, &k_ble_logs, sizeof(k_ble_logs), MODULE_ID_LOG},
    {RUNIT_PROVIDER_BLE_TELEMETRY, &k_ble_telemetry, sizeof(k_ble_telemetry), MODULE_ID_WATCH},
    {RUNIT_PROVIDER_BLE_BRIDGE, &k_ble_bridge, sizeof(k_ble_bridge), 0},
};

/** @brief The MQTT providers. */
static const provider_row_t k_mqtt_providers[] = {
    {RUNIT_PROVIDER_MQTT, &k_mqtt, sizeof(k_mqtt), 0},
    {RUNIT_PROVIDER_MQTT_LOGS, &k_mqtt_logs, sizeof(k_mqtt_logs), MODULE_ID_LOG},
    {RUNIT_PROVIDER_MQTT_TELEMETRY, &k_mqtt_telemetry, sizeof(k_mqtt_telemetry), MODULE_ID_WATCH},
    {RUNIT_PROVIDER_MQTT_BRIDGE, &k_mqtt_bridge, sizeof(k_mqtt_bridge), 0},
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
 * @brief An app's sub-ports of the BLE and MQTT sessions: commands, errors, events and remote-device frames; logs and
 * watch entries use their own raw outputs. REMOTE is IN only (answers route back by name); VM is OUT only (the
 * telemetry of a board behind this one; the board's own reaches its subscriber by name).
 */
static const sub_row_t k_ble_subs[] = {
    {MODULE_ID_ROUTER, IN}, {MODULE_ID_ERRORS, IN | OUT}, {MODULE_ID_SYS_EVENT, IN | OUT}, {MODULE_ID_REMOTE, IN},
    {MODULE_ID_VM, OUT}};

/**
 * @brief An app's sub-ports of the console session: everything, including logs, watch entries and remote-device frames.
 * WATCH and VM go OUT for what a board behind this one sends; the board's own reach whoever asked for them by name.
 */
static const sub_row_t k_console_subs[] = {
    {MODULE_ID_ROUTER, IN},      {MODULE_ID_ERRORS, IN | OUT}, {MODULE_ID_SYS_EVENT, IN | OUT},
    {MODULE_ID_WATCH, IN | OUT}, {MODULE_ID_LOG, OUT},         {MODULE_ID_REMOTE, IN},
    {MODULE_ID_VM, OUT}};

/**
 * @brief The sub-ports of a peer that is a board, the same for every board and on every session: errors and events go
 * both ways, and what the peer sends of WATCH and VM comes in, for this board and its apps. What this board sends of
 * WATCH and VM goes to the board that asked for it by name, with no link. A board passes another board's streams to
 * clients only, so boards linked in a ring do not send them round.
 */
static const sys_session_sub_t k_board_subs[] = {
    {MODULE_ID_ROUTER, SYS_SESSION_IN},
    {MODULE_ID_ERRORS, SYS_SESSION_IN | SYS_SESSION_OUT},
    {MODULE_ID_SYS_EVENT, SYS_SESSION_IN | SYS_SESSION_OUT},
    {MODULE_ID_WATCH, SYS_SESSION_IN},
    {MODULE_ID_REMOTE, SYS_SESSION_IN},
    {MODULE_ID_VM, SYS_SESSION_IN}};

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

/** @brief The board's own sessions. */
static const session_row_t k_console_session = {RUNIT_PROVIDER_CONSOLE, k_console_subs, ARRAY_LEN(k_console_subs),
                                                DEADMAN_MS, DEADMAN_FLAGS};
static const session_row_t k_ble_session = {RUNIT_PROVIDER_BLE, k_ble_subs, ARRAY_LEN(k_ble_subs), BLE_DEADMAN_MS,
                                            DEADMAN_FLAGS};
static const session_row_t k_mqtt_session = {RUNIT_PROVIDER_MQTT, k_ble_subs, ARRAY_LEN(k_ble_subs), BLE_DEADMAN_MS,
                                             DEADMAN_FLAGS};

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

/** @brief The board's Bluetooth MAC as text, with its NUL: 12 hex digits. */
#define MAC_TEXT_SIZE 13u

/**
 * @brief Reads the board's Bluetooth MAC address, unique to the board, as text.
 * @param[out] text Receives the 12 hex digits, NUL-terminated.
 * @return NULL on success, or ERR_ESP_ERR if reading the MAC fails.
 */
static err_h mac_text(char text[MAC_TEXT_SIZE]) {
  uint8_t mac[6];
  ERR_TRY_ESP(esp_read_mac(mac, ESP_MAC_BT));
  snprintf(text, MAC_TEXT_SIZE, "%02x%02x%02x%02x%02x%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  return NULL;
}

/**
 * @brief Formats the board's MQTT topics.
 * @param[in] text The board's MAC as text.
 */
static void mqtt_topics(const char* text) {
  snprintf(k_mqtt.pub_topic.topic, sizeof(k_mqtt.pub_topic.topic), RUNIT_MQTT_TOPIC_SESSION, text);
  snprintf(k_mqtt.sub_topic.topic, sizeof(k_mqtt.sub_topic.topic), RUNIT_MQTT_TOPIC_SESSION, text);
  snprintf(k_mqtt_bridge.pub_topic.topic, sizeof(k_mqtt_bridge.pub_topic.topic), RUNIT_MQTT_TOPIC_BRIDGE, text);
  snprintf(k_mqtt_bridge.sub_topic.topic, sizeof(k_mqtt_bridge.sub_topic.topic), RUNIT_MQTT_TOPIC_BRIDGE, text);
  snprintf(k_mqtt_logs.pub_topic.topic, sizeof(k_mqtt_logs.pub_topic.topic), RUNIT_MQTT_TOPIC_LOGS, text);
  snprintf(k_mqtt_telemetry.pub_topic.topic, sizeof(k_mqtt_telemetry.pub_topic.topic), RUNIT_MQTT_TOPIC_TELEMETRY,
           text);
}

/**
 * @brief Keeps the first error of a way whose other parts still start; a later one is logged and freed.
 * @param[in,out] first The way's error
 * @param[in]     err   The next part's, or NULL
 */
static void keep(err_h* first, err_h err) {
  if (*first == NULL) {
    *first = err;
  } else if (err != NULL) {
    err_log(err);
    err_free(err);
  }
}

/**
 * @brief Creates a way's providers and links the raw ones. One that fails does not hold up the others.
 * @param[in] type  sys_data_provider_type_e
 * @param[in] rows  The providers, the session's first
 * @param[in] count Their number
 * @return The first error
 */
static err_h create_providers(uint8_t type, const provider_row_t* rows, uint32_t count) {
  err_h first = NULL;
  for (uint32_t i = 0; i < count; i++) {
    err_h err = sys_data_provider_create_system(rows[i].id, type, rows[i].cfg, rows[i].cfg_len);
    if (err == NULL && rows[i].raw != 0) {
      err = connect(MODULE_PORT(rows[i].raw), DATA_MATRIX_PORT(DATA_MATRIX_PORT_PROVIDER, rows[i].id));
    }
    keep(&first, err);
  }
  return first;
}

/** @brief The console and its session. */
static err_h console_start(void) {
  ERR_TRY(sys_data_provider_create_system(RUNIT_PROVIDER_CONSOLE, SYS_DATA_PROVIDER_TYPE_CONSOLE, &k_console,
                                          sizeof(k_console)));
  return attach(&k_console_session);
}

/** @brief The runIT service with its characteristics, the app's session, then BLE itself. */
static err_h ble_start(bool* up) {
  ERR_TRY(sys_ble_service_create(RUNIT_BLE_SERVICE, true));  // the providers' characteristics join it
  err_h first = create_providers(SYS_DATA_PROVIDER_TYPE_BLE, k_ble_providers, ARRAY_LEN(k_ble_providers));
  err_h session = attach(&k_ble_session);
  const bool attached = session == NULL;
  keep(&first, session);
  uint16_t handle;
  keep(&first, sys_event_subscribe(SYS_EVENT_FILTER(SESSION_EV_LEFT), on_app_gone, NULL, SYS_EVENT_RUN_QUEUED_SYS,
                                   &handle));
  keep(&first, sys_event_subscribe(SYS_EVENT_FILTER(SESSION_EV_GONE), on_app_gone, NULL, SYS_EVENT_RUN_QUEUED_SYS,
                                   &handle));
  // Nothing is added to the service or removed after its characteristics.
  err_h start = sys_ble_service_lock(RUNIT_BLE_SERVICE);
  if (start == NULL) {
    start = sys_ble_start(RUNIT_BLE_SERVICE);
  }
  *up = attached && start == NULL;
  keep(&first, start);
  return first;
}

/** @brief The built-in network, when there is one: joined at boot. */
static err_h wifi_start(void) {
  if (CONFIG_SYS_WIFI_DEFAULT_SSID[0] == '\0') {
    return NULL;
  }
  ERR_TRY(sys_wifi_configure(CONFIG_SYS_WIFI_DEFAULT_SSID, CONFIG_SYS_WIFI_DEFAULT_PASSWORD));
  return sys_wifi_connect();
}

/** @brief The MQTT link, its providers and the app's session. */
static err_h mqtt_start(void) {
  char mac[MAC_TEXT_SIZE];
  ERR_TRY(mac_text(mac));
  mqtt_topics(mac);
  // Letters and digits, at most 23: the ID every broker must take. Not the name: two boards may have the same one.
  char client_id[sizeof("runit") + MAC_TEXT_SIZE];
  snprintf(client_id, sizeof(client_id), "runit%s", mac);
  ERR_TRY(sys_mqtt_link_init(CONFIG_SYS_MQTT_DEFAULT_BROKER_HOST, CONFIG_SYS_MQTT_DEFAULT_BROKER_PORT, client_id));
  err_h first = create_providers(SYS_DATA_PROVIDER_TYPE_MQTT, k_mqtt_providers, ARRAY_LEN(k_mqtt_providers));
  keep(&first, attach(&k_mqtt_session));
  return first;
}

bool runit_data_matrix_setup(err_h errors[RUNIT_WAY_COUNT]) {
  errors[RUNIT_WAY_BOARDS] = sys_session_set_boards(k_board_subs, ARRAY_LEN(k_board_subs));  // before any session
  errors[RUNIT_WAY_CONSOLE] = console_start();
  bool ble_up = false;
  errors[RUNIT_WAY_BLE] = ble_start(&ble_up);
  errors[RUNIT_WAY_WIFI] = wifi_start();
  errors[RUNIT_WAY_MQTT] = mqtt_start();
  return errors[RUNIT_WAY_CONSOLE] == NULL || ble_up;
}
