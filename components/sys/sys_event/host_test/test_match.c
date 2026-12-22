/**
 * @file test_match.c
 * @brief The event's key and its filters (sys_event.md "Logic"): a tag of module and code, sys_event_match with each
 *        field exact or "any", the events tables' tags, flags, lanes and payloads, and the numbers the app reads.
 */
#include <stddef.h>

#include "evtest.h"

void setUp(void) {
  ev_setup();
}

void tearDown(void) {
  ev_teardown();
}

/** @brief An event of `tag` from `source` on `channel` with `flags`, for sys_event_match. */
static sys_event_t event_of(uint32_t tag, uint16_t source, uint16_t channel, uint16_t flags) {
  return (sys_event_t){.key = {.tag = tag, .source = source, .channel = channel}, .flags = flags};
}

/* ---- tags and the numbers of the wire --------------------------------------------------------------------------- */

void test_match_tag_is_the_module_over_the_code(void) {
  TEST_ASSERT_EQUAL_HEX32(0x00700003, EVT_TAG(0x70, 0x03));
  TEST_ASSERT_EQUAL_HEX32(0x8041FFFE, EVT_TAG(0x8041, 0x1FFFE)); /* a code is 16 bits: the rest is cut */
  TEST_ASSERT_EQUAL_HEX16(0x8041, EVT_MODULE(0x8041FFFEu));
  TEST_ASSERT_EQUAL_HEX16(0xFFFE, EVT_CODE(0x8041FFFEu));
  TEST_ASSERT_EQUAL_HEX16(0x8041, SYS_EVENT_MODULE_TYPE(0x0041));
}

void test_match_event_layout_and_the_any_values_are_the_apps(void) {
  /* sys_event.h: [tag u32][source u16][channel u16][t_ms u64][flags u16][len u16][payload] */
  TEST_ASSERT_EQUAL_size_t(0, offsetof(sys_event_t, key.tag));
  TEST_ASSERT_EQUAL_size_t(4, offsetof(sys_event_t, key.source));
  TEST_ASSERT_EQUAL_size_t(6, offsetof(sys_event_t, key.channel));
  TEST_ASSERT_EQUAL_size_t(8, offsetof(sys_event_t, t_ms));
  TEST_ASSERT_EQUAL_size_t(16, offsetof(sys_event_t, flags));
  TEST_ASSERT_EQUAL_size_t(18, offsetof(sys_event_t, len));
  TEST_ASSERT_EQUAL_size_t(20, offsetof(sys_event_t, data));
  TEST_ASSERT_EQUAL_HEX16(0xFFFF, SYS_EVENT_ANY_SOURCE);
  TEST_ASSERT_EQUAL_HEX16(0xFFFF, SYS_EVENT_ANY_CHANNEL);
  TEST_ASSERT_EQUAL_HEX16(0xFFFF, SYS_EVENT_ANY_CODE);
  TEST_ASSERT_EQUAL_HEX32(0xFFFFFFFF, SYS_EVENT_ANY_TAG);
  TEST_ASSERT_EQUAL_HEX32(0xFFFF0000, SYS_EVENT_ANY_NOTIFY);
  TEST_ASSERT_EQUAL_HEX16(0x0001, SYS_EVENT_NOTIFY);
}

void test_match_lane_is_bits_4_to_7_of_the_flags(void) {
  TEST_ASSERT_EQUAL_HEX16(0x0000, SYS_EVENT_FLAG_LANE(SYS_EVENT_LANE_SYS));
  TEST_ASSERT_EQUAL_HEX16(0x0010, SYS_EVENT_FLAG_LANE(SYS_EVENT_LANE_DEVICE));
  TEST_ASSERT_EQUAL_UINT32(SYS_EVENT_LANE_DEVICE, SYS_EVENT_LANE_OF(0x8011u)); /* the other bits are not the lane */
  TEST_ASSERT_EQUAL_UINT32(SYS_EVENT_LANE_SYS, SYS_EVENT_LANE_OF(0xFF0Fu));
  TEST_ASSERT_EQUAL_UINT32(15, SYS_EVENT_LANE_OF(0x00F0u));
  TEST_ASSERT_EQUAL_INT(SYS_EVENT_RUN_QUEUED_SYS, SYS_EVENT_RUN_QUEUED_IN(SYS_EVENT_LANE_SYS));
  TEST_ASSERT_EQUAL_INT(SYS_EVENT_RUN_QUEUED_DEVICE, SYS_EVENT_RUN_QUEUED_IN(SYS_EVENT_LANE_DEVICE));
}

/* ---- events tables ---------------------------------------------------------------------------------------------- */

void test_match_table_gives_each_row_its_modules_tag_its_flags_and_its_lane(void) {
  TEST_ASSERT_EQUAL_HEX32(0x00700001, TA_EV_PING);
  TEST_ASSERT_EQUAL_HEX32(0x00700004, TA_EV_BIG);
  TEST_ASSERT_EQUAL_HEX32(0x00710002, TB_EV_COUNT);
  TEST_ASSERT_EQUAL_HEX16(0x0000, TA_EV_PING_FLAGS);
  TEST_ASSERT_EQUAL_HEX16(0x0001, TA_EV_ALARM_FLAGS); /* NOTIFY, lane SYS */
  TEST_ASSERT_EQUAL_HEX16(0x0010, TB_EV_PING_FLAGS);  /* lane DEVICE */
  TEST_ASSERT_EQUAL_HEX16(0x0011, TB_EV_COUNT_FLAGS); /* NOTIFY, lane DEVICE */
  TEST_ASSERT_EQUAL_UINT32(MODULE_TA, TA_EV_MODULE);
  TEST_ASSERT_EQUAL_UINT32(SYS_EVENT_LANE_DEVICE, TB_EV_LANE);
}

void test_match_table_payloads_are_packed_as_their_fields(void) {
  TEST_ASSERT_EQUAL_size_t(0, sizeof(evt_data_TA_EV_PING_t));
  TEST_ASSERT_EQUAL_size_t(2, sizeof(evt_data_TA_EV_ALARM_t));
  TEST_ASSERT_EQUAL_size_t(SYS_EVENT_DATA_MAX, sizeof(evt_data_TA_EV_BIG_t));
}

void test_match_publish_macro_sends_the_tables_tag_flags_and_payload(void) {
  sub(ANY_KEY, &s_a, SYS_EVENT_RUN_INLINE);

  TEST_ASSERT_NULL(SYS_EVENT_PUBLISH(TA_EV_ALARM, 9, 3, .mA = 0x1234));

  TEST_ASSERT_EQUAL_UINT32(1, s_logged);
  TEST_ASSERT_EQUAL_HEX32(TA_EV_ALARM, s_log[0].key.tag);
  TEST_ASSERT_EQUAL_UINT16(9, s_log[0].key.source);
  TEST_ASSERT_EQUAL_UINT16(3, s_log[0].key.channel);
  TEST_ASSERT_EQUAL_HEX16(SYS_EVENT_NOTIFY, s_log[0].flags);
  TEST_ASSERT_EQUAL_UINT16(2, s_log[0].len);
  TEST_ASSERT_EQUAL_HEX8(0x34, s_log[0].data[0]); /* little-endian, as it goes on the wire */
  TEST_ASSERT_EQUAL_HEX8(0x12, s_log[0].data[1]);
}

void test_match_data_view_reads_the_payload_as_its_rows_type(void) {
  uint8_t raw[sizeof(sys_event_t) + 2] __attribute__((aligned(4))) = {0};
  sys_event_t* e = (sys_event_t*)raw;
  e->key.tag = TA_EV_ALARM;
  e->len = 2;
  e->data[0] = 0xE8;
  e->data[1] = 0x03;

  TEST_ASSERT_EQUAL_UINT16(1000, SYS_EVENT_DATA(e, TA_EV_ALARM)->mA);
}

/* ---- sys_event_match -------------------------------------------------------------------------------------------- */

void test_match_exact_key_passes_only_its_own_event(void) {
  const sys_event_key_t f = {.tag = TA_EV_PING, .source = 5, .channel = 2};
  const sys_event_t same = event_of(TA_EV_PING, 5, 2, 0);
  const sys_event_t other_tag = event_of(TA_EV_ALARM, 5, 2, 0);
  const sys_event_t other_source = event_of(TA_EV_PING, 6, 2, 0);
  const sys_event_t other_channel = event_of(TA_EV_PING, 5, 3, 0);

  TEST_ASSERT_TRUE(sys_event_match(&f, &same));
  TEST_ASSERT_FALSE(sys_event_match(&f, &other_tag));
  TEST_ASSERT_FALSE(sys_event_match(&f, &other_source));
  TEST_ASSERT_FALSE(sys_event_match(&f, &other_channel));
}

void test_match_filter_of_a_tag_passes_it_from_any_source_and_channel(void) {
  const sys_event_key_t f = SYS_EVENT_FILTER(TA_EV_PING);
  const sys_event_t one = event_of(TA_EV_PING, 5, 2, 0);
  const sys_event_t other_place = event_of(TA_EV_PING, 0x1234, 0x0777, 0);
  const sys_event_t other_tag = event_of(TA_EV_ALARM, 5, 2, 0);

  TEST_ASSERT_TRUE(sys_event_match(&f, &one));
  TEST_ASSERT_TRUE(sys_event_match(&f, &other_place));
  TEST_ASSERT_FALSE(sys_event_match(&f, &other_tag));
}

void test_match_any_source_and_any_channel_pass_every_one_and_keep_the_rest(void) {
  const sys_event_key_t any_src = {.tag = TA_EV_PING, .source = SYS_EVENT_ANY_SOURCE, .channel = 2};
  const sys_event_key_t any_ch = {.tag = TA_EV_PING, .source = 5, .channel = SYS_EVENT_ANY_CHANNEL};
  const sys_event_t e = event_of(TA_EV_PING, 0x1234, 0x0777, 0);
  const sys_event_t src_ok = event_of(TA_EV_PING, 0x1234, 2, 0);
  const sys_event_t ch_ok = event_of(TA_EV_PING, 5, 0x0777, 0);

  TEST_ASSERT_TRUE(sys_event_match(&any_src, &src_ok));
  TEST_ASSERT_FALSE(sys_event_match(&any_src, &e)); /* the channel still has to be 2 */
  TEST_ASSERT_TRUE(sys_event_match(&any_ch, &ch_ok));
  TEST_ASSERT_FALSE(sys_event_match(&any_ch, &e)); /* the source still has to be 5 */
}

void test_match_any_tag_passes_every_event_of_the_source_and_channel(void) {
  const sys_event_key_t f = {.tag = SYS_EVENT_ANY_TAG, .source = 5, .channel = 2};
  const sys_event_t a = event_of(TA_EV_PING, 5, 2, 0);
  const sys_event_t b = event_of(EVT_TAG(0x0001, 0x0001), 5, 2, 0);
  const sys_event_t elsewhere = event_of(TA_EV_PING, 5, 1, 0);

  TEST_ASSERT_TRUE(sys_event_match(&f, &a));
  TEST_ASSERT_TRUE(sys_event_match(&f, &b));
  TEST_ASSERT_FALSE(sys_event_match(&f, &elsewhere));
}

void test_match_any_notify_passes_the_events_with_notify_only(void) {
  const sys_event_key_t f = {.tag = SYS_EVENT_ANY_NOTIFY, .source = SYS_EVENT_ANY_SOURCE,
                             .channel = SYS_EVENT_ANY_CHANNEL};
  const sys_event_t notify = event_of(TA_EV_ALARM, 5, 2, SYS_EVENT_NOTIFY | SYS_EVENT_FLAG_LANE(1));
  const sys_event_t quiet = event_of(TA_EV_PING, 5, 2, 0x00FEu); /* every bit but NOTIFY's */
  const sys_event_t tag_like_the_filter = event_of(SYS_EVENT_ANY_NOTIFY, 5, 2, 0);

  TEST_ASSERT_TRUE(sys_event_match(&f, &notify));
  TEST_ASSERT_FALSE(sys_event_match(&f, &quiet));
  TEST_ASSERT_FALSE(sys_event_match(&f, &tag_like_the_filter));
}

void test_match_any_code_passes_every_event_of_its_module_only(void) {
  const sys_event_key_t f = {.tag = EVT_TAG(MODULE_TA, SYS_EVENT_ANY_CODE), .source = SYS_EVENT_ANY_SOURCE,
                             .channel = SYS_EVENT_ANY_CHANNEL};
  const sys_event_t first = event_of(TA_EV_PING, 1, 1, 0);
  const sys_event_t last = event_of(EVT_TAG(MODULE_TA, 0xFFFE), 1, 1, 0);
  const sys_event_t other_module = event_of(TB_EV_PING, 1, 1, 0);

  TEST_ASSERT_TRUE(sys_event_match(&f, &first));
  TEST_ASSERT_TRUE(sys_event_match(&f, &last));
  TEST_ASSERT_FALSE(sys_event_match(&f, &other_module));
}

void test_match_any_code_still_wants_the_source_and_channel(void) {
  const sys_event_key_t f = {.tag = EVT_TAG(MODULE_TA, SYS_EVENT_ANY_CODE), .source = 5, .channel = 2};
  const sys_event_t other_source = event_of(TA_EV_PING, 4, 2, 0);
  const sys_event_t other_channel = event_of(TA_EV_PING, 5, 1, 0);

  TEST_ASSERT_FALSE(sys_event_match(&f, &other_source));
  TEST_ASSERT_FALSE(sys_event_match(&f, &other_channel));
}

void test_match_any_notify_still_wants_the_source_and_channel(void) {
  const sys_event_key_t f = {.tag = SYS_EVENT_ANY_NOTIFY, .source = 5, .channel = 2};
  const sys_event_t other_source = event_of(TA_EV_ALARM, 4, 2, SYS_EVENT_NOTIFY);
  const sys_event_t other_channel = event_of(TA_EV_ALARM, 5, 3, SYS_EVENT_NOTIFY);
  const sys_event_t here = event_of(TA_EV_ALARM, 5, 2, SYS_EVENT_NOTIFY);

  TEST_ASSERT_FALSE(sys_event_match(&f, &other_source));
  TEST_ASSERT_FALSE(sys_event_match(&f, &other_channel));
  TEST_ASSERT_TRUE(sys_event_match(&f, &here));
}
