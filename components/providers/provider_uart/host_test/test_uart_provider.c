/**
 * @file test_uart_provider.c
 * @brief The provider of a framed UART device (provider_uart.md): there when the device's CREATE returns, gone when its
 *        removal does, also when the REMOVED event comes late.
 *
 * No test lets the tasks run (host_idle) between the device's call and the check: a stored record's next step does not
 * wait either.
 */
#include "../../../sys/sys_data_provider/host_test/provtest.h"

#include "kconfig/sys_device.h"
#include "sys_device.h"
#include "tport.h"

#define PORT     63u
#define PROVIDER (0x40u + PORT)
#define READY    (SYS_DATA_PROVIDER_STATE_WIRED | SYS_DATA_PROVIDER_STATE_UP | SYS_DATA_PROVIDER_STATE_FRAMED)

void setUp(void) {
  prov_setup();
}

void tearDown(void) {
  const err_h swept = sys_device_sweep(CONTRACT_SYS_DEVICE_OP_REMOVE);
  host_idle();
  prov_teardown();
  TEST_ASSERT_NULL(swept);
}

/** @brief Creates port `id`. */
static void mk_port(uint8_t id, sys_uart_mode_e mode) {
  const struct __attribute__((packed)) {
    uint16_t type;
    cmd_send_flag_e flags;
    tport_cfg_t cfg;
  } frame = {.type = TPORT_TYPE_ID, .cfg = {.mode = (uint8_t)mode}};
  TEST_ASSERT_NULL(sys_device_write(id, CONTRACT_SYS_DEVICE_OP_CREATE, &frame, sizeof frame));
}

static void rm_port(uint8_t id) {
  TEST_ASSERT_NULL(sys_device_write(id, CONTRACT_SYS_DEVICE_OP_REMOVE, NULL, 0));
}

void test_the_provider_is_there_when_create_returns(void) {
  mk_port(PORT, SYS_UART_MODE_FRAMED);
  TEST_ASSERT_EQUAL_HEX8(READY, sys_data_provider_state(PROVIDER));
  TEST_ASSERT_NOT_NULL(g_tport_hook.cb);
}

void test_the_provider_is_gone_when_the_removal_returns(void) {
  mk_port(PORT, SYS_UART_MODE_FRAMED);
  rm_port(PORT);
  TEST_ASSERT_FALSE(listed(PROVIDER));
}

void test_a_port_made_again_at_once_has_its_own_provider(void) {
  mk_port(PORT, SYS_UART_MODE_FRAMED);
  rm_port(PORT);
  mk_port(PORT, SYS_UART_MODE_FRAMED);
  TEST_ASSERT_EQUAL_HEX8(READY, sys_data_provider_state(PROVIDER));
  host_idle();
  TEST_ASSERT_EQUAL_HEX8(READY, sys_data_provider_state(PROVIDER));
  TEST_ASSERT_NOT_NULL(g_tport_hook.cb);
}

/** @brief A sweep removes more devices than its hold has room for: the port's REMOVED, the last, is deferred. */
void test_a_late_removed_does_not_take_the_next_provider(void) {
  const uint8_t others = CONFIG_SYS_DEVICE_EVENT_HOLD_BYTES / sizeof(sys_event_t) + 8u;
  for (uint8_t id = 1; id <= others; id++) {
    mk_port(id, SYS_UART_MODE_RAW);
  }
  mk_port(PORT, SYS_UART_MODE_FRAMED);
  host_idle();
  TEST_ASSERT_NULL(sys_device_sweep(CONTRACT_SYS_DEVICE_OP_REMOVE));
  TEST_ASSERT_TRUE_MESSAGE(listed(PROVIDER), "the REMOVED was not late: the test shows nothing");
  mk_port(PORT, SYS_UART_MODE_FRAMED);
  TEST_ASSERT_EQUAL_HEX8(READY, sys_data_provider_state(PROVIDER));
  host_idle();
  TEST_ASSERT_EQUAL_HEX8(READY, sys_data_provider_state(PROVIDER));
}

void test_a_raw_port_has_no_provider(void) {
  mk_port(PORT, SYS_UART_MODE_RAW);
  host_idle();
  TEST_ASSERT_FALSE(listed(PROVIDER));
}
