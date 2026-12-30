/**
 * @file test_ways.c
 * @brief Host tests of the board's wiring (connectivity/data_matrix_setup.c) over fakes of the modules it starts: each
 *        way starts whatever happens to the others, the console and BLE first, and only they make the board reachable;
 *        the boards' sub-ports are set before any session, and each session has room for them beside its app's.
 */
#include <string.h>

#include "cmd.h"
#include "data_matrix.h"
#include "errors_id.h"
#include "esp_mac.h"
#include "kconfig/data_matrix.h"
#include "kconfig/sys_session.h"
#include "provider_ble.h"
#include "router_id.h"
#include "runit_connectivity.h"
#include "runit_ids.h"
#include "sys_ble.h"
#include "sys_data_provider.h"
#include "sys_device_remote_id.h"
#include "sys_event.h"
#include "sys_log_id.h"
#include "sys_mqtt_link.h"
#include "sys_session.h"
#include "sys_watch_id.h"
#include "sys_wifi.h"
#include "vm_id.h"

#include "host_test.h"

/* ---- fakes ------------------------------------------------------------------------------------------------------- */

static uint32_t s_created;   /* a bit per provider created */
static uint32_t s_attached;  /* a bit per provider with a session */
static uint32_t s_ble_framed; /* a bit per BLE provider made framed */
static uint32_t s_no_create; /* a bit per provider whose CREATE fails */
static uint32_t s_no_attach; /* a bit per provider whose session fails */
static bool s_no_service, s_no_mac;
static bool s_ble_started;
static bool s_mqtt_before_ble; /* the MQTT link came before BLE's start */
static char s_client_id[32];   /* the MQTT link's */
static err_h s_errors[RUNIT_WAY_COUNT];
static const sys_session_sub_t* s_rows; /* the boards' sub-ports */
static uint32_t s_row_count;

/* The data matrix is the real one, so a link to a port that is not there fails as on the board. */
static data_matrix_port_t s_ports[CONFIG_DATA_MATRIX_PORTS];
static uint32_t s_port_count;

static void port_in(data_matrix_port_t* self, data_matrix_port_id_t from, cmd_send_flag_e flags, cmd_in_t head,
                    cmd_in_t body) {
  (void)self, (void)from, (void)flags, (void)head, (void)body;
}

static err_h add_port(data_matrix_port_id_t id) {
  data_matrix_port_t* port = &s_ports[s_port_count];
  *port = (data_matrix_port_t){.id = id, .in = port_in};
  ERR_TRY(data_matrix_register(port));
  s_port_count++;
  return NULL;
}

#define BIT(id) (1u << (id))
#define FAIL_IF(what) return (what) ? ERR_NEW(ERR_BAD_ARG) : NULL

err_h sys_data_provider_create(uint8_t id, sys_data_provider_type_e type, bool system, const void* cfg, uint32_t len) {
  (void)len;
  ERR_CHECK(system, ERR_BAD_ARG);  // the boot makes the board's own only
  ERR_CHECK(!(s_no_create & BIT(id)), ERR_BAD_ARG);
  if (type == SYS_DATA_PROVIDER_TYPE_BLE && (((const provider_ble_cfg_t*)cfg)->flags & PROVIDER_BLE_FRAMED)) {
    s_ble_framed |= BIT(id);
  }
  s_created |= BIT(id);
  return add_port(DATA_MATRIX_PORT(DATA_MATRIX_PORT_PROVIDER, id));
}

err_h sys_session_attach(uint8_t provider, uint32_t ms, sys_session_flag_e flags, const uint8_t* modules, uint32_t n) {
  (void)ms, (void)flags;
  ERR_CHECK((s_created & BIT(provider)) && !(s_no_attach & BIT(provider)), ERR_BAD_ARG);
  uint32_t ports = n;
  for (uint32_t i = 0; i < s_row_count; i++) {
    ports += memchr(modules, s_rows[i].module, n) == NULL ? 1u : 0u;
  }
  ERR_CHECK(s_row_count > 0 && ports <= CONFIG_SYS_SESSION_PORTS, ERR_BAD_ARG); /* as the real one, the rows set */
  s_attached |= BIT(provider);
  for (uint32_t i = 0; i < n; i++) {
    ERR_TRY(add_port(SYS_SESSION_PORT(provider, modules[i])));
  }
  return NULL;
}

err_h sys_session_set_boards(const sys_session_sub_t* rows, uint32_t n) {
  s_rows = rows;
  s_row_count = n;
  return NULL;
}

err_h sys_ble_service_create(uint16_t uuid, bool primary) {
  (void)uuid, (void)primary;
  FAIL_IF(s_no_service);
}
err_h sys_ble_service_lock(uint16_t uuid) {
  (void)uuid;
  return NULL;
}
err_h sys_ble_start(uint16_t service) {
  (void)service;
  s_ble_started = true;
  return NULL;
}
void sys_ble_disconnect(void) {}

err_h sys_wifi_configure(const char* ssid, const char* password) {
  (void)ssid, (void)password;
  return NULL;
}
err_h sys_wifi_connect(void) { return NULL; }

err_h sys_mqtt_link_init(const char* host, uint16_t port, const char* client_id) {
  (void)host, (void)port;
  strcpy(s_client_id, client_id);
  s_mqtt_before_ble = !s_ble_started;
  return NULL;
}
esp_err_t esp_read_mac(uint8_t* mac, esp_mac_type_t type) {
  (void)type;
  memset(mac, 0xA5, 6);
  return s_no_mac ? ESP_FAIL : ESP_OK;
}

err_h sys_event_subscribe(sys_event_key_t filter, sys_event_handler_f cb, void* ctx, sys_event_run_e run, uint16_t* h) {
  (void)filter, (void)cb, (void)ctx, (void)run, (void)h;
  return NULL;
}

/* ---- tests ------------------------------------------------------------------------------------------------------- */

void setUp(void) {
  s_created = s_attached = s_ble_framed = s_no_create = s_no_attach = 0;
  s_no_service = s_no_mac = s_ble_started = s_mqtt_before_ble = false;
  s_rows = NULL;
  s_row_count = 0;
  static const uint8_t k_modules[] = {MODULE_ID_ERRORS, MODULE_ID_SYS_EVENT, MODULE_ID_WATCH, MODULE_ID_LOG,
                                      MODULE_ID_REMOTE, MODULE_ID_VM};  // the router's port is its own
  for (uint32_t i = 0; i < sizeof k_modules; i++) {
    TEST_ASSERT_NULL(add_port(DATA_MATRIX_PORT(DATA_MATRIX_PORT_MODULE, k_modules[i])));
  }
}

void tearDown(void) {
  while (s_port_count > 0) {
    TEST_ASSERT_NULL(data_matrix_unregister(&s_ports[--s_port_count]));
  }
  for (uint32_t i = 0; i < RUNIT_WAY_COUNT; i++) {
    err_free(s_errors[i]);
    s_errors[i] = NULL;
  }
}

/** @brief Fails unless exactly the ways of `mask` have an error. */
static void failed_ways(uint32_t mask) {
  for (uint32_t i = 0; i < RUNIT_WAY_COUNT; i++) {
    TEST_ASSERT_EQUAL_MESSAGE((mask & BIT(i)) != 0, s_errors[i] != NULL, "way");
  }
}

#define SESSIONS (BIT(RUNIT_PROVIDER_CONSOLE) | BIT(RUNIT_PROVIDER_BLE) | BIT(RUNIT_PROVIDER_MQTT))

void test_every_way_starts_the_console_and_ble_before_mqtt(void) {
  TEST_ASSERT_TRUE(runit_data_matrix_setup(s_errors));
  failed_ways(0);
  TEST_ASSERT_EQUAL_HEX32(SESSIONS, s_attached);
  TEST_ASSERT_TRUE(s_ble_started);
  TEST_ASSERT_FALSE(s_mqtt_before_ble);
}

void test_every_ble_characteristic_carries_items_longer_than_a_packet(void) {
  TEST_ASSERT_TRUE(runit_data_matrix_setup(s_errors));
  TEST_ASSERT_EQUAL_HEX32(BIT(RUNIT_PROVIDER_BLE) | BIT(RUNIT_PROVIDER_BLE_LOGS) | BIT(RUNIT_PROVIDER_BLE_TELEMETRY) |
                              BIT(RUNIT_PROVIDER_BLE_BRIDGE),
                          s_ble_framed);
}

/** @brief The ways of the boards' sub-port of `module`; the test fails when there is none, or two. */
static uint8_t ways_of(uint8_t module) {
  const sys_session_sub_t* found = NULL;
  for (uint32_t i = 0; i < s_row_count; i++) {
    if (s_rows[i].module == module) {
      TEST_ASSERT_NULL(found);
      found = &s_rows[i];
    }
  }
  TEST_ASSERT_NOT_NULL(found);
  return found->ways;
}

void test_boards_hear_each_other_s_errors_and_events_and_ask_for_the_rest(void) {
  TEST_ASSERT_TRUE(runit_data_matrix_setup(s_errors));
  TEST_ASSERT_EQUAL_UINT8(SYS_SESSION_IN | SYS_SESSION_OUT, ways_of(MODULE_ID_ERRORS));
  TEST_ASSERT_EQUAL_UINT8(SYS_SESSION_IN | SYS_SESSION_OUT, ways_of(MODULE_ID_SYS_EVENT));
  /* Sent by name to the board that asked: no link out. */
  TEST_ASSERT_EQUAL_UINT8(SYS_SESSION_IN, ways_of(MODULE_ID_ROUTER));
  TEST_ASSERT_EQUAL_UINT8(SYS_SESSION_IN, ways_of(MODULE_ID_REMOTE));
  TEST_ASSERT_EQUAL_UINT8(SYS_SESSION_IN, ways_of(MODULE_ID_WATCH));
  TEST_ASSERT_EQUAL_UINT8(SYS_SESSION_IN, ways_of(MODULE_ID_VM));
  TEST_ASSERT_EQUAL_UINT32(6, s_row_count); /* no logs: they are an app's */
}

void test_mqtt_failing_leaves_the_console_and_ble(void) {
  s_no_mac = true;
  TEST_ASSERT_TRUE(runit_data_matrix_setup(s_errors));
  failed_ways(BIT(RUNIT_WAY_MQTT));
  TEST_ASSERT_EQUAL_HEX32(SESSIONS & ~BIT(RUNIT_PROVIDER_MQTT), s_attached);
  TEST_ASSERT_TRUE(s_ble_started);
}

void test_mqtt_s_client_id_is_the_board_s_mac_not_its_name(void) {
  TEST_ASSERT_TRUE(runit_data_matrix_setup(s_errors));
  TEST_ASSERT_EQUAL_STRING("runita5a5a5a5a5a5", s_client_id);
}

void test_the_console_failing_leaves_ble_and_mqtt(void) {
  s_no_create = BIT(RUNIT_PROVIDER_CONSOLE);
  TEST_ASSERT_TRUE(runit_data_matrix_setup(s_errors));
  failed_ways(BIT(RUNIT_WAY_CONSOLE));
  TEST_ASSERT_EQUAL_HEX32(SESSIONS & ~BIT(RUNIT_PROVIDER_CONSOLE), s_attached);
}

void test_a_raw_ble_output_failing_leaves_the_ble_session(void) {
  s_no_create = BIT(RUNIT_PROVIDER_BLE_LOGS) | BIT(RUNIT_PROVIDER_CONSOLE);
  TEST_ASSERT_TRUE(runit_data_matrix_setup(s_errors));
  failed_ways(BIT(RUNIT_WAY_CONSOLE) | BIT(RUNIT_WAY_BLE));
  TEST_ASSERT_TRUE(s_ble_started);
  TEST_ASSERT_BITS_HIGH(BIT(RUNIT_PROVIDER_BLE_TELEMETRY), s_created);
}

void test_the_board_is_not_reachable_without_the_console_and_ble(void) {
  s_no_create = BIT(RUNIT_PROVIDER_CONSOLE);
  s_no_service = true;
  TEST_ASSERT_FALSE(runit_data_matrix_setup(s_errors));
  tearDown();

  setUp();
  s_no_attach = BIT(RUNIT_PROVIDER_CONSOLE) | BIT(RUNIT_PROVIDER_BLE);  // up, with no session to talk on
  TEST_ASSERT_FALSE(runit_data_matrix_setup(s_errors));
}
