/**
 * @file test_cmd.c
 * @brief The command contract (cmd.md): the frame header as bytes, its type byte, the answer helpers, the handlers
 *        CMD_HANDLER, CMD_HANDLER_VALUE and CMD_HANDLER_TAIL write, and a table of ops.
 */
#include <string.h>

#include "cmd.h"
#include "cmd_table.h"

#include "host_test.h"

/* ---- the header ------------------------------------------------------------------------------------------------- */

void test_cmd_header_is_type_src_key_and_seq_little_endian(void) {
  const cmd_hdr_t hdr = {.type = 0x41, .src = 0x22, .key = 0x33, .seq = 0xBEEF};
  static const uint8_t want[] = {0x41, 0x22, 0x33, 0xEF, 0xBE};
  uint8_t got[CMD_HEAD];

  memcpy(got, &hdr, sizeof got);

  TEST_ASSERT_EQUAL_HEX8_ARRAY(want, got, sizeof want);
}

void test_cmd_type_puts_the_kind_in_bits_6_and_7(void) {
  TEST_ASSERT_EQUAL_HEX8(0x00, CMD_TYPE(CMD_REQUEST));
  TEST_ASSERT_EQUAL_HEX8(0x40, CMD_TYPE(CMD_ANSWER));
  TEST_ASSERT_EQUAL_HEX8(0x80, CMD_TYPE(CMD_PUSH));
  TEST_ASSERT_EQUAL_HEX8(0xC0, CMD_TYPE(CMD_CONTROL));
}

void test_cmd_kind_of_reads_bits_6_and_7_only(void) {
  TEST_ASSERT_EQUAL_UINT8(CMD_ANSWER, CMD_KIND_OF(0x47)); /* with flags and status set */
  TEST_ASSERT_EQUAL_UINT8(CMD_CONTROL, CMD_KIND_OF(0xFF));
  TEST_ASSERT_EQUAL_UINT8(CMD_REQUEST, CMD_KIND_OF(0x3F));
  TEST_ASSERT_EQUAL_UINT8(CMD_PUSH, CMD_KIND_OF(0x80));
}

void test_cmd_src_is_board_from_the_first_board_to_the_last_only(void) {
  TEST_ASSERT_FALSE(cmd_src_is_board(CMD_SRC_NONE));
  TEST_ASSERT_TRUE(cmd_src_is_board(CMD_SRC_BOARD_FIRST));
  TEST_ASSERT_TRUE(cmd_src_is_board(CMD_SRC_BOARD_LAST));
  TEST_ASSERT_FALSE(cmd_src_is_board(CMD_SRC_CLIENT_FIRST));
  TEST_ASSERT_FALSE(cmd_src_is_board(CMD_SRC_SELF));
  TEST_ASSERT_FALSE(cmd_src_is_board(CMD_SRC_ALL));
}

void test_cmd_push_head_writes_a_push_header_with_the_key_and_the_flag(void) {
  uint8_t packet[CMD_HEAD + 2] = {0xAA, 0xAA, 0xAA, 0xAA, 0xAA, 0x11, 0x22};
  static const uint8_t urgent[] = {0x81, 0x00, 0x24, 0x00, 0x00, 0x11, 0x22};
  static const uint8_t normal[] = {0x80, 0x00, 0x30, 0x00, 0x00, 0x11, 0x22};

  cmd_push_head(packet, 0x24, CMD_SEND_URGENT);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(urgent, packet, sizeof urgent); /* the data after it untouched */

  cmd_push_head(packet, 0x30, 0);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(normal, packet, sizeof normal);
}

void test_cmd_dir_is_the_wire_byte_after_the_root_key(void) {
  TEST_ASSERT_EQUAL_UINT8(0, CMD_DIR_READ); /* router.md "Wire format": the app sends these numbers */
  TEST_ASSERT_EQUAL_UINT8(1, CMD_DIR_WRITE);
}

void test_cmd_is_request_from_a_key_and_a_direction_to_what_a_frame_carries(void) {
  const uint8_t bytes[CMD_REQUEST_MAX + 1u] = {0};

  TEST_ASSERT_FALSE(cmd_is_request((cmd_in_t){bytes, 1}));
  TEST_ASSERT_TRUE(cmd_is_request((cmd_in_t){bytes, 2}));
  TEST_ASSERT_TRUE(cmd_is_request((cmd_in_t){bytes, CMD_FRAME_MAX - CMD_HEAD + 1u}));
  TEST_ASSERT_FALSE(cmd_is_request((cmd_in_t){bytes, CMD_FRAME_MAX - CMD_HEAD + 2u}));
  TEST_ASSERT_FALSE(cmd_is_request((cmd_in_t){NULL, 2}));
}

void test_cmd_request_head_is_the_header_and_what_follows_is_the_request_after_its_key(void) {
  static const uint8_t req[] = {0x28, 0x01, 0x07, 0xAB};
  static const uint8_t want[] = {0x01, 0x22, 0x28, 0xEF, 0xBE, 0x5A};
  uint8_t head[CMD_HEAD + 1] = {[CMD_HEAD] = 0x5A};

  const cmd_in_t rest = cmd_request_head(head, (cmd_in_t){req, sizeof req}, CMD_SEND_URGENT, 0x22, 0xBEEF);

  TEST_ASSERT_EQUAL_HEX8_ARRAY(want, head, sizeof want);
  TEST_ASSERT_EQUAL_PTR(req + 1, rest.data);
  TEST_ASSERT_EQUAL_UINT32(sizeof req - 1, rest.len);
}

/* ---- answers ---------------------------------------------------------------------------------------------------- */

void test_cmd_reply_writes_the_whole_answer(void) {
  uint8_t buf[8] = {0};
  cmd_out_t out = {.data = buf, .cap = sizeof buf, .len = 5};

  TEST_ASSERT_NULL(cmd_reply(&out, "abc", 3));

  TEST_ASSERT_EQUAL_UINT32(3, out.len);
  TEST_ASSERT_EQUAL_HEX8_ARRAY("abc", buf, 3);
}

void test_cmd_reply_of_one_byte_writes_it(void) {
  uint8_t buf[2] = {0};
  cmd_out_t out = {.data = buf, .cap = sizeof buf};

  TEST_ASSERT_NULL(cmd_reply(&out, "z", 1));

  TEST_ASSERT_EQUAL_UINT32(1, out.len);
  TEST_ASSERT_EQUAL_HEX8('z', buf[0]);
}

void test_cmd_reply_of_exactly_the_room_fits(void) {
  uint8_t buf[4] = {0};
  cmd_out_t out = {.data = buf, .cap = sizeof buf};

  TEST_ASSERT_NULL(cmd_reply(&out, "abcd", 4));

  TEST_ASSERT_EQUAL_UINT32(4, out.len);
}

void test_cmd_reply_longer_than_the_room_is_out_full_and_writes_nothing(void) {
  uint8_t buf[4] = {0};
  cmd_out_t out = {.data = buf, .cap = sizeof buf, .len = 2};

  err_h e = cmd_reply(&out, "abcde", 5);

  TEST_ASSERT_EQUAL_HEX32(ERR_CMD_OUT_FULL, err_tag(e));
  TEST_ASSERT_EQUAL_UINT16(5, ERR_DATA(e, ERR_CMD_OUT_FULL)->need);
  TEST_ASSERT_EQUAL_UINT16(4, ERR_DATA(e, ERR_CMD_OUT_FULL)->cap);
  TEST_ASSERT_EQUAL_UINT8(ERR_SEV_HIGH, err_sev(e)); /* cmd.c registered its tags */
  err_free(e);
  TEST_ASSERT_EQUAL_UINT32(2, out.len);
  TEST_ASSERT_EQUAL_HEX8(0, buf[0]);
}

void test_cmd_reply_of_nothing_is_an_empty_answer(void) {
  cmd_out_t out = {.data = NULL, .cap = 0, .len = 3};

  TEST_ASSERT_NULL(cmd_reply(&out, NULL, 0));

  TEST_ASSERT_EQUAL_UINT32(0, out.len);
}

void test_cmd_append_builds_the_answer_in_pieces(void) {
  uint8_t buf[8] = {0};
  cmd_out_t out = {.data = buf, .cap = sizeof buf};

  TEST_ASSERT_NULL(cmd_append(&out, "ab", 2));
  TEST_ASSERT_NULL(cmd_append(&out, NULL, 0));
  TEST_ASSERT_NULL(cmd_append(&out, "cdefgh", 6)); /* to the last byte */

  TEST_ASSERT_EQUAL_UINT32(8, out.len);
  TEST_ASSERT_EQUAL_HEX8_ARRAY("abcdefgh", buf, 8);
}

void test_cmd_append_of_one_byte_writes_it_after_the_others(void) {
  uint8_t buf[4] = {0};
  cmd_out_t out = {.data = buf, .cap = sizeof buf};
  TEST_ASSERT_NULL(cmd_append(&out, "ab", 2));

  TEST_ASSERT_NULL(cmd_append(&out, "c", 1));

  TEST_ASSERT_EQUAL_UINT32(3, out.len);
  TEST_ASSERT_EQUAL_HEX8_ARRAY("abc", buf, 3);
}

void test_cmd_append_past_the_room_is_out_full_and_keeps_what_was_there(void) {
  uint8_t buf[4] = {0};
  cmd_out_t out = {.data = buf, .cap = sizeof buf};
  TEST_ASSERT_NULL(cmd_append(&out, "abc", 3));

  err_h e = cmd_append(&out, "de", 2);

  TEST_ASSERT_EQUAL_HEX32(ERR_CMD_OUT_FULL, err_tag(e));
  TEST_ASSERT_EQUAL_UINT16(5, ERR_DATA(e, ERR_CMD_OUT_FULL)->need);
  TEST_ASSERT_EQUAL_UINT16(4, ERR_DATA(e, ERR_CMD_OUT_FULL)->cap);
  err_free(e);
  TEST_ASSERT_EQUAL_UINT32(3, out.len);
  TEST_ASSERT_EQUAL_HEX8(0, buf[3]);
}

/* ---- handlers --------------------------------------------------------------------------------------------------- */

typedef struct {
  uint32_t calls;
} ctx_t;

typedef struct __attribute__((packed)) {
  uint8_t pin;
  uint32_t value;
} args_t;

/** @brief Answers the args back: pin, then value + 1, so a test sees the body got them. */
CMD_HANDLER(echo, ctx_t, args_t) {
  c->calls++;
  const uint8_t answer[] = {args->pin, (uint8_t)(args->value + 1)};
  return cmd_reply(out, answer, sizeof answer);
}

typedef struct __attribute__((packed)) {
  uint8_t level;
} byte_t;

/** @brief Answers its one byte back: the copy of an args of one byte is made too. */
CMD_HANDLER(byte_echo, ctx_t, byte_t) {
  c->calls++;
  return cmd_reply(out, &args->level, 1);
}

CMD_HANDLER(nothing, ctx_t, cmd_none_t) {
  c->calls++;
  return cmd_reply(out, "ok", 2);
}

void test_cmd_handler_of_a_payload_of_its_args_size_calls_its_body_with_them(void) {
  ctx_t ctx = {0};
  const uint8_t payload[] = {0x07, 0x10, 0x00, 0x00, 0x00}; /* pin 7, value 16 */
  uint8_t buf[8];
  cmd_out_t out = {.data = buf, .cap = sizeof buf};

  TEST_ASSERT_NULL(echo(&ctx, (cmd_in_t){.data = payload, .len = sizeof payload}, &out));

  TEST_ASSERT_EQUAL_UINT32(1, ctx.calls);
  TEST_ASSERT_EQUAL_UINT32(2, out.len);
  TEST_ASSERT_EQUAL_HEX8(0x07, buf[0]);
  TEST_ASSERT_EQUAL_HEX8(0x11, buf[1]);
}

void test_cmd_handler_of_one_byte_args_gives_its_body_that_byte(void) {
  ctx_t ctx = {0};
  const uint8_t payload[] = {0xA5};
  uint8_t buf[2] = {0};
  cmd_out_t out = {.data = buf, .cap = sizeof buf};

  TEST_ASSERT_NULL(byte_echo(&ctx, (cmd_in_t){.data = payload, .len = 1}, &out));

  TEST_ASSERT_EQUAL_UINT32(1, ctx.calls);
  TEST_ASSERT_EQUAL_UINT32(1, out.len);
  TEST_ASSERT_EQUAL_HEX8(0xA5, buf[0]);
}

void test_cmd_handler_of_a_payload_of_another_size_is_bad_len_and_runs_no_body(void) {
  ctx_t ctx = {0};
  const uint8_t payload[6] = {0};
  cmd_out_t out = {.data = NULL, .cap = 0};

  err_h shorter = echo(&ctx, (cmd_in_t){.data = payload, .len = 4}, &out);
  err_h longer = echo(&ctx, (cmd_in_t){.data = payload, .len = 6}, &out);

  TEST_ASSERT_EQUAL_HEX32(ERR_CMD_BAD_LEN, err_tag(shorter));
  TEST_ASSERT_EQUAL_UINT16(4, ERR_DATA(shorter, ERR_CMD_BAD_LEN)->got);
  TEST_ASSERT_EQUAL_UINT16(5, ERR_DATA(shorter, ERR_CMD_BAD_LEN)->need);
  TEST_ASSERT_EQUAL_HEX32(ERR_CMD_BAD_LEN, err_tag(longer));
  TEST_ASSERT_EQUAL_UINT16(6, ERR_DATA(longer, ERR_CMD_BAD_LEN)->got);
  err_free(shorter);
  err_free(longer);
  TEST_ASSERT_EQUAL_UINT32(0, ctx.calls);
}

void test_cmd_handler_of_no_args_takes_an_empty_payload_only(void) {
  ctx_t ctx = {0};
  uint8_t buf[4];
  cmd_out_t out = {.data = buf, .cap = sizeof buf};
  const uint8_t one = 1;

  TEST_ASSERT_NULL(nothing(&ctx, (cmd_in_t){.data = NULL, .len = 0}, &out));
  err_h e = nothing(&ctx, (cmd_in_t){.data = &one, .len = 1}, &out);

  TEST_ASSERT_EQUAL_HEX32(ERR_CMD_BAD_LEN, err_tag(e));
  TEST_ASSERT_EQUAL_UINT16(0, ERR_DATA(e, ERR_CMD_BAD_LEN)->need);
  err_free(e);
  TEST_ASSERT_EQUAL_UINT32(1, ctx.calls);
}

#define NO_VALUE 0xEEu /**< The pin twice leaves its value alone for */
#define BAD_PIN  0xFFu /**< The pin twice refuses, after it wrote its value */

/** @brief Answers twice the pin, but for the two pins above. */
CMD_HANDLER_VALUE(twice, ctx_t, byte_t, uint32_t) {
  c->calls++;
  if (args->level == NO_VALUE) {
    return NULL;
  }
  *value = args->level * 2u;
  ERR_CHECK(args->level != BAD_PIN, ERR_BAD_ARG);
  return NULL;
}

static err_h call_twice(ctx_t* ctx, uint8_t pin, cmd_out_t* out) {
  return twice(ctx, (cmd_in_t){.data = &pin, .len = 1}, out);
}

void test_cmd_handler_value_answers_what_its_body_put_in_the_value(void) {
  ctx_t ctx = {0};
  uint8_t buf[8];
  cmd_out_t out = {.data = buf, .cap = sizeof buf};
  static const uint8_t want[] = {0x90, 0x01, 0x00, 0x00}; /* 200 * 2 */

  TEST_ASSERT_NULL(call_twice(&ctx, 200, &out));

  TEST_ASSERT_EQUAL_UINT32(sizeof want, out.len);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(want, buf, sizeof want);
}

void test_cmd_handler_value_answers_zero_when_its_body_left_the_value_alone(void) {
  ctx_t ctx = {0};
  uint8_t buf[] = {0xAA, 0xAA, 0xAA, 0xAA};
  cmd_out_t out = {.data = buf, .cap = sizeof buf};
  static const uint8_t want[4] = {0};

  TEST_ASSERT_NULL(call_twice(&ctx, NO_VALUE, &out));

  TEST_ASSERT_EQUAL_UINT32(sizeof want, out.len);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(want, buf, sizeof want);
}

void test_cmd_handler_value_answers_nothing_when_its_body_fails(void) {
  ctx_t ctx = {0};
  uint8_t buf[] = {0xAA, 0xAA, 0xAA, 0xAA};
  cmd_out_t out = {.data = buf, .cap = sizeof buf};

  err_h e = call_twice(&ctx, BAD_PIN, &out);

  TEST_ASSERT_EQUAL_HEX32(ERR_BAD_ARG, err_tag(e));
  err_free(e);
  TEST_ASSERT_EQUAL_UINT32(0, out.len);
  TEST_ASSERT_EACH_EQUAL_HEX8(0xAA, buf, sizeof buf);
}

void test_cmd_handler_value_of_a_payload_of_another_size_runs_no_body(void) {
  ctx_t ctx = {0};
  uint8_t buf[4];
  cmd_out_t out = {.data = buf, .cap = sizeof buf};
  const uint8_t two[2] = {0};

  err_h e = twice(&ctx, (cmd_in_t){.data = two, .len = sizeof two}, &out);

  TEST_ASSERT_EQUAL_HEX32(ERR_CMD_BAD_LEN, err_tag(e));
  err_free(e);
  TEST_ASSERT_EQUAL_UINT32(0, ctx.calls);
}

void test_cmd_handler_value_that_does_not_fit_the_answer_is_out_full(void) {
  ctx_t ctx = {0};
  uint8_t buf[3];
  cmd_out_t out = {.data = buf, .cap = sizeof buf};

  err_h e = call_twice(&ctx, 1, &out);

  TEST_ASSERT_EQUAL_HEX32(ERR_CMD_OUT_FULL, err_tag(e));
  err_free(e);
  TEST_ASSERT_EQUAL_UINT32(0, out.len);
}

typedef struct __attribute__((packed)) {
  uint8_t addr;
  uint8_t reg;
} head_t;

static struct {
  uint32_t calls;
  uint8_t addr, reg;
  const uint8_t* tail;
  uint32_t tail_len;
} s_tail;

CMD_HANDLER_TAIL(raw, void, head_t) {
  s_tail.calls++;
  s_tail.addr = args->addr;
  s_tail.reg = args->reg;
  s_tail.tail = tail;
  s_tail.tail_len = tail_len;
  return NULL;
}

void test_cmd_handler_tail_gives_the_head_and_the_bytes_after_it(void) {
  memset(&s_tail, 0, sizeof s_tail);
  const uint8_t payload[] = {0x50, 0x0A, 1, 2, 3};
  cmd_out_t out = {0};

  TEST_ASSERT_NULL(raw(NULL, (cmd_in_t){.data = payload, .len = sizeof payload}, &out));

  TEST_ASSERT_EQUAL_UINT32(1, s_tail.calls);
  TEST_ASSERT_EQUAL_HEX8(0x50, s_tail.addr);
  TEST_ASSERT_EQUAL_HEX8(0x0A, s_tail.reg);
  TEST_ASSERT_EQUAL_PTR(payload + 2, s_tail.tail);
  TEST_ASSERT_EQUAL_UINT32(3, s_tail.tail_len);
}

void test_cmd_handler_tail_of_the_head_alone_has_an_empty_tail(void) {
  memset(&s_tail, 0, sizeof s_tail);
  const uint8_t payload[] = {0x50, 0x0A};
  cmd_out_t out = {0};

  TEST_ASSERT_NULL(raw(NULL, (cmd_in_t){.data = payload, .len = sizeof payload}, &out));

  TEST_ASSERT_EQUAL_UINT32(1, s_tail.calls);
  TEST_ASSERT_EQUAL_UINT32(0, s_tail.tail_len);
}

void test_cmd_handler_tail_of_less_than_the_head_is_bad_len_and_runs_no_body(void) {
  memset(&s_tail, 0, sizeof s_tail);
  const uint8_t payload[] = {0x50};
  cmd_out_t out = {0};

  err_h e = raw(NULL, (cmd_in_t){.data = payload, .len = sizeof payload}, &out);

  TEST_ASSERT_EQUAL_HEX32(ERR_CMD_BAD_LEN, err_tag(e));
  TEST_ASSERT_EQUAL_UINT16(1, ERR_DATA(e, ERR_CMD_BAD_LEN)->got);
  TEST_ASSERT_EQUAL_UINT16(2, ERR_DATA(e, ERR_CMD_BAD_LEN)->need);
  err_free(e);
  TEST_ASSERT_EQUAL_UINT32(0, s_tail.calls);
}

/* ---- a table of ops --------------------------------------------------------------------------------------------- */

typedef struct __attribute__((packed)) {
  uint16_t mv;
  uint8_t on;
} psu_t;

#define TT_OPERATIONS(X, P)                   \
  X(P, OP_PSU,    0x03, cmd_none_t, psu_t, 0) \
  X(P, OP_LEVEL,  0x07, uint8_t,    uint16_t, 0)
CMD_TABLE_DECLARE(TT)
#define MODULE_ID_TT 0x55

CMD_HANDLER_VALUE(read_psu, void, TT_key_OP_PSU_t, TT_value_OP_PSU_t) {
  value->mv = 0x1234;
  value->on = 1;
  return NULL;
}

void test_cmd_table_declares_the_codes_and_types_of_its_ops(void) {
  TEST_ASSERT_EQUAL_INT(0x03, TT_OP_PSU);
  TEST_ASSERT_EQUAL_INT(0x07, TT_OP_LEVEL);
  TEST_ASSERT_EQUAL_size_t(0, sizeof(TT_key_OP_PSU_t));
  TEST_ASSERT_EQUAL_size_t(3, sizeof(TT_value_OP_PSU_t));
  TEST_ASSERT_EQUAL_size_t(1, sizeof(TT_key_OP_LEVEL_t));
  TEST_ASSERT_EQUAL_size_t(2, sizeof(TT_value_OP_LEVEL_t));
}

void test_cmd_handler_value_of_a_table_op_answers_its_packed_value(void) {
  uint8_t buf[8];
  cmd_out_t out = {.data = buf, .cap = sizeof buf};
  static const uint8_t want[] = {0x34, 0x12, 0x01};

  TEST_ASSERT_NULL(read_psu(NULL, (cmd_in_t){0}, &out));

  TEST_ASSERT_EQUAL_UINT32(3, out.len);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(want, buf, sizeof want);
}

void test_cmd_request_write_is_the_key_the_side_the_op_and_the_packed_value(void) {
  static const uint8_t psu[] = {0x55, 0x01, 0x03, 0x34, 0x12, 0x01};
  static const uint8_t level[] = {0x55, 0x01, 0x07, 0xCD, 0xAB};

  const cmd_in_t fields = CMD_REQUEST_WRITE(TT, OP_PSU, .mv = 0x1234, .on = 1);
  const cmd_in_t scalar = CMD_REQUEST_WRITE(TT, OP_LEVEL, 0xABCD);

  TEST_ASSERT_EQUAL_UINT32(sizeof psu, fields.len);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(psu, fields.data, sizeof psu);
  TEST_ASSERT_EQUAL_UINT32(sizeof level, scalar.len);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(level, scalar.data, sizeof level);
}

void test_cmd_request_read_has_the_ops_key_or_nothing_after_the_op(void) {
  static const uint8_t level[] = {0x55, 0x00, 0x07, 0x09};
  static const uint8_t psu[] = {0x55, 0x00, 0x03};

  const cmd_in_t keyed = CMD_REQUEST_READ(TT, OP_LEVEL, 9);
  const cmd_in_t bare = CMD_REQUEST_READ(TT, OP_PSU);

  TEST_ASSERT_EQUAL_UINT32(sizeof level, keyed.len);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(level, keyed.data, sizeof level);
  TEST_ASSERT_EQUAL_UINT32(CMD_REQUEST_HEAD, bare.len);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(psu, bare.data, sizeof psu);
}
