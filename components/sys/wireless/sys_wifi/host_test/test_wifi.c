/**
 * @file test_wifi.c
 * @brief Host tests of sys_wifi (sys_wifi.c, router/sys_wifi_router.c): credential validation, connect/disconnect
 *        state machine, GOT_IP / LOST_IP / DISCONNECTED events and retry timer, scan deduplication/sorting and
 *        interaction with wanted state, and MODULE_ID_WIFI router ops.
 */
#include <string.h>

#include "fake_esp_wifi.h"
#include "kconfig/sys_wifi.h"
#include "router.h"
#include "sys_wifi.h"
#include "sys_wifi_router.h"

#include "host_test.h"

static void assert_tag(uint32_t want, err_h e) {
  TEST_ASSERT_NOT_NULL_MESSAGE(e, "expected error");
  TEST_ASSERT_EQUAL_HEX32(want, err_tag(e));
  err_free(e);
}

void setUp(void) {
  fake_wifi_reset();
  TEST_ASSERT_NULL(sys_wifi_disconnect());
}

void tearDown(void) {
  TEST_ASSERT_NULL(sys_wifi_disconnect());
}

void test_configure_validation_and_text_getters(void) {
  assert_tag(ERR_WIFI_BAD_ARG, sys_wifi_configure(NULL, "pw"));
  assert_tag(ERR_WIFI_BAD_ARG, sys_wifi_configure("net", NULL));
  assert_tag(ERR_WIFI_BAD_ARG, sys_wifi_configure("", "pw"));

  char long_ssid[SYS_WIFI_SSID_MAX + 2];
  memset(long_ssid, 'a', SYS_WIFI_SSID_MAX);
  long_ssid[SYS_WIFI_SSID_MAX] = '\0';
  assert_tag(ERR_WIFI_BAD_ARG, sys_wifi_configure(long_ssid, "pw"));

  char long_pw[SYS_WIFI_PASSWORD_MAX + 2];
  memset(long_pw, 'b', SYS_WIFI_PASSWORD_MAX);
  long_pw[SYS_WIFI_PASSWORD_MAX] = '\0';
  assert_tag(ERR_WIFI_BAD_ARG, sys_wifi_configure("net", long_pw));

  /* Connect before any SSID is configured -> ERR_WIFI_BAD_STATE (only on fresh boot before SSID set). */
  TEST_ASSERT_NULL(sys_wifi_configure("MyNet", "secret123"));

  char buf[4];
  assert_tag(ERR_WIFI_BAD_ARG, sys_wifi_get_ssid(NULL, sizeof buf));
  assert_tag(ERR_WIFI_BUF_TOO_SMALL, sys_wifi_get_ssid(buf, sizeof buf));
  char ssid[SYS_WIFI_SSID_MAX];
  TEST_ASSERT_NULL(sys_wifi_get_ssid(ssid, sizeof ssid));
  TEST_ASSERT_EQUAL_STRING("MyNet", ssid);

  char ip[SYS_WIFI_IP_MAX];
  assert_tag(ERR_WIFI_BAD_ARG, sys_wifi_get_ip(NULL, sizeof ip));
  TEST_ASSERT_NULL(sys_wifi_get_ip(ip, sizeof ip));
  TEST_ASSERT_EQUAL_STRING("", ip);
}

void test_connect_got_ip_disconnect_retry_and_reconfigure(void) {
  TEST_ASSERT_NULL(sys_wifi_configure("LabWiFi", "pass1234"));
  TEST_ASSERT_NULL(sys_wifi_connect());
  TEST_ASSERT_EQUAL_INT(SYS_WIFI_STATE_CONNECTING, sys_wifi_get_state());
  TEST_ASSERT_FALSE(sys_wifi_is_connected());
  TEST_ASSERT_EQUAL_INT(1, g_fwifi.connect_calls);
  TEST_ASSERT_EQUAL_INT(WIFI_AUTH_WPA_PSK, g_fwifi.last_cfg.sta.threshold.authmode);

  /* GOT_IP moves state to CONNECTED and formats IPv4. */
  ip_event_got_ip_t got = {.ip_info = {.ip = {.addr = (10u) | (0u << 8) | (1u << 16) | (42u << 24)}}};
  fake_wifi_emit_ip(IP_EVENT_STA_GOT_IP, &got);
  TEST_ASSERT_TRUE(sys_wifi_is_connected());
  TEST_ASSERT_EQUAL_INT32(0, sys_wifi_get_last_error());
  char ip[SYS_WIFI_IP_MAX];
  TEST_ASSERT_NULL(sys_wifi_get_ip(ip, sizeof ip));
  TEST_ASSERT_EQUAL_STRING("10.0.1.42", ip);

  /* LOST_IP clears IP and returns to CONNECTING. */
  fake_wifi_emit_ip(IP_EVENT_STA_LOST_IP, NULL);
  TEST_ASSERT_EQUAL_INT(SYS_WIFI_STATE_CONNECTING, sys_wifi_get_state());
  TEST_ASSERT_NULL(sys_wifi_get_ip(ip, sizeof ip));
  TEST_ASSERT_EQUAL_STRING("", ip);

  /* DISCONNECTED records reason and schedules retry after CONFIG_SYS_WIFI_RETRY_MS. */
  wifi_event_sta_disconnected_t disc = {.reason = WIFI_REASON_NO_AP_FOUND};
  fake_wifi_emit_wifi(WIFI_EVENT_STA_DISCONNECTED, &disc);
  TEST_ASSERT_EQUAL_INT32(WIFI_REASON_NO_AP_FOUND, sys_wifi_get_last_error());
  const int before_retry = g_fwifi.connect_calls;
  host_ms(CONFIG_SYS_WIFI_RETRY_MS + 20u);
  TEST_ASSERT_EQUAL_INT(before_retry + 1, g_fwifi.connect_calls);

  /* ASSOC_LEAVE (our own stop) does not overwrite last_error. */
  wifi_event_sta_disconnected_t leave = {.reason = WIFI_REASON_ASSOC_LEAVE};
  fake_wifi_emit_wifi(WIFI_EVENT_STA_DISCONNECTED, &leave);
  TEST_ASSERT_EQUAL_INT32(WIFI_REASON_NO_AP_FOUND, sys_wifi_get_last_error());

  /* Reconfigure while wanted applies open-network authmode immediately. */
  TEST_ASSERT_NULL(sys_wifi_configure("OpenNet", ""));
  TEST_ASSERT_EQUAL_INT(WIFI_AUTH_OPEN, g_fwifi.last_cfg.sta.threshold.authmode);

  /* Disconnect stops radio and moves to OFF. */
  TEST_ASSERT_NULL(sys_wifi_disconnect());
  TEST_ASSERT_EQUAL_INT(SYS_WIFI_STATE_OFF, sys_wifi_get_state());
}

void test_scan_deduplicates_sorts_and_router_ops(void) {
  /* Populate scan records: hidden SSID (ignored), duplicate SSID (stronger kept), unsorted RSSIs. */
  g_fwifi.scan_recs[0] = (wifi_ap_record_t){.ssid = "", .rssi = -30, .authmode = WIFI_AUTH_OPEN};
  g_fwifi.scan_recs[1] = (wifi_ap_record_t){.ssid = "Weak", .rssi = -80, .authmode = WIFI_AUTH_WPA2_PSK};
  g_fwifi.scan_recs[2] = (wifi_ap_record_t){.ssid = "Dup", .rssi = -70, .authmode = WIFI_AUTH_OPEN};
  g_fwifi.scan_recs[3] = (wifi_ap_record_t){.ssid = "Strong", .rssi = -40, .authmode = WIFI_AUTH_WPA2_PSK};
  g_fwifi.scan_recs[4] = (wifi_ap_record_t){.ssid = "Dup", .rssi = -50, .authmode = WIFI_AUTH_WPA2_PSK};
  g_fwifi.scan_rec_count = 5;

  TEST_ASSERT_NULL(sys_wifi_scan());
  TEST_ASSERT_TRUE(sys_wifi_is_scanning());
  TEST_ASSERT_NULL(sys_wifi_scan());  // already scanning: no-op
  TEST_ASSERT_EQUAL_INT(1, g_fwifi.scan_start_calls);

  fake_wifi_emit_wifi(WIFI_EVENT_SCAN_DONE, NULL);
  TEST_ASSERT_FALSE(sys_wifi_is_scanning());
  TEST_ASSERT_EQUAL_INT(1, g_fwifi.clear_ap_calls);

  /* Read scan results via router OP_SCAN_RESULTS. */
  uint8_t buf[512];
  cmd_out_t out = {.data = buf, .cap = sizeof buf};
  const uint8_t rd_scan[] = {MODULE_ID_WIFI, CMD_DIR_READ, WIFI_OP_SCAN_RESULTS};
  TEST_ASSERT_NULL(router_route((cmd_in_t){rd_scan, sizeof rd_scan}, &out));
  TEST_ASSERT_EQUAL_UINT32(3u * sizeof(sys_wifi_ap_t), out.len);
  sys_wifi_ap_t aps[3];
  memcpy(aps, buf, sizeof aps);
  TEST_ASSERT_EQUAL_STRING("Strong", aps[0].ssid);
  TEST_ASSERT_EQUAL_INT8(-40, aps[0].rssi);
  TEST_ASSERT_EQUAL_UINT8(1, aps[0].secured);
  TEST_ASSERT_EQUAL_STRING("Dup", aps[1].ssid);
  TEST_ASSERT_EQUAL_INT8(-50, aps[1].rssi);
  TEST_ASSERT_EQUAL_STRING("Weak", aps[2].ssid);

  /* Router OP_CONFIG rejects non-NUL-terminated SSID; valid OP_CONFIG + read masks password. */
  uint8_t wr_cfg[3 + sizeof(sys_wifi_config_t)] = {MODULE_ID_WIFI, CMD_DIR_WRITE, WIFI_OP_CONFIG};
  sys_wifi_config_t cfg;
  memset(&cfg, 'X', sizeof cfg);
  memcpy(wr_cfg + 3, &cfg, sizeof cfg);
  out.len = 0;
  err_h e = router_route((cmd_in_t){wr_cfg, sizeof wr_cfg}, &out);
  TEST_ASSERT_NOT_NULL(e);
  TEST_ASSERT_EQUAL_HEX32(ERR_WIFI_BAD_ARG, err_root_tag(e));
  err_free(e);

  memset(&cfg, 0, sizeof cfg);
  strcpy(cfg.ssid, "RouterNet");
  strcpy(cfg.password, "topsecret");
  memcpy(wr_cfg + 3, &cfg, sizeof cfg);
  TEST_ASSERT_NULL(router_route((cmd_in_t){wr_cfg, sizeof wr_cfg}, &out));

  const uint8_t rd_cfg[] = {MODULE_ID_WIFI, CMD_DIR_READ, WIFI_OP_CONFIG};
  out.len = 0;
  TEST_ASSERT_NULL(router_route((cmd_in_t){rd_cfg, sizeof rd_cfg}, &out));
  sys_wifi_config_t got_cfg;
  memcpy(&got_cfg, buf, sizeof got_cfg);
  TEST_ASSERT_EQUAL_STRING("RouterNet", got_cfg.ssid);
  TEST_ASSERT_EQUAL_STRING("", got_cfg.password);

  /* Router OP_CONNECT, OP_STATUS, OP_DISCONNECT. */
  const uint8_t conn[] = {MODULE_ID_WIFI, CMD_DIR_WRITE, WIFI_OP_CONNECT};
  TEST_ASSERT_NULL(router_route((cmd_in_t){conn, sizeof conn}, &out));
  const uint8_t rd_st[] = {MODULE_ID_WIFI, CMD_DIR_READ, WIFI_OP_STATUS};
  out.len = 0;
  TEST_ASSERT_NULL(router_route((cmd_in_t){rd_st, sizeof rd_st}, &out));
  sys_wifi_status_t st;
  memcpy(&st, buf, sizeof st);
  TEST_ASSERT_EQUAL_UINT8(SYS_WIFI_STATE_CONNECTING, st.state);
  TEST_ASSERT_EQUAL_STRING("RouterNet", st.ssid);

  const uint8_t disc[] = {MODULE_ID_WIFI, CMD_DIR_WRITE, WIFI_OP_DISCONNECT};
  TEST_ASSERT_NULL(router_route((cmd_in_t){disc, sizeof disc}, &out));
}
