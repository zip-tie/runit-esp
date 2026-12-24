/**
 * @file runit_ids.h
 * @brief Fixed IDs, GATT UUIDs and MQTT topic patterns for the board's own system devices and providers.
 */

#pragma once

/** @brief The board's own system devices and providers: never removed (SYS_DEVICE_CREATE_SYSTEM, STATE_SYSTEM). */
#define RUNIT_DEV_GPIO      0x00u
#define RUNIT_DEV_TYPE_GPIO 0x0040u  /**< device_esp_gpio (0-byte CREATE config) */

#define RUNIT_PROVIDER_CONSOLE       0x01u  /**< The console (UART0 + USB-Serial-JTAG): a client's, or a board's, session */
#define RUNIT_PROVIDER_BLE           0x03u  /**< The runIT pair of BLE: a client's session */
#define RUNIT_PROVIDER_BLE_LOGS      0x04u  /**< The BLE characteristic of the logs: no session, LOGS linked to it */
#define RUNIT_PROVIDER_BLE_TELEMETRY 0x05u  /**< The BLE characteristic of the telemetry: no session, WATCH linked to it */
#define RUNIT_PROVIDER_BLE_BRIDGE    0x06u  /**< The BLE characteristic of the bridge: no session, no link until the app makes one */
// 0x07u is reserved for BRIDGE_BLE_PROVIDER (this board's outgoing BLE link to another board).
#define RUNIT_PROVIDER_MQTT           0x08u  /**< The runIT MQTT pair: a client's session (framed) */
#define RUNIT_PROVIDER_MQTT_LOGS      0x09u  /**< MQTT logs topic: raw, LOGS linked to it */
#define RUNIT_PROVIDER_MQTT_TELEMETRY 0x0Au  /**< MQTT telemetry topic: raw, WATCH linked to it */
#define RUNIT_PROVIDER_MQTT_BRIDGE    0x0Bu  /**< MQTT bridge pair: framed, no session at boot (linked on demand) */

/** @brief The runIT GATT service: the client's session. The board's provider of it is in connectivity/data_matrix_setup.c. */
//#ref-defines ble_runit_uuid @alias runIT GATT UUIDs @prefix RUNIT_BLE_
#define RUNIT_BLE_SERVICE   0xFFE0  //@alias runIT service @description The board's own service: the client's session
#define RUNIT_BLE_SESSION   0xFFE1  //@alias Session @description Write and notify, framed: the session's frames both ways
#define RUNIT_BLE_BRIDGE    0xFFE2  //@alias Bridge @description Write and notify, framed, no session: linked with a way to another board, the client's frames pass to it and back
#define RUNIT_BLE_LOGS      0xFFE3  //@alias Logs @description Notify, framed: the log lines, no session
#define RUNIT_BLE_TELEMETRY 0xFFE4  //@alias Telemetry @description Notify, framed: the watches' entries ([hdr PUSH][owner][id][status][data]), no session

/**
 * @brief The topics of the board's own MQTT providers (connectivity/data_matrix_setup.c); `%s` is the board's Bluetooth
 * MAC, 12 lower-case hex digits. The session's last level is the app's: it picks one per connection and the board answers
 * on the one a frame came on; the raw ones are never under it.
 */
#define RUNIT_MQTT_TOPIC_SESSION   "runit/session/%s/+"
#define RUNIT_MQTT_TOPIC_BRIDGE    "runit/bridge/%s"
#define RUNIT_MQTT_TOPIC_LOGS      "runit/logs/%s"
#define RUNIT_MQTT_TOPIC_TELEMETRY "runit/telemetry/%s"
