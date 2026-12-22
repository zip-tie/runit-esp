/**
 * @file test_lifecycle.c
 * @brief CREATE and REMOVE (sys_data_provider.c): the type found by its number, the cfg's size, a taken ID and a full
 *        table refused; the driver's struct zeroed, its port named and in the data matrix, its state bits; a driver's
 *        failed create() and a data matrix that refuses the port leave nothing; REMOVE takes the port out of the data
 *        matrix and then the driver, refuses a SYSTEM one; LIST in slot order, a provider's state, and the deferred
 *        CREATED / REMOVED / UP / DOWN events.
 */
#include "host_err.h"
#include "provtest.h"

void setUp(void) {
  prov_setup();
}

void tearDown(void) {
  prov_teardown();
}

void test_create_makes_the_provider_and_publishes_created(void) {
  TEST_ASSERT_NULL(mk_a(5, SYS_DATA_PROVIDER_STATE_WIRED | SYS_DATA_PROVIDER_STATE_FRAMED));
  TEST_ASSERT_EQUAL_STRING("C5 c5 ", tprov_trace);
  TEST_ASSERT_EQUAL_UINT8(0, tprov_seen[5].created_state);  // not SYSTEM
  TEST_ASSERT_EQUAL_HEX16(port_of(5), tprov_seen[5].self->base.port.id);
  TEST_ASSERT_EQUAL_HEX8(SYS_DATA_PROVIDER_STATE_WIRED | SYS_DATA_PROVIDER_STATE_FRAMED, sys_data_provider_state(5));
  TEST_ASSERT_EQUAL_UINT32(0, s_prov_events.count);  // deferred
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(1, s_prov_events.count);
  assert_ev(0, SYS_DATA_PROVIDER_EV_CREATED, 5, 2);
  TEST_ASSERT_EQUAL_UINT8(TPA, host_event(&s_prov_events, 0)->data[0]);
  TEST_ASSERT_EQUAL_HEX8(SYS_DATA_PROVIDER_STATE_WIRED | SYS_DATA_PROVIDER_STATE_FRAMED,
                         host_event(&s_prov_events, 0)->data[1]);
}

void test_create_finds_each_registered_type(void) {
  TEST_ASSERT_NULL(mk_b(6));
  TEST_ASSERT_NULL(mk_a(7, 0));
  sys_data_provider_row_t rows[CONFIG_SYS_DATA_PROVIDER_MAX];
  TEST_ASSERT_EQUAL_UINT32(2, list(rows));
  TEST_ASSERT_EQUAL_UINT8(6, rows[0].id);
  TEST_ASSERT_EQUAL_UINT8(TPB, rows[0].type);
  TEST_ASSERT_EQUAL_HEX8(SYS_DATA_PROVIDER_STATE_WIRED, rows[0].state);
  TEST_ASSERT_EQUAL_UINT8(7, rows[1].id);
  TEST_ASSERT_EQUAL_UINT8(TPA, rows[1].type);
  TEST_ASSERT_EQUAL_HEX8(0, rows[1].state);
}

void test_create_refuses_an_unknown_type(void) {
  const tpa_cfg_t cfg = {0};
  err_h e = sys_data_provider_create(5, 0xE7, false, &cfg, sizeof cfg);
  TEST_ASSERT_NOT_NULL(e);
  TEST_ASSERT_EQUAL_HEX32(ERR_PROV_TYPE_UNKNOWN, err_tag(e));
  TEST_ASSERT_EQUAL_UINT8(0xE7, ERR_DATA(e, ERR_PROV_TYPE_UNKNOWN)->type);
  err_free(e);
  TEST_ASSERT_EQUAL_STRING("", tprov_trace);
  TEST_ASSERT_FALSE(listed(5));
}

void test_create_refuses_a_cfg_of_another_size(void) {
  const uint8_t cfg[4] = {0};
  assert_bad_len(3, sizeof(tpa_cfg_t), sys_data_provider_create(5, TPA, false, cfg, 3));
  assert_bad_len(2, sizeof(tpb_cfg_t), sys_data_provider_create(5, TPB, false, cfg, 2));
  assert_bad_len(4, sizeof(tpb_cfg_t), sys_data_provider_create(5, TPB, false, cfg, 4));
  TEST_ASSERT_EQUAL_STRING("", tprov_trace);
  TEST_ASSERT_FALSE(listed(5));
}

void test_create_refuses_a_taken_id(void) {
  TEST_ASSERT_NULL(mk_a(5, SYS_DATA_PROVIDER_STATE_WIRED));
  tprov_trace[0] = '\0';
  assert_prov_err(ERR_PROV_ID_TAKEN, 5, mk_b(5));
  TEST_ASSERT_EQUAL_STRING("", tprov_trace);
  sys_data_provider_row_t rows[CONFIG_SYS_DATA_PROVIDER_MAX];
  TEST_ASSERT_EQUAL_UINT32(1, list(rows));
  TEST_ASSERT_EQUAL_UINT8(TPA, rows[0].type);  // the first one is untouched
}

void test_create_refuses_past_the_table(void) {
  for (uint8_t i = 0; i < CONFIG_SYS_DATA_PROVIDER_MAX; i++) {
    TEST_ASSERT_NULL(mk_a((uint8_t)(10 + i), 0));
  }
  err_h e = mk_a(200, 0);
  TEST_ASSERT_NOT_NULL(e);
  TEST_ASSERT_EQUAL_HEX32(ERR_FULL, err_tag(e));
  TEST_ASSERT_EQUAL_UINT16(CONFIG_SYS_DATA_PROVIDER_MAX, ERR_DATA(e, ERR_FULL)->max);
  err_free(e);
  TEST_ASSERT_FALSE(listed(200));
  TEST_ASSERT_NULL(sys_data_provider_remove(10 + CONFIG_SYS_DATA_PROVIDER_MAX - 1));  // the last slot is free again
  TEST_ASSERT_NULL(mk_a(200, 0));
}

void test_a_failed_create_leaves_nothing(void) {
  const tpa_cfg_t cfg = {.state = SYS_DATA_PROVIDER_STATE_UP, .fail = 1};
  err_h e = sys_data_provider_create(5, TPA, false, &cfg, sizeof cfg);
  TEST_ASSERT_NOT_NULL(e);
  TEST_ASSERT_EQUAL_HEX32(ERR_PROV_ID, err_tag(e));
  TEST_ASSERT_EQUAL_UINT8(5, ERR_DATA(e, ERR_PROV_ID)->provider);
  TEST_ASSERT_EQUAL_HEX32(ERR_T_LOW, err_tag(err_cause(e)));
  TEST_ASSERT_EQUAL_UINT8(5, ERR_DATA(err_cause(e), ERR_T_LOW)->a);
  err_free(e);
  TEST_ASSERT_EQUAL_STRING("C5 c5 ", tprov_trace);  // the driver made nothing: no remove
  TEST_ASSERT_FALSE(listed(5));
  TEST_ASSERT_EQUAL_HEX8(0, sys_data_provider_state(5));
  TEST_ASSERT_FALSE(send(5, 0, (const uint8_t*)"x", 1));  // no port
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(0, s_prov_events.count);
  TEST_ASSERT_NULL(mk_a(5, 0));  // its ID and slot are free
}

void test_a_port_the_data_matrix_refuses_undoes_the_driver(void) {
  data_matrix_port_t squatter = {.id = port_of(5), .in = probe_in};
  TEST_ASSERT_NULL(data_matrix_register(&squatter));
  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, mk_a(5, SYS_DATA_PROVIDER_STATE_UP));
  TEST_ASSERT_EQUAL_STRING("C5 c5 X5 ", tprov_trace);
  TEST_ASSERT_FALSE(listed(5));
  TEST_ASSERT_EQUAL_HEX8(0, sys_data_provider_state(5));
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(0, s_prov_events.count);
  TEST_ASSERT_NULL(data_matrix_unregister(&squatter));
  TEST_ASSERT_NULL(mk_a(5, 0));
}

void test_a_slot_used_again_is_zeroed(void) {
  TEST_ASSERT_NULL(mk_a(5, 0));
  tprov_seen[5].self->value = 9;
  TEST_ASSERT_NULL(sys_data_provider_remove(5));
  TEST_ASSERT_NULL(mk_a(6, 0));  // the same slot
  TEST_ASSERT_EQUAL_PTR(tprov_seen[5].self, tprov_seen[6].self);
  TEST_ASSERT_FALSE(tprov_seen[6].dirty);
  TEST_ASSERT_EQUAL_HEX16(port_of(6), tprov_seen[6].self->base.port.id);
}

void test_remove_takes_the_port_out_then_the_driver(void) {
  TEST_ASSERT_NULL(mk_a(5, SYS_DATA_PROVIDER_STATE_UP));
  const data_matrix_link_t to5 = {.from = s_probe.id, .to = port_of(5)};
  TEST_ASSERT_NULL(data_matrix_connect(&to5));
  host_idle();
  host_events_clear(&s_prov_events);
  tprov_trace[0] = '\0';
  TEST_ASSERT_NULL(sys_data_provider_remove(5));
  TEST_ASSERT_EQUAL_STRING("X5 ", tprov_trace);
  TEST_ASSERT_FALSE(listed(5));
  TEST_ASSERT_EQUAL_HEX8(0, sys_data_provider_state(5));
  TEST_ASSERT_FALSE(send(5, 0, (const uint8_t*)"x", 1));  // the port is gone
  TEST_ASSERT_FALSE(data_matrix_linked(&s_probe));         // and its links with it
  TEST_ASSERT_EQUAL_UINT32(0, tprov_seen[5].ins);
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(1, s_prov_events.count);
  assert_ev(0, SYS_DATA_PROVIDER_EV_REMOVED, 5, 1);
  TEST_ASSERT_EQUAL_UINT8(TPA, host_event(&s_prov_events, 0)->data[0]);
}

void test_remove_refuses_one_that_is_not_there(void) {
  assert_prov_err(ERR_PROV_NOT_FOUND, 5, sys_data_provider_remove(5));
  TEST_ASSERT_NULL(mk_a(5, 0));
  TEST_ASSERT_NULL(sys_data_provider_remove(5));
  tprov_trace[0] = '\0';
  assert_prov_err(ERR_PROV_NOT_FOUND, 5, sys_data_provider_remove(5));
  TEST_ASSERT_EQUAL_STRING("", tprov_trace);
}

void test_a_system_provider_is_never_removed(void) {
  const tpa_cfg_t cfg = {.state = SYS_DATA_PROVIDER_STATE_WIRED};
  TEST_ASSERT_NULL(sys_data_provider_create(40, TPA, true, &cfg, sizeof cfg));
  s_kept++;
  TEST_ASSERT_EQUAL_HEX8(SYS_DATA_PROVIDER_STATE_SYSTEM, tprov_seen[40].created_state);  // before its create()
  TEST_ASSERT_EQUAL_HEX8(SYS_DATA_PROVIDER_STATE_SYSTEM | SYS_DATA_PROVIDER_STATE_WIRED, sys_data_provider_state(40));
  tprov_trace[0] = '\0';
  assert_prov_err(ERR_PROV_SYSTEM, 40, sys_data_provider_remove(40));
  TEST_ASSERT_EQUAL_STRING("", tprov_trace);
  TEST_ASSERT_TRUE(listed(40));
  TEST_ASSERT_TRUE(send(40, 0, (const uint8_t*)"x", 1));  // its port stays
}

void test_the_wrappers_make_system_and_runtime_providers(void) {
  const tpa_cfg_t cfg = {0};
  TEST_ASSERT_NULL(sys_data_provider_create_system(41, TPA, &cfg, sizeof cfg));
  s_kept++;
  TEST_ASSERT_EQUAL_HEX8(SYS_DATA_PROVIDER_STATE_SYSTEM, sys_data_provider_state(41));
  assert_prov_err(ERR_PROV_SYSTEM, 41, sys_data_provider_remove_runtime(41));
  TEST_ASSERT_NULL(sys_data_provider_create_runtime(5, TPA, &cfg, sizeof cfg));
  TEST_ASSERT_EQUAL_HEX8(0, sys_data_provider_state(5));
  TEST_ASSERT_TRUE(listed(5));
  TEST_ASSERT_NULL(sys_data_provider_remove_runtime(5));
  TEST_ASSERT_FALSE(listed(5));
  assert_bad_len(1, sizeof cfg, sys_data_provider_create_runtime(5, TPA, &cfg, 1));
}

void test_list_is_in_slot_order(void) {
  TEST_ASSERT_NULL(mk_a(1, 0));
  TEST_ASSERT_NULL(mk_b(2));
  TEST_ASSERT_NULL(mk_a(3, SYS_DATA_PROVIDER_STATE_UP));
  TEST_ASSERT_NULL(sys_data_provider_remove(2));
  TEST_ASSERT_NULL(mk_a(9, 0));  // the first free slot: 2's
  sys_data_provider_row_t rows[CONFIG_SYS_DATA_PROVIDER_MAX];
  TEST_ASSERT_EQUAL_UINT32(3 + s_kept, list(rows));
  TEST_ASSERT_EQUAL_UINT8(1, rows[s_kept + 0].id);
  TEST_ASSERT_EQUAL_UINT8(9, rows[s_kept + 1].id);
  TEST_ASSERT_EQUAL_UINT8(TPA, rows[s_kept + 1].type);
  TEST_ASSERT_EQUAL_UINT8(3, rows[s_kept + 2].id);
  TEST_ASSERT_EQUAL_HEX8(SYS_DATA_PROVIDER_STATE_UP, rows[s_kept + 2].state);
}

void test_state_is_0_for_none(void) {
  TEST_ASSERT_EQUAL_HEX8(0, sys_data_provider_state(77));
  TEST_ASSERT_NULL(mk_a(77, SYS_DATA_PROVIDER_STATE_FRAMED));
  TEST_ASSERT_NULL(mk_a(78, SYS_DATA_PROVIDER_STATE_WIRED));
  TEST_ASSERT_EQUAL_HEX8(SYS_DATA_PROVIDER_STATE_FRAMED, sys_data_provider_state(77));
  TEST_ASSERT_EQUAL_HEX8(SYS_DATA_PROVIDER_STATE_WIRED, sys_data_provider_state(78));
  TEST_ASSERT_EQUAL_HEX8(0, sys_data_provider_state(79));
}

void test_set_up_publishes_up_and_down_on_a_change_only(void) {
  TEST_ASSERT_NULL(mk_a(5, SYS_DATA_PROVIDER_STATE_WIRED));
  host_idle();
  host_events_clear(&s_prov_events);
  sys_data_provider_t* p = &tprov_seen[5].self->base;
  sys_data_provider_set_up(p, true);
  TEST_ASSERT_EQUAL_HEX8(SYS_DATA_PROVIDER_STATE_WIRED | SYS_DATA_PROVIDER_STATE_UP, sys_data_provider_state(5));
  sys_data_provider_set_up(p, true);
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(1, s_prov_events.count);
  assert_ev(0, SYS_DATA_PROVIDER_EV_UP, 5, 0);
  sys_data_provider_set_up(p, false);
  TEST_ASSERT_EQUAL_HEX8(SYS_DATA_PROVIDER_STATE_WIRED, sys_data_provider_state(5));
  sys_data_provider_set_up(p, false);
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(2, s_prov_events.count);
  assert_ev(1, SYS_DATA_PROVIDER_EV_DOWN, 5, 0);
}

void test_a_provider_made_up_publishes_down_first(void) {
  TEST_ASSERT_NULL(mk_a(5, SYS_DATA_PROVIDER_STATE_UP));
  host_idle();
  host_events_clear(&s_prov_events);
  sys_data_provider_t* p = &tprov_seen[5].self->base;
  sys_data_provider_set_up(p, true);  // already up: no event
  sys_data_provider_set_up(p, false);
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(1, s_prov_events.count);
  assert_ev(0, SYS_DATA_PROVIDER_EV_DOWN, 5, 0);
}

/* ---- one CREATE or REMOVE at a time ------------------------------------------------------------------------------ */

static void create_task(void* arg) {
  (void)arg;
  TEST_ASSERT_NULL(mk_a(5, 0));
  vTaskDelete(NULL);
}

/** @brief Starts a task whose CREATE of 5 is in the driver's create(), waiting 20 ms. */
static void start_slow_create(void) {
  tprov_seen[5].create_ms = 20;
  TaskHandle_t h = NULL;
  TEST_ASSERT_EQUAL(pdPASS, xTaskCreate(create_task, "create", 4096, NULL, 5, &h));
  host_idle();
  TEST_ASSERT_EQUAL_STRING("C5 ", tprov_trace);
}

void test_a_create_waits_for_the_create_in_flight(void) {
  start_slow_create();
  assert_prov_err(ERR_PROV_ID_TAKEN, 5, mk_b(5));  // after the first one is made
  TEST_ASSERT_EQUAL_STRING("C5 c5 ", tprov_trace);
  sys_data_provider_row_t rows[CONFIG_SYS_DATA_PROVIDER_MAX];
  TEST_ASSERT_EQUAL_UINT32(1 + s_kept, list(rows));
}

void test_a_remove_waits_for_the_create_in_flight(void) {
  start_slow_create();
  TEST_ASSERT_NULL(sys_data_provider_remove(5));
  TEST_ASSERT_EQUAL_STRING("C5 c5 X5 ", tprov_trace);
  TEST_ASSERT_FALSE(listed(5));
}
