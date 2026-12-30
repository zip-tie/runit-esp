/**
 * @file test_policy.c
 * @brief Host tests of sys_device_policy (sys_device_policy.c, router/sys_device_policy_router.c) with real
 *        sys_device, sys_system and sys_actions: lifecycle tracking and stale-gen REMOVED guard, policy set/get
 *        validation and router ops, built-in SUSPEND/RESET responses, stored action execution and self-loop guard,
 *        critical safe-state deduplication, importance NONE and ERR_REMOTE walk stops, and response-failure guard.
 */
#include "host_err.h"
#include "../../sys_device/host_test/devtest.h"

#include "fake_nvs.h"
#include "kconfig/sys_actions.h"
#include "module_id.h"
#include "nvs_store.h"
#include "router.h"
#include "router_queue_errors.h"
#include "router_table.h"
#include "sys_actions.h"
#include "sys_device_policy.h"
#include "sys_device_policy_router.h"
#include "sys_system.h"

MODULE_ID_DECLARE(MODULE_ID_POLT, 0x3D)
#define ERR_POLT_MAP(X, M)                     \
  X(M, ERR_POLT_LOW,  1, ERR_SEV_LOW,      {}) \
  X(M, ERR_POLT_MED,  2, ERR_SEV_MEDIUM,   {}) \
  X(M, ERR_POLT_HIGH, 3, ERR_SEV_HIGH,     {}) \
  X(M, ERR_POLT_CRIT, 4, ERR_SEV_CRITICAL, {})
ERR_TAGS_DECLARE(MODULE_ID_POLT, ERR_POLT_MAP)
ERR_MODULE_DEFINE(MODULE_ID_POLT, ERR_POLT_MAP)

#define PT_KEY 0x7Du
#define PT_OPERATIONS(X, P) X(P, OP_ACT, 0x01, cmd_none_t, uint8_t, 0)
CMD_TABLE_DECLARE(PT)

static uint32_t s_act_runs;
static uint8_t s_act_last;
static uint32_t s_fault_resp;

ROUTER_WRITE(PT, OP_ACT) {
  (void)c, (void)out;
  s_act_runs++;
  s_act_last = *args;
  return NULL;
}

static const router_op_t k_pt_ops[] = {
    ROUTER_ENTRY_W(PT, OP_ACT),
};
ROUTER_MODULE(static pt_router, k_pt_ops)
ROUTER_MODULE_REGISTER(PT_KEY, pt_router)

static void policy_sink(err_h chain, const cmd_req_t* cmd) {
  (void)cmd;
  if (err_find(chain, ERR_DEV_FAULT_RESPONSE) != NULL) {
    s_fault_resp++;
  }
  err_free(sys_device_policy_handle(chain));
}

static err_h make_dev_err(uint8_t id, err_h cause) {
  return ERR_WRAP(cause, ERR_DEV_ID, .id = id);
}

static bool is_suspended(uint8_t id) {
  sys_device_info_t info = {0};
  TEST_ASSERT_NULL(SYS_DEVICE_GET(id, CONTRACT_SYS_DEVICE, OP_INFO, &info));
  return info.suspended != 0;
}

static void store_act(uint32_t id, uint8_t val) {
  const uint8_t img[] = {4, 0, PT_KEY, CMD_DIR_WRITE, PT_OP_ACT, val};
  TEST_ASSERT_NULL(sys_actions_set(id, img, sizeof img));
}

void setUp(void) {
  dev_setup();
  fake_nvs_reset();
  TEST_ASSERT_NULL(nvs_store_init(CONFIG_SYS_ACTIONS_PARTITION));
  TEST_ASSERT_NULL(sys_actions_init());
  err_free(sys_system_leave_safe_state());
  tspy_reset();
  s_act_runs = 0;
  s_act_last = 0;
  s_fault_resp = 0;
  err_set_sink(policy_sink);
}

void tearDown(void) {
  err_set_sink(NULL);
  tspy_reset();
  err_free(sys_system_leave_safe_state());
  dev_teardown();
}

void test_created_gives_default_policy_and_removed_checks_generation(void) {
  sys_device_error_policy_t p;
  TEST_ASSERT_FALSE(sys_device_policy_get(1, &p));
  TEST_ASSERT_FALSE(sys_device_policy_get(SYS_DEVICE_COUNT, &p));

  mk(1);
  TEST_ASSERT_TRUE(sys_device_policy_get(1, &p));
  TEST_ASSERT_EQUAL_UINT8(SYS_DEVICE_IMPORTANCE_LOW, p.importance);
  for (uint32_t i = 0; i < SYS_DEVICE_ERR_LEVELS; i++) {
    TEST_ASSERT_EQUAL_UINT32(0, p.actions[i]);
  }

  /* Stale REMOVED with wrong generation does not clear the policy. */
  TEST_ASSERT_NULL(SYS_EVENT_PUBLISH(SYS_DEVICE_EV_REMOVED, 1, 0, .gen = 250));
  TEST_ASSERT_TRUE(sys_device_policy_get(1, &p));

  /* Out-of-range device event is ignored. */
  TEST_ASSERT_NULL(SYS_EVENT_PUBLISH(SYS_DEVICE_EV_CREATED, SYS_DEVICE_COUNT, 0, .gen = 1));

  TEST_ASSERT_NULL(SYS_DEVICE_SET(1, CONTRACT_SYS_DEVICE, OP_REMOVE));
  TEST_ASSERT_FALSE(sys_device_policy_get(1, &p));
}

void test_set_get_validation_and_router_roundtrip(void) {
  mk(2);
  const sys_device_error_policy_t bad_imp = {.importance = SYS_DEVICE_IMPORTANCE_CRITICAL + 1};
  TEST_ASSERT_ERR_IS(ERR_RANGE, sys_device_policy_set(2, &bad_imp));

  const sys_device_error_policy_t bad_resp = {.importance = SYS_DEVICE_IMPORTANCE_MEDIUM,
                                              .actions = {0, 0, 0xFF000099u, 0}};
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_device_policy_set(2, &bad_resp));

  const sys_device_error_policy_t valid = {.importance = SYS_DEVICE_IMPORTANCE_HIGH,
                                           .actions = {0, SYS_DEVICE_RESPONSE_RESET, SYS_DEVICE_RESPONSE_SUSPEND, 0}};
  TEST_ASSERT_ERR_IS(ERR_DEV_NOT_FOUND, sys_device_policy_set(9, &valid));
  TEST_ASSERT_ERR_IS(ERR_DEV_NOT_FOUND, sys_device_policy_set(SYS_DEVICE_COUNT, &valid));

  /* Router write + read roundtrip and missing device error. */
  uint8_t wr[3 + sizeof(sys_device_policy_entry_t)] = {MODULE_ID_POLICY, CMD_DIR_WRITE, POLICY_OP_POLICY};
  const sys_device_policy_entry_t entry = {.id = 2, .policy = valid};
  memcpy(wr + 3, &entry, sizeof entry);
  uint8_t buf[64];
  cmd_out_t out = {.data = buf, .cap = sizeof buf};
  TEST_ASSERT_NULL(router_route((cmd_in_t){wr, sizeof wr}, &out));

  const uint8_t rd[] = {MODULE_ID_POLICY, CMD_DIR_READ, POLICY_OP_POLICY, 2};
  out.len = 0;
  TEST_ASSERT_NULL(router_route((cmd_in_t){rd, sizeof rd}, &out));
  TEST_ASSERT_EQUAL_UINT32(sizeof(sys_device_policy_entry_t), out.len);
  sys_device_policy_entry_t got;
  memcpy(&got, buf, sizeof got);
  TEST_ASSERT_EQUAL_UINT8(2, got.id);
  TEST_ASSERT_EQUAL_UINT8(SYS_DEVICE_IMPORTANCE_HIGH, got.policy.importance);
  TEST_ASSERT_EQUAL_UINT32(SYS_DEVICE_RESPONSE_RESET, got.policy.actions[1]);
  TEST_ASSERT_EQUAL_UINT32(SYS_DEVICE_RESPONSE_SUSPEND, got.policy.actions[2]);

  const uint8_t rd_miss[] = {MODULE_ID_POLICY, CMD_DIR_READ, POLICY_OP_POLICY, 9};
  out.len = 0;
  err_h e = router_route((cmd_in_t){rd_miss, sizeof rd_miss}, &out);
  TEST_ASSERT_NOT_NULL(e);
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_NOT_FOUND, err_root_tag(e));
  err_free(e);
}

void test_builtin_reset_and_suspend_and_response_failure_guard(void) {
  mk(3);
  const sys_device_error_policy_t p = {
      .importance = SYS_DEVICE_IMPORTANCE_HIGH,
      .actions = {0, SYS_DEVICE_RESPONSE_RESET, SYS_DEVICE_RESPONSE_SUSPEND, 0},
  };
  TEST_ASSERT_NULL(sys_device_policy_set(3, &p));
  tspy_reset();

  /* LOW on HIGH-importance device (sev + importance == ERR_SEV_CRITICAL, not >) does not enter safe state. */
  err_h e_low = make_dev_err(3, ERR_NEW(ERR_POLT_LOW));
  TEST_ASSERT_NULL(sys_device_policy_handle(e_low));
  err_free(e_low);
  host_idle();
  sys_system_safe_reason_e reason = 0xFF;
  uint32_t for_ms = 0;
  sys_system_safe_state_get(&reason, &for_ms);
  TEST_ASSERT_EQUAL_UINT8(0, reason);

  /* MEDIUM -> RESET. */
  err_h e1 = make_dev_err(3, ERR_NEW(ERR_POLT_MED));
  TEST_ASSERT_NULL(sys_device_policy_handle(e1));
  err_free(e1);
  host_idle();
  TEST_ASSERT_EQUAL_STRING("X3 ", tspy_trace);
  TEST_ASSERT_FALSE(is_suspended(3));

  /* Failing RESET reports ERR_DEV_FAULT_RESPONSE once without looping. */
  tspy_fail[3] = FAIL_RESET;
  err_h e_fail = make_dev_err(3, ERR_NEW(ERR_POLT_MED));
  TEST_ASSERT_NULL(sys_device_policy_handle(e_fail));
  err_free(e_fail);
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(1, s_fault_resp);
  tspy_fail[3] = 0;

  /* HIGH -> SUSPEND. */
  tspy_reset();
  err_h e2 = make_dev_err(3, ERR_NEW(ERR_POLT_HIGH));
  TEST_ASSERT_NULL(sys_device_policy_handle(e2));
  err_free(e2);
  host_idle();
  TEST_ASSERT_TRUE(is_suspended(3));
  TEST_ASSERT_EQUAL_STRING("S3 ", tspy_trace);

  /* NULL chain and already-response-failure chain (even wrapping a device error) are ignored. */
  TEST_ASSERT_NULL(sys_device_policy_handle(NULL));
  tspy_reset();
  err_h rf = ERR_WRAP(make_dev_err(3, ERR_NEW(ERR_POLT_MED)), ERR_DEV_FAULT_RESPONSE, .id = 3, .sev = ERR_SEV_MEDIUM,
                      .stage = SYS_DEVICE_FAULT_STAGE_ACTION, .action = 0);
  TEST_ASSERT_NULL(sys_device_policy_handle(rf));
  err_free(rf);
  host_idle();
  TEST_ASSERT_EQUAL_STRING("", tspy_trace);
}

void test_critical_safe_state_once_stored_action_and_self_loop_guard(void) {
  mk(4);
  mk(5);
  const uint32_t act_id = SYS_ACTIONS_ID(SYS_ACTIONS_CLASS_USER, 0x10);
  store_act(act_id, 0x77);
  const sys_device_error_policy_t p = {.importance = SYS_DEVICE_IMPORTANCE_LOW, .actions = {0, 0, 0, act_id}};
  TEST_ASSERT_NULL(sys_device_policy_set(4, &p));
  TEST_ASSERT_NULL(sys_device_policy_set(5, &p));
  tspy_reset();

  err_h chain = make_dev_err(4, make_dev_err(5, ERR_NEW(ERR_POLT_CRIT)));
  TEST_ASSERT_NULL(sys_device_policy_handle(chain));
  err_free(chain);
  host_idle();

  TEST_ASSERT_TRUE(is_suspended(4));
  TEST_ASSERT_TRUE(is_suspended(5));
  TEST_ASSERT_EQUAL_UINT32(2, s_act_runs);
  TEST_ASSERT_EQUAL_HEX8(0x77, s_act_last);
  sys_system_safe_reason_e reason = 0;
  uint32_t for_ms = 0;
  sys_system_safe_state_get(&reason, &for_ms);
  TEST_ASSERT_EQUAL_UINT8(SYS_SYSTEM_SAFE_FAULT, reason);

  /* Failure originating from ERR_ACTION_STEP of `act_id` does not re-queue `act_id`, but another action's step does. */
  TEST_ASSERT_NULL(sys_system_leave_safe_state());
  const sys_device_error_policy_t p_hi = {.importance = SYS_DEVICE_IMPORTANCE_MEDIUM, .actions = {0, 0, act_id, 0}};
  TEST_ASSERT_NULL(sys_device_policy_set(4, &p_hi));
  s_act_runs = 0;
  err_h own = make_dev_err(4, ERR_WRAP(ERR_NEW(ERR_POLT_HIGH), ERR_ACTION_STEP, .id = act_id, .step = 0));
  TEST_ASSERT_NULL(sys_device_policy_handle(own));
  err_free(own);
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(0, s_act_runs);

  err_h other = make_dev_err(4, ERR_WRAP(ERR_NEW(ERR_POLT_HIGH), ERR_ACTION_STEP, .id = act_id + 1u, .step = 0));
  TEST_ASSERT_NULL(sys_device_policy_handle(other));
  err_free(other);
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(1, s_act_runs);
}

void test_walk_stops_dedup_missing_device_and_importance_critical(void) {
  mk(6);
  mk(7);
  const uint32_t act_low = SYS_ACTIONS_ID(SYS_ACTIONS_CLASS_USER, 0x33);
  const uint32_t act_hi = SYS_ACTIONS_ID(SYS_ACTIONS_CLASS_USER, 0x44);
  store_act(act_low, 0x11);
  store_act(act_hi, 0x22);

  const sys_device_error_policy_t p_none = {.importance = SYS_DEVICE_IMPORTANCE_NONE,
                                            .actions = {0, 0, SYS_DEVICE_RESPONSE_SUSPEND, 0}};
  const sys_device_error_policy_t p_crit = {.importance = SYS_DEVICE_IMPORTANCE_CRITICAL,
                                            .actions = {act_low, 0, act_hi, 0}};
  TEST_ASSERT_NULL(sys_device_policy_set(6, &p_none));
  TEST_ASSERT_NULL(sys_device_policy_set(7, &p_crit));

  /* IMPORTANCE_NONE stops walk before dev 7. */
  err_h c1 = make_dev_err(6, make_dev_err(7, ERR_NEW(ERR_POLT_HIGH)));
  TEST_ASSERT_NULL(sys_device_policy_handle(c1));
  err_free(c1);
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(0, s_act_runs);

  /* ERR_REMOTE stops walk before dev 7. */
  err_h c2 = ERR_WRAP(make_dev_err(7, ERR_NEW(ERR_POLT_HIGH)), ERR_REMOTE, .board = 2, .seq = 1);
  TEST_ASSERT_NULL(sys_device_policy_handle(c2));
  err_free(c2);
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(0, s_act_runs);

  /* Same device appearing twice in one chain runs once; IMPORTANCE_CRITICAL admits LOW. */
  err_h c3 = make_dev_err(7, make_dev_err(7, ERR_NEW(ERR_POLT_HIGH)));
  TEST_ASSERT_NULL(sys_device_policy_handle(c3));
  err_free(c3);
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(1, s_act_runs);
  TEST_ASSERT_EQUAL_HEX8(0x22, s_act_last);

  err_h c4 = make_dev_err(7, ERR_NEW(ERR_POLT_LOW));
  TEST_ASSERT_NULL(sys_device_policy_handle(c4));
  err_free(c4);
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(2, s_act_runs);
  TEST_ASSERT_EQUAL_HEX8(0x11, s_act_last);

  /* CRITICAL above any device and CRITICAL on missing device both trigger safe state. */
  err_h c5 = ERR_WRAP(make_dev_err(7, ERR_NEW(ERR_POLT_HIGH)), ERR_POLT_CRIT);
  TEST_ASSERT_NULL(sys_device_policy_handle(c5));
  err_free(c5);
  host_idle();
  TEST_ASSERT_TRUE(is_suspended(7));
  TEST_ASSERT_NULL(sys_system_leave_safe_state());

  err_h c6 = make_dev_err(30, ERR_NEW(ERR_POLT_CRIT));
  TEST_ASSERT_NULL(sys_device_policy_handle(c6));
  err_free(c6);
  host_idle();
  TEST_ASSERT_TRUE(is_suspended(7));
}

void test_a_critical_error_reaches_the_safe_state_with_the_queue_full(void) {
  mk(8);
  const uint32_t act = SYS_ACTIONS_ID(SYS_ACTIONS_CLASS_USER, 0x55);
  store_act(act, 0x33);
  const sys_device_error_policy_t p = {.importance = SYS_DEVICE_IMPORTANCE_CRITICAL, .actions = {act, 0, 0, 0}};
  TEST_ASSERT_NULL(sys_device_policy_set(8, &p));
  bool full = false;
  for (uint32_t i = 0; i < 200 && !full; i++) { /* the policy's task does not run meanwhile */
    err_h low = make_dev_err(8, ERR_NEW(ERR_POLT_LOW));
    err_h e = sys_device_policy_handle(low);
    full = e != NULL;
    err_free(e);
    err_free(low);
  }
  TEST_ASSERT_TRUE(full);

  err_h crit = make_dev_err(8, ERR_NEW(ERR_POLT_CRIT));
  err_free(sys_device_policy_handle(crit));
  err_free(crit);

  TEST_ASSERT_TRUE(sys_device_safe());
  host_idle();
  TEST_ASSERT_TRUE(is_suspended(8));
}
