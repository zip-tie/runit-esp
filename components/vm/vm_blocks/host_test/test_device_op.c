/**
 * @file test_device_op.c
 * @brief DEVICE_OP runs a device type's own operations by the row in its state (vm_block_device.h): the type is one that no block
 * of the firmware knows, as one of a package.
 */
#include "device-contract/vm_block_device.c"
#include "host_reports.h"
#include "sys_device_driver.h"
#include "vm_host.h"

#define PROBE 6u

static struct {
  uint32_t gains, offs;
  struct __attribute__((packed)) { uint8_t channel; float gain; int8_t shift; } gain;
  uint8_t off;
  uint8_t reading;  // 0: good, 1: none yet, 2: no answer
} s_probe;

typedef struct __attribute__((packed)) { int16_t mC; uint8_t ok; float ratio; uint32_t count; } probe_reading_t;

SYS_DEVICE_TYPE_DECLARE(TPROBE, 0x7F82)
#define OWN_TPROBE_OPERATIONS(X, P)                       \
  X(P, OP_READING, 0x00, uint8_t, probe_reading_t, 0)     \
  X(P, OP_GAIN, 0x01, cmd_none_t, __typeof__(s_probe.gain), 0) \
  X(P, OP_OFF, 0x02, cmd_none_t, uint8_t, 0)
SYS_DEVICE_OWN_DECLARE(OWN_TPROBE)
typedef struct {
  uint8_t id;
} tprobe_t;
#define SYS_DEVICE_CTX tprobe_t
OP_DECLARE_READ(OWN_TPROBE, OP_READING) {
  ERR_CHECK(s_probe.reading != 1, ERR_SENSOR_NO_VALUE, .id = c->id);
  ERR_CHECK(s_probe.reading != 2, ERR_SENSOR_NO_ANSWER, .id = c->id);
  value->mC = -1500;
  value->ok = *args;
  value->ratio = 0.25f;
  value->count = 4000000000u;
  return NULL;
}
OP_DECLARE_WRITE(OWN_TPROBE, OP_GAIN) {
  s_probe.gain = *args;
  s_probe.gains++;
  return NULL;
}
OP_DECLARE_WRITE(OWN_TPROBE, OP_OFF) {
  s_probe.off = *args;
  s_probe.offs++;
  return NULL;
}
static err_h create(uint8_t id, tprobe_t* c, const cmd_none_t* cfg CMD_UNUSED) {
  c->id = id;
  return NULL;
}
static err_h hook(tprobe_t* c CMD_UNUSED) {
  return NULL;
}
static const sys_device_op_t k_tprobe[] = {
    OP_ENTRY_R(OWN_TPROBE, OP_READING),
    OP_ENTRY_W(OWN_TPROBE, OP_GAIN),
    OP_ENTRY_W(OWN_TPROBE, OP_OFF),
};
SYS_DEVICE_TYPE_DEFINE(TPROBE, cmd_none_t, create, hook, hook, k_tprobe)

/** @brief The program's only way to an action; no block here runs one. */
err_h sys_actions_request(uint32_t id, bool urgent) {
  (void)id, (void)urgent;
  return NULL;
}

void setUp(void) {
  vmh_clean();
  host_reports_start();
  const uint8_t frame[SYS_DEVICE_CREATE_HDR] = {TPROBE_TYPE & 0xFFu, TPROBE_TYPE >> 8, 0};
  memset(&s_probe, 0, sizeof s_probe);
  TEST_ASSERT_NULL(sys_device_write(PROBE, CONTRACT_SYS_DEVICE_OP_CREATE, frame, sizeof frame));
}

void tearDown(void) {
  vmh_clean();
  host_reports_stop();
  TEST_ASSERT_NULL(sys_device_write(PROBE, CONTRACT_SYS_DEVICE_OP_REMOVE, NULL, 0));
}

static vm_block_device_op_data_t probe_state(uint16_t op, cmd_dir_e dir, vm_dev_op_t row) {
  row.op = op;
  return (vm_block_device_op_data_t){.device = {.device_id = PROBE, .op = op, .dir = dir}, .row = row};
}

void test_device_op_reads_an_answer_of_any_types_into_its_outputs(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t celsius = vmh_f(&p, 0), ok = vmh_obj(&p, VM_OBJ_U8, 1, VM_OBJ_F_MUTABLE, NULL), ratio = vmh_f(&p, 0), count = vmh_u32(&p, 0);
  vm_block_device_op_data_t d = probe_state(OWN_TPROBE_OP_READING, CMD_DIR_READ, (vm_dev_op_t){
      .act = VM_DEV_ACT_READ, .nfield = 1, .ftype = {VM_DEV_F_U8}, .rscale = {1000.0f},
      .rtype = {VM_DEV_F_I16, VM_DEV_F_U8, VM_DEV_F_F32, VM_DEV_F_U32}});
  d.device.k[0] = 7;
  const vmh_blk_t b = {.type = VM_BLK_DEVICE_OP, .nout = 4, .out = {celsius, ok, ratio, count}, .state = &d, .state_len = sizeof d};
  vmh_block(&p, &b);
  vmh_start_scan(&p);

  vmh_pass();

  TEST_ASSERT_EQUAL_FLOAT(-1.5f, vmh_get_f(celsius, 0));
  TEST_ASSERT_EQUAL_UINT8(7, vmh_get_u8(ok, 0));
  TEST_ASSERT_EQUAL_FLOAT(0.25f, vmh_get_f(ratio, 0));
  TEST_ASSERT_EQUAL_UINT32(4000000000u, vmh_get_u32(count, 0));
}

void test_device_op_waits_for_a_first_reading_and_reports_a_missing_answer(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t celsius = vmh_f(&p, 7), eno = vmh_b(&p, true);
  vm_block_device_op_data_t d = probe_state(OWN_TPROBE_OP_READING, CMD_DIR_READ, (vm_dev_op_t){
      .act = VM_DEV_ACT_READ, .nfield = 1, .ftype = {VM_DEV_F_U8}, .rscale = {1000.0f},
      .rtype = {VM_DEV_F_I16, VM_DEV_F_U8, VM_DEV_F_F32, VM_DEV_F_U32}});
  const vmh_blk_t b = {.type = VM_BLK_DEVICE_OP, .nout = 1, .out = {celsius}, .has_eno = true, .eno = eno, .state = &d, .state_len = sizeof d};
  vmh_block(&p, &b);
  vmh_start_scan(&p);

  s_probe.reading = 1;
  vmh_pass();
  TEST_ASSERT_EQUAL_UINT32(0, host_reports_count());
  TEST_ASSERT_EQUAL_FLOAT(7.0f, vmh_get_f(celsius, 0));
  TEST_ASSERT_FALSE(vmh_get_b(eno));

  s_probe.reading = 0;
  vmh_pass();
  TEST_ASSERT_EQUAL_FLOAT(-1.5f, vmh_get_f(celsius, 0));
  TEST_ASSERT_TRUE(vmh_get_b(eno));

  s_probe.reading = 2;
  vmh_pass();
  TEST_ASSERT_EQUAL_UINT32(1, host_reports_with(ERR_SENSOR_NO_ANSWER));
  TEST_ASSERT_FALSE(vmh_get_b(eno));
}

void test_device_op_sends_a_setting_when_it_changes_and_its_address_when_it_is_disabled(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t en = vmh_b(&p, true), gain = vmh_f(&p, 1.5f);
  vm_block_device_op_data_t d = probe_state(OWN_TPROBE_OP_GAIN, CMD_DIR_WRITE, (vm_dev_op_t){
      .act = VM_DEV_ACT_CHANGE, .nfield = 3, .ftype = {VM_DEV_F_U8, VM_DEV_F_F32, VM_DEV_F_I8}, .scale = {0, 2.0f, 10.0f},
      .lim = {0, 0, 50}});
  d.device.k[0] = 3;
  const float shift = -9.0f;  // -90 on the wire: held to -50
  memcpy(&d.device.k[2], &shift, sizeof shift);
  d.device.idle_op = OWN_TPROBE_OP_OFF;
  d.naddr = 1;
  const vmh_blk_t b = {.type = VM_BLK_DEVICE_OP, .nin = 2, .in = {VM_ID_NONE, vmh_pin(&p, gain)}, .nen = 1,
                       .en = {vmh_pin(&p, en)}, .state = &d, .state_len = sizeof d};
  vmh_block(&p, &b);
  vmh_start_scan(&p);

  vmh_passes(3);

  TEST_ASSERT_EQUAL_UINT32(1, s_probe.gains);
  TEST_ASSERT_EQUAL_UINT8(3, s_probe.gain.channel);
  TEST_ASSERT_EQUAL_FLOAT(3.0f, s_probe.gain.gain);
  TEST_ASSERT_EQUAL_INT8(-50, s_probe.gain.shift);
  vmh_object(en)->payload[0] = 0;
  vmh_passes(3);
  TEST_ASSERT_EQUAL_UINT32(1, s_probe.offs);
  TEST_ASSERT_EQUAL_UINT8(3, s_probe.off);
}

/** @brief A block that sets the gain of channel 3 to `k`, enabled by `en`, and turns the channel off when it is disabled. */
static void gain_block(vmh_prog_t* p, uint16_t en, float k, vm_dev_act_e act) {
  vm_block_device_op_data_t d = probe_state(OWN_TPROBE_OP_GAIN, CMD_DIR_WRITE, (vm_dev_op_t){
      .act = act, .nfield = 3, .ftype = {VM_DEV_F_U8, VM_DEV_F_F32, VM_DEV_F_I8}, .scale = {0, 1.0f, 0}});
  d.device.k[0] = 3;
  memcpy(&d.device.k[1], &k, sizeof k);
  d.device.idle_op = OWN_TPROBE_OP_OFF;
  d.naddr = 1;
  const vmh_blk_t b = {.type = VM_BLK_DEVICE_OP, .nen = 1, .en = {vmh_pin(p, en)}, .state = &d, .state_len = sizeof d};
  vmh_block(p, &b);
}

void test_device_op_takes_over_from_a_block_that_is_disabled_in_any_order(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t first = vmh_b(&p, false), last = vmh_b(&p, true);
  gain_block(&p, first, 1.0f, VM_DEV_ACT_CHANGE);
  gain_block(&p, last, 2.0f, VM_DEV_ACT_CHANGE);
  vmh_start_scan(&p);
  vmh_pass();
  TEST_ASSERT_EQUAL_FLOAT(2.0f, s_probe.gain.gain);

  vmh_object(first)->payload[0] = 1;  // it sends before the other turns the channel off
  vmh_object(last)->payload[0] = 0;
  vmh_pass();
  TEST_ASSERT_EQUAL_UINT32(1, s_probe.offs);
  vmh_passes(3);

  TEST_ASSERT_EQUAL_UINT32(3, s_probe.gains);  // once more after the OFF, and not again
  TEST_ASSERT_EQUAL_FLOAT(1.0f, s_probe.gain.gain);
  TEST_ASSERT_EQUAL_UINT32(1, s_probe.offs);
}

void test_device_op_stays_as_an_action_left_it(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t on = vmh_b(&p, true), once = vmh_b(&p, false);
  gain_block(&p, on, 1.0f, VM_DEV_ACT_CHANGE);
  gain_block(&p, once, 0.0f, VM_DEV_ACT_EDGE);
  vmh_start_scan(&p);
  vmh_pass();

  vmh_object(once)->payload[0] = 1;
  vmh_pass();
  vmh_object(once)->payload[0] = 0;
  vmh_passes(3);

  TEST_ASSERT_EQUAL_UINT32(1, s_probe.offs);
  TEST_ASSERT_EQUAL_UINT32(2, s_probe.gains);  // the setting's and the action's: the setting is not sent again
}

void test_device_op_with_a_row_that_cannot_be_is_not_loaded(void) {
  const vm_dev_op_t good = {.act = VM_DEV_ACT_CHANGE, .nfield = 1, .ftype = {VM_DEV_F_U8}};
  struct {
    const char* what;
    vm_block_device_op_data_t d;
  } bad[] = {
      {"another op", probe_state(OWN_TPROBE_OP_OFF, CMD_DIR_WRITE, good)},
      {"a read that is a setting", probe_state(OWN_TPROBE_OP_OFF, CMD_DIR_READ, good)},
      {"more fields than there are", probe_state(OWN_TPROBE_OP_OFF, CMD_DIR_WRITE, good)},
      {"a type that is none", probe_state(OWN_TPROBE_OP_OFF, CMD_DIR_WRITE, good)},
      {"a float with no scale", probe_state(OWN_TPROBE_OP_OFF, CMD_DIR_WRITE, good)},
      {"an answer that is no type", probe_state(OWN_TPROBE_OP_OFF, CMD_DIR_WRITE, good)},
      {"an address past the fields", probe_state(OWN_TPROBE_OP_OFF, CMD_DIR_WRITE, good)},
  };
  bad[0].d.row.op = OWN_TPROBE_OP_GAIN;
  bad[2].d.row.nfield = VM_DEV_FIELDS_MAX + 1u;
  bad[3].d.row.ftype[0] = VM_DEV_F_F32 + 1u;
  bad[4].d.row.ftype[0] = VM_DEV_F_F32;
  bad[5].d.row.rtype[3] = 200;
  bad[6].d.naddr = 2;
  for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
    vmh_prog_t p;
    vmh_init(&p);
    const vmh_blk_t b = {.type = VM_BLK_DEVICE_OP, .state = &bad[i].d, .state_len = sizeof bad[i].d};
    vmh_block(&p, &b);
    TEST_ASSERT_TRUE_MESSAGE(vmh_has(vmh_load(&p), ERR_VM_BLK_BAD_SHAPE), bad[i].what);
  }
}
