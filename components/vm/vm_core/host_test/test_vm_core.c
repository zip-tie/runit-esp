/**
 * @file test_vm_core.c
 * @brief Host tests of vm_core: router, fail-closed loader, run modes, enables and ENO, episode error reporting,
 *        program clock, objects/accessors, change windows, hooks, telemetry, retained values, safe state and fault.
 */
#include "sys_device.h"
#include "kconfig/vm_core.h"
#include "nvs_store.h"
#include "sys_actions.h"
#include "sys_system.h"
#include "sys_system_events.h"
#include "vm_blocks.h"
#include "vm_host.h"

/* ---- test blocks ----------------------------------------------------------------------------------------------- */

static void blk_copy(vm_block_h b) {
  if (!vm_block_is_enabled(b)) {
    vm_block_set_eno(b, false);
    return;
  }
  float v = 0.0f;
  if (!vm_block_check(b, VM_BLOCK_GET_PARAM(v, b, 0, 0.0f)) ||
      !vm_block_check(b, VM_OBJ_SET_SCALAR(v, vm_block_get_outputs(b)[0]))) {
    vm_block_set_eno(b, false);
    return;
  }
  vm_block_set_eno(b, true);
}
VM_BLOCK_TYPE_DEFINE(T_COPY, 60, .run = blk_copy, .max_in = 1, .min_q = 1, .max_q = 1, .required_in = 0x1u);

static void blk_fail(vm_block_h b) {
  float v = 0.0f;
  if (!vm_block_check(b, VM_BLOCK_GET_PARAM(v, b, 0, 0.0f))) {
    return;
  }
  if (v > 0.0f) {
    vm_block_report_error(ERR_NEW(ERR_BAD_ARG), b);
    vm_block_set_eno(b, false);
    return;
  }
  vm_block_set_eno(b, true);
}
VM_BLOCK_TYPE_DEFINE(T_FAIL, 61, .run = blk_fail, .max_in = 1, .required_in = 0x1u);

static void blk_clock(vm_block_h b) {
  const uint32_t now = (uint32_t)vm_now_ms();
  (void)vm_block_check(b, VM_OBJ_SET_SCALAR(now, vm_block_get_outputs(b)[0]));
}
VM_BLOCK_TYPE_DEFINE(T_CLOCK, 62, .run = blk_clock, .min_q = 1, .max_q = 1);

/** Adds the low 7 bits of its state to its output on every pass; the top bit is its own: it ran. 127 is refused. */
static void blk_step(vm_block_h b) {
  uint8_t* state = vm_block_get_custom_data(b);
  float sum = 0.0f;
  memcpy(&sum, vm_block_get_outputs(b)[0]->payload, sizeof sum);
  sum += (float)(*state & 0x7Fu);
  *state |= 0x80u;
  (void)vm_block_check(b, VM_OBJ_SET_SCALAR(sum, vm_block_get_outputs(b)[0]));
}
static bool step_ok(vm_block_h b) {
  return (*(const uint8_t*)vm_block_get_custom_data(b) & 0x7Fu) != 127u;
}
VM_BLOCK_TYPE_DEFINE(T_STEP, 63, .run = blk_step, .check = step_ok, .min_q = 1, .max_q = 1, .state_len = 1);

static uint32_t s_action;
err_h sys_actions_request(uint32_t id, bool urgent) {
  (void)urgent;
  s_action = id;
  return NULL;
}

/* ---- helpers --------------------------------------------------------------------------------------------------- */

static uint16_t copy(vmh_prog_t* p, uint16_t in_acc, uint16_t out) {
  const vmh_blk_t b = {.type = T_COPY, .nin = 1, .in = {in_acc}, .nout = 1, .out = {out}};
  return vmh_block(p, &b);
}

static void prog_copy(vmh_prog_t* p, uint16_t* a, uint16_t* b) {
  vmh_init(p);
  *a = vmh_f(p, 3.0f);
  *b = vmh_f(p, 0.0f);
  copy(p, vmh_pin(p, *a), *b);
}

void setUp(void) {
  vmh_clean();
  s_action = 0;
}

void tearDown(void) {
  err_free(vmh_op(VM_OP_RESET, NULL, 0));
  host_ms(VMH_NOTICE_MS);
}

/* ---- router and load ------------------------------------------------------------------------------------------- */

void test_status_with_no_program(void) {
  const vm_wire_status_t s = vmh_status();
  TEST_ASSERT_EQUAL_UINT8(VM_RUN_STOPPED, s.mode);
  TEST_ASSERT_EQUAL_UINT8(VM_LOAD_EMPTY, s.load_state);
  TEST_ASSERT_EQUAL_UINT8(0, s.ready);
  TEST_ASSERT_EQUAL_UINT16(0xFFFFu, s.next_block);
}

void test_a_pass_copies_and_a_runtime_write_lands_at_the_next_pass(void) {
  vmh_prog_t p;
  uint16_t a, b;
  prog_copy(&p, &a, &b);
  vmh_start_scan(&p);
  TEST_ASSERT_EQUAL_UINT8(1, vmh_status().ready);
  TEST_ASSERT_EQUAL_FLOAT(0.0f, vmh_get_f(b, 0));

  vmh_pass();
  TEST_ASSERT_EQUAL_FLOAT(3.0f, vmh_get_f(b, 0));

  TEST_ASSERT_NULL(vmh_write_f(a, 5.0f));
  TEST_ASSERT_EQUAL_FLOAT(3.0f, vmh_get_f(a, 0));
  vmh_pass();
  TEST_ASSERT_EQUAL_FLOAT(5.0f, vmh_get_f(b, 0));
}

void test_a_fixed_frame_of_another_size_is_bad_len_and_changes_nothing(void) {
  vmh_prog_t p;
  uint16_t a, b;
  prog_copy(&p, &a, &b);
  vmh_start_scan(&p);

  TEST_ASSERT_EQUAL_UINT32(ERR_CMD_BAD_LEN, vmh_tag(vmh_op(VM_OP_EXEC, NULL, 0)));
  const uint8_t two[2] = {VM_EXEC_RESET, 0};
  TEST_ASSERT_EQUAL_UINT32(ERR_CMD_BAD_LEN, vmh_tag(vmh_op(VM_OP_EXEC, two, sizeof two)));
  const uint16_t factor_only = 4;
  TEST_ASSERT_EQUAL_UINT32(ERR_CMD_BAD_LEN, vmh_tag(vmh_op(VM_OP_SPEED, &factor_only, sizeof factor_only)));
  TEST_ASSERT_EQUAL_UINT32(ERR_CMD_BAD_LEN, vmh_tag(vmh_op(VM_OP_OPEN, two, sizeof two)));

  const vm_wire_status_t s = vmh_status();
  TEST_ASSERT_EQUAL_UINT16(1, s.slowdown);
  TEST_ASSERT_EQUAL_UINT8(VM_LOAD_OPEN, s.load_state);
  TEST_ASSERT_EQUAL_UINT8(1, s.ready);
}

void test_a_frame_short_of_its_head_keeps_the_program_a_cut_record_discards_it(void) {
  const vm_wire_open_t open = {.obj_cnt = 1, .acc_cnt = 0, .blk_cnt = 1, .total_size = VMH_ARENA};
  TEST_ASSERT_NULL(vmh_op(VM_OP_OPEN, &open, sizeof open));

  const uint8_t five[5] = {0};
  TEST_ASSERT_EQUAL_UINT32(ERR_CMD_BAD_LEN, vmh_tag(vmh_op(VM_OP_ADD_BLOCK, five, sizeof five)));
  TEST_ASSERT_EQUAL_INT(VM_LOAD_OPEN, vm_loader_state());

  const uint8_t cut[4] = {1, 0, 0, 1};
  err_h e = vmh_op(VM_OP_ADD_OBJECTS, cut, sizeof cut);
  TEST_ASSERT_NOT_NULL(err_find(e, ERR_VM_LOAD_ABORTED));
  TEST_ASSERT_TRUE(vmh_has(e, ERR_CMD_BAD_LEN));
  TEST_ASSERT_EQUAL_INT(VM_LOAD_EMPTY, vm_loader_state());
}

void test_a_program_missing_a_slot_is_discarded_at_its_first_start(void) {
  vmh_prog_t p;
  uint16_t a, b;
  prog_copy(&p, &a, &b);
  p.blks++;
  TEST_ASSERT_NULL(vmh_load(&p));
  TEST_ASSERT_EQUAL_UINT8(0, vmh_status().ready);

  err_h e = vmh_exec(VM_EXEC_SCAN_MODE);
  TEST_ASSERT_NOT_NULL(err_find(e, ERR_VM_LOAD_ABORTED));
  TEST_ASSERT_TRUE(vmh_has(e, ERR_VM_LOAD_INCOMPLETE));
  TEST_ASSERT_EQUAL_INT(VM_LOAD_EMPTY, vm_loader_state());
}

void test_an_arena_over_the_limit_is_too_big(void) {
  vmh_prog_t p;
  uint16_t a, b;
  prog_copy(&p, &a, &b);
  p.arena = CONFIG_VM_STORE_MAX_POOL + 1u;
  TEST_ASSERT_TRUE(vmh_has(vmh_load(&p), ERR_VM_LOAD_TOO_BIG));
  TEST_ASSERT_EQUAL_INT(VM_LOAD_EMPTY, vm_loader_state());
}

void test_subscribe_over_the_limit_is_range_a_cut_list_bad_len(void) {
  uint8_t over[1] = {CONFIG_VM_SUB_MAX_SUBSCRIBERS + 1};
  TEST_ASSERT_EQUAL_UINT32(ERR_RANGE, vmh_tag(vmh_op(VM_OP_SUBSCRIBE, over, sizeof over)));
  const uint8_t cut[3] = {2, 0, 0};
  TEST_ASSERT_EQUAL_UINT32(ERR_CMD_BAD_LEN, vmh_tag(vmh_op(VM_OP_SUBSCRIBE, cut, sizeof cut)));
  TEST_ASSERT_EQUAL_UINT16(0, vm_sub_count());
}

void test_a_load_op_while_running_is_refused_and_the_program_stays(void) {
  vmh_prog_t p;
  uint16_t a, b;
  prog_copy(&p, &a, &b);
  TEST_ASSERT_NULL(vmh_load(&p));
  TEST_ASSERT_NULL(vmh_exec(VM_EXEC_NORMAL_MODE));
  host_ms(VMH_NOTICE_MS);

  vmh_prog_t more;
  vmh_init(&more);
  (void)vmh_f(&more, 1.0f);
  err_h e = vmh_op(VM_OP_ADD_OBJECTS, more.frame[0].data, more.frame[0].len);
  TEST_ASSERT_TRUE(vmh_has(e, ERR_VM_LOAD_RUNNING));
  TEST_ASSERT_EQUAL_INT(VM_LOAD_OPEN, vm_loader_state());
  TEST_ASSERT_EQUAL_INT(VM_RUN_RUNNING, vm_exec_mode());
  TEST_ASSERT_EQUAL_FLOAT(3.0f, vmh_get_f(b, 0));
}

void test_a_step_over_the_limit_changes_no_speed(void) {
  const vm_wire_speed_t bad = {.factor = 3, .step_ms = 60001};
  TEST_ASSERT_TRUE(vmh_has(vmh_op(VM_OP_SPEED, &bad, sizeof bad), ERR_RANGE));
  TEST_ASSERT_EQUAL_UINT16(1, vmh_status().slowdown);
  TEST_ASSERT_EQUAL_UINT16(10, vm_clock_step_ms());
}

void test_a_side_the_op_lacks_and_an_unknown_op_are_refused(void) {
  TEST_ASSERT_TRUE(vmh_has(vmh_op(VM_OP_STATUS, NULL, 0), ERR_CMD_DIRECTION));
  err_h e = vmh_op(0x20, NULL, 0);
  TEST_ASSERT_NOT_NULL(e);
  err_free(e);
}

/* ---- run modes ------------------------------------------------------------------------------------------------- */

void test_normal_mode_runs_a_pass_a_period_pause_holds_resume_goes_on(void) {
  vmh_prog_t p;
  uint16_t a, b;
  prog_copy(&p, &a, &b);
  TEST_ASSERT_NULL(vmh_load(&p));
  TEST_ASSERT_NULL(vmh_exec(VM_EXEC_NORMAL_MODE));
  host_ms(VMH_NOTICE_MS);
  uint32_t c = vm_exec_pass_count();
  TEST_ASSERT_TRUE(c > 0);
  host_ms(5u * VM_CLOCK_PASS_MS);
  TEST_ASSERT_EQUAL_UINT32(c + 5u, vm_exec_pass_count());

  TEST_ASSERT_NULL(vmh_exec(VM_EXEC_PAUSE));
  host_ms(VMH_NOTICE_MS);
  c = vm_exec_pass_count();
  host_ms(5u * VM_CLOCK_PASS_MS);
  TEST_ASSERT_EQUAL_UINT32(c, vm_exec_pass_count());

  TEST_ASSERT_NULL(vmh_exec(VM_EXEC_RESUME));
  host_ms(VMH_NOTICE_MS);
  TEST_ASSERT_TRUE(vm_exec_pass_count() > c);
}

void test_slow_motion_stretches_the_passes(void) {
  vmh_prog_t p;
  uint16_t a, b;
  prog_copy(&p, &a, &b);
  const vm_wire_speed_t slow = {.factor = 4, .step_ms = 10};
  TEST_ASSERT_NULL(vmh_op(VM_OP_SPEED, &slow, sizeof slow));
  TEST_ASSERT_NULL(vmh_load(&p));
  TEST_ASSERT_NULL(vmh_exec(VM_EXEC_NORMAL_MODE));
  host_ms(VMH_NOTICE_MS);
  const uint32_t c = vm_exec_pass_count();
  host_ms(40u * VM_CLOCK_PASS_MS);
  TEST_ASSERT_EQUAL_UINT32(c + 10u, vm_exec_pass_count());
}

void test_block_mode_runs_one_block_per_next(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t a = vmh_f(&p, 1.0f), b = vmh_f(&p, 0.0f), c = vmh_f(&p, 0.0f);
  copy(&p, vmh_pin(&p, a), b);
  copy(&p, vmh_pin(&p, b), c);
  TEST_ASSERT_NULL(vmh_load(&p));
  TEST_ASSERT_NULL(vmh_exec(VM_EXEC_BLOCK_MODE));
  host_ms(VMH_NOTICE_MS);
  TEST_ASSERT_EQUAL_UINT16(0, vmh_status().next_block);

  TEST_ASSERT_NULL(vmh_exec(VM_EXEC_NEXT));
  host_ms(VMH_NOTICE_MS);
  TEST_ASSERT_EQUAL_FLOAT(1.0f, vmh_get_f(b, 0));
  TEST_ASSERT_EQUAL_FLOAT(0.0f, vmh_get_f(c, 0));
  TEST_ASSERT_EQUAL_UINT16(1, vmh_status().next_block);

  TEST_ASSERT_NULL(vmh_exec(VM_EXEC_NEXT));
  host_ms(VMH_NOTICE_MS);
  TEST_ASSERT_EQUAL_FLOAT(1.0f, vmh_get_f(c, 0));
}

/* ---- parameters of the running program -------------------------------------------------------------------------- */

static const uint8_t k_step_bits = 0x7Fu;

/** Blocks that add 1 on every pass, each to a value of its own. */
static void prog_steps(vmh_prog_t* p, uint16_t* sums, uint16_t n) {
  static const uint8_t k_one = 1;
  vmh_init(p);
  for (uint16_t i = 0; i < n; i++) {
    sums[i] = vmh_f(p, 0.0f);
    const vmh_blk_t b = {.type = T_STEP, .nout = 1, .out = {sums[i]}, .state = &k_one, .state_len = 1};
    vmh_block(p, &b);
  }
}

static uint8_t step_state(uint16_t blk) {
  return *(const uint8_t*)vm_block_get_custom_data(vm_block_get_by_id(blk));
}

void test_a_patch_changes_a_parameter_of_the_running_program_and_leaves_what_the_block_keeps(void) {
  vmh_prog_t p;
  uint16_t sum;
  prog_steps(&p, &sum, 1);
  vmh_start_scan(&p);
  vmh_pass();
  const uint32_t passes = vm_exec_pass_count();

  const uint8_t five = 5;
  TEST_ASSERT_NULL(vmh_patch(0, 0, &five, &k_step_bits, 1));

  TEST_ASSERT_EQUAL_HEX8(0x85, step_state(0));
  TEST_ASSERT_EQUAL_FLOAT(1.0f, vmh_get_f(sum, 0));
  vmh_pass();
  TEST_ASSERT_EQUAL_FLOAT(6.0f, vmh_get_f(sum, 0));
  TEST_ASSERT_EQUAL_UINT32(passes + 1u, vm_exec_pass_count());
}

void test_a_patch_the_block_refuses_changes_nothing_and_the_program_goes_on(void) {
  vmh_prog_t p;
  uint16_t sum;
  prog_steps(&p, &sum, 1);
  vmh_start_scan(&p);
  vmh_pass();

  const uint8_t bad[2] = {127, 0};
  TEST_ASSERT_EQUAL_UINT32(ERR_VM_BLK_BAD_SHAPE, vmh_tag(vmh_patch(0, 0, bad, NULL, 1)));
  TEST_ASSERT_EQUAL_UINT32(ERR_RANGE, vmh_tag(vmh_patch(0, 0, bad, NULL, 2)));
  TEST_ASSERT_EQUAL_UINT32(ERR_RANGE, vmh_tag(vmh_patch(0, 0xFFFF, bad, NULL, 1)));
  TEST_ASSERT_EQUAL_UINT32(ERR_RANGE, vmh_tag(vmh_patch(0, 0, bad, NULL, 0)));
  TEST_ASSERT_EQUAL_UINT32(ERR_VM_REG_OOB, vmh_tag(vmh_patch(1, 0, bad, NULL, 1)));
  const vm_wire_patch_t cut = {.blk_id = 0, .offset = 0, .len = 1};
  TEST_ASSERT_EQUAL_UINT32(ERR_CMD_BAD_LEN, vmh_tag(vmh_op(VM_OP_PATCH_BLOCK, &cut, sizeof cut)));

  TEST_ASSERT_EQUAL_HEX8(0x81, step_state(0));
  vmh_pass();
  TEST_ASSERT_EQUAL_FLOAT(2.0f, vmh_get_f(sum, 0));
}

void test_a_patch_is_taken_while_the_program_waits_between_two_blocks(void) {
  vmh_prog_t p;
  uint16_t sums[2];
  prog_steps(&p, sums, 2);
  TEST_ASSERT_NULL(vmh_load(&p));
  TEST_ASSERT_NULL(vmh_exec(VM_EXEC_BLOCK_MODE));
  host_ms(VMH_NOTICE_MS);
  TEST_ASSERT_NULL(vmh_exec(VM_EXEC_NEXT));
  host_ms(VMH_NOTICE_MS);
  TEST_ASSERT_EQUAL_UINT16(1, vmh_status().next_block);

  const uint8_t nine = 9;
  TEST_ASSERT_NULL(vmh_patch(1, 0, &nine, &k_step_bits, 1));

  TEST_ASSERT_EQUAL_UINT8(VM_RUN_BLOCK, vmh_status().mode);
  TEST_ASSERT_EQUAL_UINT16(1, vmh_status().next_block);
  TEST_ASSERT_NULL(vmh_exec(VM_EXEC_NEXT));
  host_ms(VMH_NOTICE_MS);
  TEST_ASSERT_EQUAL_FLOAT(9.0f, vmh_get_f(sums[1], 0));
}

void test_a_held_program_runs_no_block_until_it_is_released_and_loses_no_step(void) {
  vmh_prog_t p;
  uint16_t sum;
  prog_steps(&p, &sum, 1);
  vmh_start_scan(&p);

  TEST_ASSERT_NULL(vm_exec_hold());
  TEST_ASSERT_NULL(vmh_exec(VM_EXEC_ONCE));
  host_ms(5 * VMH_NOTICE_MS);
  TEST_ASSERT_EQUAL_FLOAT(0.0f, vmh_get_f(sum, 0));
  vm_exec_release();
  host_ms(VMH_NOTICE_MS);

  TEST_ASSERT_EQUAL_FLOAT(1.0f, vmh_get_f(sum, 0));
  TEST_ASSERT_EQUAL_UINT8(VM_RUN_FROZEN, vmh_status().mode);
}

void test_a_program_held_by_one_is_neither_held_nor_replaced_by_another(void) {
  vmh_prog_t p;
  uint16_t sum;
  prog_steps(&p, &sum, 1);
  vmh_start_scan(&p);

  TEST_ASSERT_NULL(vm_exec_hold());
  TEST_ASSERT_EQUAL_UINT32(ERR_VM_EXEC_BUSY, vmh_tag(vm_exec_hold()));
  TEST_ASSERT_EQUAL_UINT32(ERR_VM_EXEC_BUSY, vmh_tag(vmh_op(VM_OP_RESET, NULL, 0)));
  vm_exec_release();

  vmh_pass();
  TEST_ASSERT_EQUAL_FLOAT(1.0f, vmh_get_f(sum, 0));
}

/* ---- enables, ENO, errors -------------------------------------------------------------------------------------- */

void test_enables_any_and_all(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t a = vmh_f(&p, 7.0f), any = vmh_f(&p, 0.0f), all = vmh_f(&p, 0.0f);
  const uint16_t e1 = vmh_b(&p, true), e2 = vmh_b(&p, false);
  const vmh_blk_t b_any = {.type = T_COPY,
                           .nin = 1,
                           .in = {vmh_pin(&p, a)},
                           .nout = 1,
                           .out = {any},
                           .nen = 2,
                           .en = {vmh_pin(&p, e1), vmh_pin(&p, e2)},
                           .en_mode = VM_BLK_EN_ANY};
  const vmh_blk_t b_all = {.type = T_COPY,
                           .nin = 1,
                           .in = {vmh_pin(&p, a)},
                           .nout = 1,
                           .out = {all},
                           .nen = 2,
                           .en = {vmh_pin(&p, e1), vmh_pin(&p, e2)},
                           .en_mode = VM_BLK_EN_ALL};
  vmh_block(&p, &b_any);
  vmh_block(&p, &b_all);
  vmh_start_scan(&p);

  vmh_pass();
  TEST_ASSERT_EQUAL_FLOAT(7.0f, vmh_get_f(any, 0));
  TEST_ASSERT_EQUAL_FLOAT(0.0f, vmh_get_f(all, 0));

  TEST_ASSERT_NULL(vmh_write_b(e2, true));
  vmh_pass();
  TEST_ASSERT_EQUAL_FLOAT(7.0f, vmh_get_f(all, 0));
}

void test_eno_follows_acting_and_a_disabled_block_keeps_its_outputs(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t a = vmh_f(&p, 2.0f), out = vmh_f(&p, 0.0f), en = vmh_b(&p, true), eno = vmh_b(&p, false);
  const vmh_blk_t b = {.type = T_COPY,
                       .nin = 1,
                       .in = {vmh_pin(&p, a)},
                       .nout = 1,
                       .out = {out},
                       .nen = 1,
                       .en = {vmh_pin(&p, en)},
                       .has_eno = true,
                       .eno = eno};
  vmh_block(&p, &b);
  vmh_start_scan(&p);

  vmh_pass();
  TEST_ASSERT_TRUE(vmh_get_b(eno));
  TEST_ASSERT_EQUAL_FLOAT(2.0f, vmh_get_f(out, 0));

  TEST_ASSERT_NULL(vmh_write_b(en, false));
  TEST_ASSERT_NULL(vmh_write_f(a, 9.0f));
  vmh_pass();
  TEST_ASSERT_FALSE(vmh_get_b(eno));
  TEST_ASSERT_EQUAL_FLOAT(2.0f, vmh_get_f(out, 0));
}

void test_a_failing_block_reports_once_per_episode(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t x = vmh_f(&p, 1.0f);
  const vmh_blk_t b = {.type = T_FAIL, .nin = 1, .in = {vmh_pin(&p, x)}, .on_error = VM_BLK_ERR_CONTINUE};
  vmh_block(&p, &b);
  vmh_start_scan(&p);

  vmh_passes(3);
  TEST_ASSERT_EQUAL_UINT32(1, host_reports_with(ERR_BAD_ARG));

  TEST_ASSERT_NULL(vmh_write_f(x, 0.0f));
  vmh_pass();
  TEST_ASSERT_NULL(vmh_write_f(x, 1.0f));
  vmh_passes(2);
  TEST_ASSERT_EQUAL_UINT32(2, host_reports_with(ERR_BAD_ARG));
}

void test_on_error_stop_drops_eno_and_the_block_below_skips(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t x = vmh_f(&p, 1.0f), eno = vmh_b(&p, true), a = vmh_f(&p, 4.0f), out = vmh_f(&p, 0.0f);
  const vmh_blk_t fail = {
      .type = T_FAIL, .nin = 1, .in = {vmh_pin(&p, x)}, .has_eno = true, .eno = eno, .on_error = VM_BLK_ERR_STOP};
  vmh_block(&p, &fail);
  const vmh_blk_t below = {
      .type = T_COPY, .nin = 1, .in = {vmh_pin(&p, a)}, .nout = 1, .out = {out}, .nen = 1, .en = {vmh_pin(&p, eno)}};
  vmh_block(&p, &below);
  vmh_start_scan(&p);

  vmh_pass();
  TEST_ASSERT_FALSE(vmh_get_b(eno));
  TEST_ASSERT_EQUAL_FLOAT(0.0f, vmh_get_f(out, 0));

  TEST_ASSERT_NULL(vmh_write_f(x, 0.0f));
  vmh_pass();
  TEST_ASSERT_TRUE(vmh_get_b(eno));
  TEST_ASSERT_EQUAL_FLOAT(4.0f, vmh_get_f(out, 0));
}

/* ---- program time ---------------------------------------------------------------------------------------------- */

void test_a_stepped_pass_adds_step_ms_of_program_time(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t t = vmh_u32(&p, 0);
  const vmh_blk_t b = {.type = T_CLOCK, .nout = 1, .out = {t}};
  vmh_block(&p, &b);
  const vm_wire_speed_t step = {.factor = 1, .step_ms = 100};
  TEST_ASSERT_NULL(vmh_op(VM_OP_SPEED, &step, sizeof step));
  vmh_start_scan(&p);

  vmh_pass();
  const uint32_t t0 = vmh_get_u32(t, 0);
  host_ms(500);
  vmh_pass();
  TEST_ASSERT_EQUAL_UINT32(t0 + 100u, vmh_get_u32(t, 0));

  const vm_wire_speed_t still = {.factor = 1, .step_ms = 0};
  TEST_ASSERT_NULL(vmh_op(VM_OP_SPEED, &still, sizeof still));
  vmh_pass();
  TEST_ASSERT_EQUAL_UINT32(t0 + 100u, vmh_get_u32(t, 0));
}

/* ---- objects and accessors ------------------------------------------------------------------------------------- */

void test_a_literal_step_reads_an_element_and_one_past_the_end_is_refused(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t arr = vmh_obj(&p, VM_OBJ_F, 3, VM_OBJ_F_MUTABLE, NULL);
  const float init[3] = {1.0f, 2.0f, 3.0f};
  vmh_data(&p, arr, 0, init, sizeof init);
  const uint16_t out = vmh_f(&p, 0.0f);
  copy(&p, vmh_at(&p, arr, 2), out);
  vmh_start_scan(&p);
  vmh_pass();
  TEST_ASSERT_EQUAL_FLOAT(3.0f, vmh_get_f(out, 0));

  vmh_prog_t bad;
  vmh_init(&bad);
  const uint16_t arr2 = vmh_obj(&bad, VM_OBJ_F, 3, VM_OBJ_F_MUTABLE, NULL);
  (void)vmh_at(&bad, arr2, 3);
  TEST_ASSERT_TRUE(vmh_has(vmh_load(&bad), ERR_VM_ACC_OOB));
}

void test_a_name_step_finds_a_child_through_a_ptr_cell(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t root = vmh_obj(&p, VM_OBJ_PTR, 2, VM_OBJ_F_MUTABLE, NULL);
  const uint16_t x = vmh_obj(&p, VM_OBJ_F, 1, VM_OBJ_F_MUTABLE, "x");
  const uint16_t y = vmh_obj(&p, VM_OBJ_F, 1, VM_OBJ_F_MUTABLE, "y");
  const float vx = 11.0f, vy = 22.0f;
  vmh_data(&p, x, 0, &vx, sizeof vx);
  vmh_data(&p, y, 0, &vy, sizeof vy);
  const uint16_t kids[2] = {x, y};
  vmh_data(&p, root, 0, kids, sizeof kids);
  const uint16_t out = vmh_f(&p, 0.0f);
  uint8_t step[sizeof(vm_wire_idx_name_t) + 1 + sizeof(vm_wire_idx_literal_t)];
  const vm_wire_idx_name_t name = {.kind = VM_IDX_NAME, .name_len = 1};
  const vm_wire_idx_literal_t first = {.kind = VM_IDX_LITERAL, .value = 0};
  memcpy(step, &name, sizeof name);
  step[sizeof name] = 'y';
  memcpy(step + sizeof name + 1, &first, sizeof first);
  copy(&p, vmh_acc(&p, root, 2, step, sizeof step), out);
  vmh_start_scan(&p);
  vmh_pass();
  TEST_ASSERT_EQUAL_FLOAT(22.0f, vmh_get_f(out, 0));
}

void test_an_index_variable_picks_the_element_and_one_out_of_range_is_reported(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t arr = vmh_obj(&p, VM_OBJ_F, 3, VM_OBJ_F_MUTABLE, NULL);
  const float init[3] = {1.0f, 2.0f, 3.0f};
  vmh_data(&p, arr, 0, init, sizeof init);
  const uint16_t at = vmh_i32(&p, 1), out = vmh_f(&p, 0.0f);
  const vm_wire_idx_ref_t step = {.kind = VM_IDX_REF, .acc_id = vmh_pin(&p, at)};
  copy(&p, vmh_acc(&p, arr, 1, &step, sizeof step), out);
  vmh_start_scan(&p);

  vmh_pass();
  TEST_ASSERT_EQUAL_FLOAT(2.0f, vmh_get_f(out, 0));

  const int32_t past_the_ends[] = {3, -1};
  for (size_t i = 0; i < 2; i++) {
    host_reports_clear();
    TEST_ASSERT_NULL(vmh_write(at, 0, &past_the_ends[i], sizeof(int32_t)));
    vmh_pass();
    TEST_ASSERT_EQUAL_UINT32(1, host_reports_with(ERR_VM_ACC_OOB));
    TEST_ASSERT_EQUAL_FLOAT(2.0f, vmh_get_f(out, 0));
    const int32_t good = 1;
    TEST_ASSERT_NULL(vmh_write(at, 0, &good, sizeof good));
    vmh_pass();
  }
}

void test_a_folder_is_no_value_to_read(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t folder = vmh_obj(&p, VM_OBJ_PTR, 2, VM_OBJ_F_MUTABLE, NULL), out = vmh_f(&p, 4.0f);
  copy(&p, vmh_pin(&p, folder), out);
  vmh_start_scan(&p);
  vmh_pass();
  TEST_ASSERT_EQUAL_UINT32(1, host_reports_with(ERR_VM_ACC_TYPE_MISMATCH));
  TEST_ASSERT_EQUAL_FLOAT(4.0f, vmh_get_f(out, 0));
}

void test_a_written_value_is_converted_to_the_type_of_its_object(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t a = vmh_f(&p, 300.6f);
  const uint16_t f = vmh_f(&p, 0.0f), i = vmh_i32(&p, 0), u = vmh_u32(&p, 0), b = vmh_b(&p, false);
  const uint16_t u8 = vmh_obj(&p, VM_OBJ_U8, 1, VM_OBJ_F_MUTABLE, NULL);
  const uint16_t outs[] = {f, i, u, b, u8};
  for (size_t k = 0; k < sizeof outs / sizeof outs[0]; k++) {
    copy(&p, vmh_pin(&p, a), outs[k]);
  }
  vmh_start_scan(&p);

  vmh_pass();
  TEST_ASSERT_EQUAL_FLOAT(300.6f, vmh_get_f(f, 0));
  TEST_ASSERT_EQUAL_INT32(301, vmh_get_i32(i, 0));
  TEST_ASSERT_EQUAL_UINT32(301, vmh_get_u32(u, 0));
  TEST_ASSERT_EQUAL_UINT8(1, vmh_get_u8(b, 0));
  TEST_ASSERT_EQUAL_UINT8(255, vmh_get_u8(u8, 0));

  TEST_ASSERT_NULL(vmh_write_f(a, -5.4f));
  vmh_pass();
  TEST_ASSERT_EQUAL_INT32(-5, vmh_get_i32(i, 0));
  TEST_ASSERT_EQUAL_UINT32(0, vmh_get_u32(u, 0));
  TEST_ASSERT_EQUAL_UINT8(1, vmh_get_u8(b, 0));
  TEST_ASSERT_EQUAL_UINT8(0, vmh_get_u8(u8, 0));
}

void test_a_protected_object_refuses_a_runtime_write(void) {
  vmh_prog_t p;
  uint16_t a, b;
  prog_copy(&p, &a, &b);
  const uint16_t prot = vmh_obj(&p, VM_OBJ_F, 1, VM_OBJ_F_MUTABLE | VM_OBJ_F_USR_PROTECTED, NULL);
  vmh_start_scan(&p);
  TEST_ASSERT_TRUE(vmh_has(vmh_write_f(prot, 1.0f), ERR_VM_OBJ_USR_PROTECTED));
  vmh_pass();
  TEST_ASSERT_EQUAL_FLOAT(0.0f, vmh_get_f(prot, 0));
}

/* ---- change windows -------------------------------------------------------------------------------------------- */

void test_a_value_is_changed_in_the_window_it_differs_in_and_not_by_the_same_value_again(void) {
  vmh_prog_t p;
  uint16_t a, b;
  prog_copy(&p, &a, &b);
  vmh_start_scan(&p);
  const vm_obj_h oa = vm_obj_get_by_id(a), ob = vm_obj_get_by_id(b);

  vm_pass_t from = g_vm_pass;
  vmh_pass();
  TEST_ASSERT_TRUE(vm_obj_changed_since(ob, from));
  TEST_ASSERT_TRUE(vm_obj_changed_since(oa, from));

  from = g_vm_pass;
  vmh_pass();
  TEST_ASSERT_FALSE(vm_obj_changed_since(ob, from));

  TEST_ASSERT_NULL(vmh_write_f(a, 5.0f));
  vmh_pass();
  TEST_ASSERT_TRUE(vm_obj_changed_since(oa, from));
  TEST_ASSERT_TRUE(vm_obj_changed_since(ob, from));

  from = g_vm_pass;
  vmh_pass();
  TEST_ASSERT_FALSE(vm_obj_changed_since(oa, from));
  TEST_ASSERT_FALSE(vm_obj_changed_since(ob, from));
}

void test_a_change_is_told_by_the_bits_so_minus_zero_is_one_and_the_same_nan_is_none(void) {
  vmh_prog_t p;
  uint16_t a, b;
  prog_copy(&p, &a, &b);
  vmh_start_scan(&p);
  const vm_obj_h ob = vm_obj_get_by_id(b);
  TEST_ASSERT_NULL(vmh_write_f(a, 0.0f));
  vmh_pass();

  vm_pass_t from = g_vm_pass;
  TEST_ASSERT_NULL(vmh_write_f(a, -0.0f));
  vmh_pass();
  TEST_ASSERT_TRUE(vm_obj_changed_since(ob, from));
  TEST_ASSERT_EQUAL_HEX32(0x80000000u, vmh_get_u32(b, 0));

  TEST_ASSERT_NULL(vmh_write_f(a, __builtin_nanf("")));
  vmh_pass();
  from = g_vm_pass;
  vmh_pass();
  TEST_ASSERT_FALSE(vm_obj_changed_since(ob, from));
}

void test_a_new_heap_object_is_a_change_to_a_reader_of_the_one_before_at_its_address(void) {
  vmh_prog_t p;
  uint16_t a, b;
  prog_copy(&p, &a, &b);
  vmh_start_scan(&p);
  vmh_pass();
  const vm_pass_t from = g_vm_pass;
  vm_obj_h o = NULL;

  TEST_ASSERT_NULL(vm_obj_dyn_new(&o, VM_OBJ_F, 1, NULL, 0));

  TEST_ASSERT_TRUE(vm_obj_changed_since(o, from));
  vm_obj_dyn_release(o);
}

void test_an_every_write_object_is_changed_by_the_same_value_again(void) {
  vmh_prog_t p;
  uint16_t a, b;
  prog_copy(&p, &a, &b);
  vmh_start_scan(&p);
  const vm_obj_h oa = vm_obj_get_by_id(a), ob = vm_obj_get_by_id(b);
  vmh_pass();
  ob->head.f.every_write = 1u;

  const vm_pass_t from = g_vm_pass;
  vmh_pass();
  TEST_ASSERT_TRUE(vm_obj_changed_since(ob, from));
  TEST_ASSERT_FALSE(vm_obj_changed_since(oa, from));
  TEST_ASSERT_EQUAL_FLOAT(vmh_get_f(a, 0), vmh_get_f(b, 0));
}

void test_eno_is_changed_only_when_it_turns(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t a = vmh_f(&p, 3.0f), b = vmh_f(&p, 0.0f), e = vmh_b(&p, false);
  const vmh_blk_t blk = {
      .type = T_COPY, .nin = 1, .in = {vmh_pin(&p, a)}, .nout = 1, .out = {b}, .eno = e, .has_eno = true};
  vmh_block(&p, &blk);
  vmh_start_scan(&p);
  const vm_obj_h oe = vm_obj_get_by_id(e);

  vm_pass_t from = g_vm_pass;
  vmh_pass();
  TEST_ASSERT_TRUE(vm_obj_changed_since(oe, from));
  from = g_vm_pass;
  vmh_pass();
  TEST_ASSERT_FALSE(vm_obj_changed_since(oe, from));
}

/* ---- hooks ----------------------------------------------------------------------------------------------------- */

static uint32_t s_samples, s_resets;
static void hook_sample(void) {
  s_samples++;
}
static void hook_reset(void) {
  s_resets++;
}

void test_a_modules_hooks_sample_each_pass_and_reset_with_the_program(void) {
  TEST_ASSERT_NULL(vm_exec_add_hooks((vm_exec_hooks_t){.sample = hook_sample, .reset = hook_reset}));
  TEST_ASSERT_EQUAL_UINT32(ERR_FULL, vmh_tag(vm_exec_add_hooks((vm_exec_hooks_t){.sample = hook_sample})));
  vmh_prog_t p;
  uint16_t a, b;
  prog_copy(&p, &a, &b);
  vmh_start_scan(&p);
  const uint32_t resets = s_resets;
  TEST_ASSERT_GREATER_THAN_UINT32(0u, resets);
  s_samples = 0u;
  vmh_pass();
  vmh_pass();
  TEST_ASSERT_EQUAL_UINT32(2u, s_samples);
  TEST_ASSERT_NULL(vmh_op(VM_OP_RESET, NULL, 0));
  TEST_ASSERT_EQUAL_UINT32(resets + 1u, s_resets);
}

/* ---- telemetry ------------------------------------------------------------------------------------------------- */

void test_telemetry_sends_a_subscribed_object_once_then_only_its_changes(void) {
  vmh_prog_t p;
  uint16_t a, b;
  prog_copy(&p, &a, &b);
  vmh_start_scan(&p);
  const uint8_t sub[3] = {1, (uint8_t)b, (uint8_t)(b >> 8)};
  TEST_ASSERT_NULL(vmh_op(VM_OP_SUBSCRIBE, sub, sizeof sub));

  vmh_pass();
  uint16_t start, len;
  const uint8_t* bytes;
  TEST_ASSERT_TRUE(vmh_tele_value(b, &start, &bytes, &len));
  float v;
  TEST_ASSERT_EQUAL_UINT16(sizeof v, len);
  memcpy(&v, bytes, sizeof v);
  TEST_ASSERT_EQUAL_FLOAT(3.0f, v);

  const uint32_t frames = vmh_tele.count;
  vmh_pass();
  TEST_ASSERT_EQUAL_UINT32(frames, vmh_tele.count);

  TEST_ASSERT_NULL(vmh_write_f(a, 8.0f));
  vmh_pass();
  TEST_ASSERT_EQUAL_UINT32(frames + 1u, vmh_tele.count);
  TEST_ASSERT_TRUE(vmh_tele_value(b, &start, &bytes, &len));
  memcpy(&v, bytes, sizeof v);
  TEST_ASSERT_EQUAL_FLOAT(8.0f, v);
}

void test_telemetry_with_no_link_samples_nothing_and_a_link_gets_the_change_since(void) {
  vmh_prog_t p;
  uint16_t a, b;
  prog_copy(&p, &a, &b);
  vmh_start_scan(&p);
  const uint8_t sub[3] = {1, (uint8_t)b, (uint8_t)(b >> 8)};
  TEST_ASSERT_NULL(vmh_op(VM_OP_SUBSCRIBE, sub, sizeof sub));
  vmh_pass();

  const data_matrix_link_t link = {.from = DATA_MATRIX_PORT(DATA_MATRIX_PORT_MODULE, MODULE_ID_VM),
                                   .to = VMH_TEST_PORT};
  TEST_ASSERT_NULL(data_matrix_disconnect(&link));
  TEST_ASSERT_NULL(vmh_write_f(a, 5.0f));
  vmh_pass();
  TEST_ASSERT_NULL(data_matrix_connect(&link));

  const uint32_t frames = vmh_tele.count;
  vmh_pass();
  TEST_ASSERT_EQUAL_UINT32(frames + 1u, vmh_tele.count);
  uint16_t start, len;
  const uint8_t* bytes;
  TEST_ASSERT_TRUE(vmh_tele_value(b, &start, &bytes, &len));
  float v;
  memcpy(&v, bytes, sizeof v);
  TEST_ASSERT_EQUAL_FLOAT(5.0f, v);
}

/* ---- retained values ------------------------------------------------------------------------------------------- */

static void prog_kept(vmh_prog_t* p, uint16_t* kept) {
  vmh_init(p);
  *kept = vmh_obj(p, VM_OBJ_F, 1, VM_OBJ_F_MUTABLE | VM_OBJ_F_RETENTIVE, "kept");
}

void test_a_retained_value_survives_a_reload_until_cleared(void) {
  vmh_prog_t p;
  uint16_t kept;
  prog_kept(&p, &kept);
  vmh_start_scan(&p);
  TEST_ASSERT_NULL(vmh_write_f(kept, 42.0f));
  vmh_pass();
  TEST_ASSERT_NULL(vmh_op(VM_OP_RESET, NULL, 0));
  host_idle();

  vmh_start_scan(&p);
  TEST_ASSERT_EQUAL_FLOAT(42.0f, vmh_get_f(kept, 0));

  TEST_ASSERT_NULL(vmh_exec(VM_EXEC_RETAIN_CLEAR));
  TEST_ASSERT_NULL(vmh_op(VM_OP_RESET, NULL, 0));
  vmh_start_scan(&p);
  TEST_ASSERT_EQUAL_FLOAT(0.0f, vmh_get_f(kept, 0));
}

static uint32_t kept_record_len(void) {
  nvs_store_ns_t ns = 0;
  TEST_ASSERT_NULL(nvs_store_open("nvs", "vm", &ns));
  uint32_t len = 0;
  err_h e = nvs_store_get(ns, "retain", NULL, &len);
  if (err_find(e, ERR_NVS_NOT_FOUND)) {
    err_free(e);
    return 0;
  }
  TEST_ASSERT_NULL(e);
  return len;
}

void test_the_retained_values_are_stored_off_the_vm_task_and_erased_by_a_clear(void) {
  vmh_prog_t p;
  uint16_t kept;
  prog_kept(&p, &kept);
  vmh_start_scan(&p);
  TEST_ASSERT_NULL(vmh_write_f(kept, 7.0f));
  vmh_pass();
  TEST_ASSERT_NULL(vmh_op(VM_OP_RESET, NULL, 0));
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(2u + 4u + 4u + 4u, kept_record_len());

  TEST_ASSERT_NULL(vmh_exec(VM_EXEC_RETAIN_CLEAR));
  TEST_ASSERT_EQUAL_UINT32(0u, kept_record_len());
}

void test_a_retentive_object_without_a_name_is_refused(void) {
  vmh_prog_t p;
  vmh_init(&p);
  (void)vmh_obj(&p, VM_OBJ_F, 1, VM_OBJ_F_MUTABLE | VM_OBJ_F_RETENTIVE, NULL);
  TEST_ASSERT_TRUE(vmh_has(vmh_load(&p), ERR_VM_RETAIN_UNNAMED));
}

/* ---- events, safe state, fault latch --------------------------------------------------------------------------- */

void test_a_load_tells_loaded_and_a_start_tells_its_state(void) {
  vmh_prog_t p;
  uint16_t a, b;
  prog_copy(&p, &a, &b);
  TEST_ASSERT_NULL(vmh_load(&p));
  host_idle();
  TEST_ASSERT_GREATER_OR_EQUAL_UINT32(1, host_events_of(&vmh_events, SYS_EVENT_FILTER(VM_EV_LOADED)));

  TEST_ASSERT_NULL(vmh_exec(VM_EXEC_SCAN_MODE));
  host_ms(VMH_NOTICE_MS);
  const sys_event_key_t scan = {.tag = VM_EV_STATE, .source = SYS_EVENT_ANY_SOURCE, .channel = VM_RUN_SCAN};
  TEST_ASSERT_EQUAL_UINT32(1, host_events_of(&vmh_events, scan));
}

void test_the_safe_state_stops_and_a_device_fault_latches_until_acknowledged(void) {
  vmh_prog_t p;
  uint16_t a, b;
  prog_copy(&p, &a, &b);
  TEST_ASSERT_NULL(vmh_load(&p));
  TEST_ASSERT_NULL(vmh_exec(VM_EXEC_NORMAL_MODE));
  host_ms(VMH_NOTICE_MS);

  TEST_ASSERT_NULL(SYS_EVENT_PUBLISH(SYS_EV_SAFE, 0, SYS_SYSTEM_SAFE_STOP));
  host_ms(VMH_NOTICE_MS);
  TEST_ASSERT_EQUAL_INT(VM_RUN_STOPPED, vm_exec_mode());
  TEST_ASSERT_EQUAL_UINT8(0, vmh_status().fault_latched);

  TEST_ASSERT_NULL(vmh_exec(VM_EXEC_NORMAL_MODE));
  host_ms(VMH_NOTICE_MS);
  TEST_ASSERT_NULL(SYS_EVENT_PUBLISH(SYS_EV_SAFE, 7, SYS_SYSTEM_SAFE_FAULT));
  host_ms(VMH_NOTICE_MS);
  const vm_wire_status_t s = vmh_status();
  TEST_ASSERT_EQUAL_UINT8(VM_RUN_STOPPED, s.mode);
  TEST_ASSERT_EQUAL_UINT8(1, s.fault_latched);
  TEST_ASSERT_EQUAL_UINT16(7, s.fault_device);

  TEST_ASSERT_TRUE(vmh_has(vmh_exec(VM_EXEC_NORMAL_MODE), ERR_VM_EXEC_FAULT_LATCHED));
  TEST_ASSERT_NULL(vmh_exec(VM_EXEC_ACK_FAULT));
  TEST_ASSERT_NULL(vmh_exec(VM_EXEC_NORMAL_MODE));
  host_ms(VMH_NOTICE_MS);
  TEST_ASSERT_EQUAL_INT(VM_RUN_RUNNING, vm_exec_mode());
}

void test_no_program_starts_in_the_safe_state(void) {
  vmh_prog_t p;
  uint16_t a, b;
  prog_copy(&p, &a, &b);
  TEST_ASSERT_NULL(vmh_load(&p));
  sys_device_safe_set(true);
  const uint32_t normal = vmh_tag(vmh_exec(VM_EXEC_NORMAL_MODE));
  const uint32_t scan = vmh_tag(vmh_exec(VM_EXEC_SCAN_MODE));
  const uint32_t resume = vmh_tag(vmh_exec(VM_EXEC_RESUME));
  sys_device_safe_set(false);

  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_SAFE_STATE, normal);
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_SAFE_STATE, scan);
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_SAFE_STATE, resume);
  TEST_ASSERT_EQUAL_UINT8(1, vmh_status().ready); /* the program stays loaded */
  TEST_ASSERT_NULL(vmh_exec(VM_EXEC_SCAN_MODE));
}

void test_back_to_the_start_of_an_incomplete_program_is_refused(void) {
  vmh_prog_t p;
  uint16_t a, b;
  prog_copy(&p, &a, &b);
  p.blks++;
  TEST_ASSERT_NULL(vmh_load(&p));
  TEST_ASSERT_EQUAL_UINT8(0, vmh_status().ready);
  TEST_ASSERT_TRUE(vmh_has(vmh_exec(VM_EXEC_RESET_TO_START), ERR_VM_LOAD_ABORTED));
  TEST_ASSERT_NULL(vmh_exec(VM_EXEC_RESUME));
  host_ms(VMH_NOTICE_MS);
  TEST_ASSERT_NOT_EQUAL(VM_RUN_RUNNING, vm_exec_mode());
}

void test_back_to_the_start_after_a_load_puts_the_retained_values_in(void) {
  vmh_prog_t p;
  uint16_t kept;
  prog_kept(&p, &kept);
  vmh_start_scan(&p);
  TEST_ASSERT_NULL(vmh_write_f(kept, 42.0f));
  vmh_pass();
  TEST_ASSERT_NULL(vmh_op(VM_OP_RESET, NULL, 0));
  host_idle();
  TEST_ASSERT_NULL(vmh_load(&p));
  TEST_ASSERT_NULL(vmh_exec(VM_EXEC_RESET_TO_START));
  TEST_ASSERT_NULL(vmh_exec(VM_EXEC_RESUME));
  host_ms(VMH_NOTICE_MS);
  TEST_ASSERT_EQUAL_FLOAT(42.0f, vmh_get_f(kept, 0));
}

void test_a_stopped_program_is_not_paused(void) {
  vmh_prog_t p;
  uint16_t a, b;
  prog_copy(&p, &a, &b);
  TEST_ASSERT_NULL(vmh_load(&p));
  TEST_ASSERT_NULL(vmh_exec(VM_EXEC_PAUSE));
  TEST_ASSERT_EQUAL_INT(VM_RUN_STOPPED, vm_exec_mode());
}
