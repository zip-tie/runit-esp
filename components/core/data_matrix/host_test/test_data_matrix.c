/**
 * @file test_data_matrix.c
 * @brief The switch of the ports (data_matrix.md): registering and its refusals, links and their bounds, what a send,
 *        a send to one port and a send to all but one hand on, data_matrix_linked, and the links' list.
 *
 * Probe ports keep what their input got (dmtest.h); every test unregisters them, and the switch must then hold no
 * link. Places are the table's, taken from the lowest free one: the tests count on that only where they say so.
 */
#include "host_err.h"
#include "dmtest.h"

void setUp(void) {
  dm_setup();
}

void tearDown(void) {
  dm_teardown();
}

/* ---- registering ------------------------------------------------------------------------------------------------ */

void test_data_matrix_register_of_null_is_bad_arg(void) {
  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, data_matrix_register(NULL));
}

void test_data_matrix_register_takes_the_lowest_free_place(void) {
  reg(0);
  reg(1);
  reg(2);
  TEST_ASSERT_EQUAL_UINT8(0, s_p[0].port.place);
  TEST_ASSERT_EQUAL_UINT8(1, s_p[1].port.place);
  TEST_ASSERT_EQUAL_UINT8(2, s_p[2].port.place);

  TEST_ASSERT_NULL(data_matrix_unregister(&s_p[1].port));
  reg(3);

  TEST_ASSERT_EQUAL_UINT8(1, s_p[3].port.place);
}

void test_data_matrix_register_of_a_name_already_registered_is_bad_arg_and_keeps_the_first(void) {
  reg_as(0, 0x0123);
  s_p[1].port.id = 0x0123;
  s_p[1].port.place = 7;

  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, data_matrix_register(&s_p[1].port));

  TEST_ASSERT_EQUAL_UINT8(7, s_p[1].port.place); /* the refused port is not touched */
  TEST_ASSERT_TRUE(data_matrix_send_to(&s_p[2].port, 0x0123, 0, (cmd_in_t){(const uint8_t*)"x", 1}, (cmd_in_t){0}));
  TEST_ASSERT_EQUAL_STRING("0", seen());
  reg(3); /* the refusal took no place: the next port gets place 1 */
  TEST_ASSERT_EQUAL_UINT8(1, s_p[3].port.place);
}

void test_data_matrix_register_of_the_same_port_twice_is_bad_arg(void) {
  reg(0);

  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, data_matrix_register(&s_p[0].port));

  TEST_ASSERT_EQUAL_UINT8(0, s_p[0].port.place);
}

void test_data_matrix_names_differ_by_their_kind_byte_as_well(void) {
  reg_as(0, DATA_MATRIX_PORT(DATA_MATRIX_PORT_MODULE, 0x2A));
  reg_as(1, DATA_MATRIX_PORT(DATA_MATRIX_PORT_SESSION | 0x01, 0x2A));
  reg_as(2, DATA_MATRIX_PORT(DATA_MATRIX_PORT_PROVIDER, 0x2A));

  TEST_ASSERT_TRUE(data_matrix_send_to(&s_p[9].port, 0x812A, 0, (cmd_in_t){(const uint8_t*)"x", 1}, (cmd_in_t){0}));
  TEST_ASSERT_TRUE(data_matrix_send_to(&s_p[9].port, 0x012A, 0, (cmd_in_t){(const uint8_t*)"x", 1}, (cmd_in_t){0}));
  TEST_ASSERT_TRUE(data_matrix_send_to(&s_p[9].port, 0x002A, 0, (cmd_in_t){(const uint8_t*)"x", 1}, (cmd_in_t){0}));

  TEST_ASSERT_EQUAL_STRING("120", seen());
}

void test_data_matrix_port_name_has_its_kind_in_the_high_byte(void) {
  TEST_ASSERT_EQUAL_HEX16(0x0023, DATA_MATRIX_PORT(DATA_MATRIX_PORT_MODULE, 0x23));
  TEST_ASSERT_EQUAL_HEX16(0x0105, DATA_MATRIX_PORT(DATA_MATRIX_PORT_PROVIDER, 0x05));
  TEST_ASSERT_EQUAL_HEX16(0x8323, DATA_MATRIX_PORT(DATA_MATRIX_PORT_SESSION | 0x03, 0x23));
}

void test_data_matrix_register_past_the_last_place_is_full_until_a_place_is_free(void) {
  for (uint32_t i = 0; i < CONFIG_DATA_MATRIX_PORTS; i++) {
    reg(i);
  }
  TEST_ASSERT_EQUAL_UINT8(CONFIG_DATA_MATRIX_PORTS - 1, s_p[CONFIG_DATA_MATRIX_PORTS - 1].port.place);

  err_h e = data_matrix_register(&s_p[CONFIG_DATA_MATRIX_PORTS].port);
  TEST_ASSERT_EQUAL_HEX32(ERR_FULL, err_tag(e));
  TEST_ASSERT_EQUAL_UINT32(CONFIG_DATA_MATRIX_PORTS, ERR_DATA(e, ERR_FULL)->max);
  TEST_ASSERT_ERR_ONLY(ERR_FULL, e);

  TEST_ASSERT_NULL(data_matrix_unregister(&s_p[5].port));
  reg(CONFIG_DATA_MATRIX_PORTS);
  TEST_ASSERT_EQUAL_UINT8(5, s_p[CONFIG_DATA_MATRIX_PORTS].port.place);
}

/* ---- unregistering ---------------------------------------------------------------------------------------------- */

void test_data_matrix_unregister_of_null_is_bad_arg(void) {
  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, data_matrix_unregister(NULL));
}

void test_data_matrix_unregister_of_a_port_never_registered_is_bad_arg_and_leaves_the_one_at_its_place(void) {
  reg(0); /* place 0, the place an unregistered port's zeroed `place` names */
  reg(2);
  link_ok(pid(0), pid(2));
  s_p[3].port.id = pid(0); /* even with the registered one's name */

  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, data_matrix_unregister(&s_p[3].port));

  TEST_ASSERT_TRUE(data_matrix_linked(&s_p[0].port));
  TEST_ASSERT_EQUAL_UINT32(1, data_matrix_links(NULL, 0));
}

void test_data_matrix_unregister_twice_is_bad_arg_the_second_time(void) {
  reg(0);
  TEST_ASSERT_NULL(data_matrix_unregister(&s_p[0].port));

  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, data_matrix_unregister(&s_p[0].port));
}

void test_data_matrix_unregister_of_a_port_whose_place_is_out_of_the_table_is_bad_arg(void) {
  s_p[0].port.place = 0xFF;

  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, data_matrix_unregister(&s_p[0].port));
}

void test_data_matrix_unregister_frees_the_name(void) {
  reg(0);
  TEST_ASSERT_NULL(data_matrix_unregister(&s_p[0].port));

  TEST_ASSERT_FALSE(data_matrix_send_to(&s_p[1].port, pid(0), 0, (cmd_in_t){(const uint8_t*)"x", 1}, (cmd_in_t){0}));
  reg_as(1, pid(0));
  TEST_ASSERT_TRUE(data_matrix_send_to(&s_p[2].port, pid(0), 0, (cmd_in_t){(const uint8_t*)"x", 1}, (cmd_in_t){0}));
  TEST_ASSERT_EQUAL_STRING("1", seen());
}

void test_data_matrix_unregister_takes_its_links_out_and_to_it_and_keeps_the_others(void) {
  for (uint32_t i = 0; i < 5; i++) {
    reg(i);
  }
  link_ok(pid(0), pid(1));
  link_ok(pid(0), pid(2)); /* 0 -> 1, 2, 3: 2 is in the middle of 0's targets */
  link_ok(pid(0), pid(3));
  link_ok(pid(2), pid(0));
  link_ok(pid(2), pid(4));
  link_ok(pid(4), pid(2));
  link_ok(pid(4), pid(1));

  TEST_ASSERT_NULL(data_matrix_unregister(&s_p[2].port));

  data_matrix_link_t got[8];
  TEST_ASSERT_EQUAL_UINT32(3, data_matrix_links(got, 8));
  TEST_ASSERT_EQUAL_HEX16(pid(0), got[0].from); /* by place, then in the order the kept targets were linked */
  TEST_ASSERT_EQUAL_HEX16(pid(1), got[0].to);
  TEST_ASSERT_EQUAL_HEX16(pid(0), got[1].from);
  TEST_ASSERT_EQUAL_HEX16(pid(3), got[1].to);
  TEST_ASSERT_EQUAL_HEX16(pid(4), got[2].from);
  TEST_ASSERT_EQUAL_HEX16(pid(1), got[2].to);
  data_matrix_send(&s_p[0].port, 0, (cmd_in_t){(const uint8_t*)"x", 1}, (cmd_in_t){0});
  data_matrix_send(&s_p[4].port, 0, (cmd_in_t){(const uint8_t*)"y", 1}, (cmd_in_t){0});
  TEST_ASSERT_EQUAL_STRING("131", seen());
  TEST_ASSERT_EQUAL_UINT32(0, s_p[2].calls);
}

void test_data_matrix_a_port_at_the_place_of_an_unregistered_one_has_none_of_its_links(void) {
  reg(0);
  reg(1);
  reg(2);
  link_ok(pid(0), pid(1));
  link_ok(pid(0), pid(2));
  TEST_ASSERT_NULL(data_matrix_unregister(&s_p[0].port));

  reg(3); /* takes place 0 */

  TEST_ASSERT_EQUAL_UINT8(0, s_p[3].port.place);
  TEST_ASSERT_FALSE(data_matrix_linked(&s_p[3].port));
  data_matrix_send(&s_p[3].port, 0, (cmd_in_t){(const uint8_t*)"x", 1}, (cmd_in_t){0});
  TEST_ASSERT_EQUAL_STRING("", seen());
  TEST_ASSERT_EQUAL_UINT32(0, data_matrix_links(NULL, 0));
}

/* ---- connecting ------------------------------------------------------------------------------------------------- */

void test_data_matrix_connect_of_null_is_bad_arg(void) {
  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, data_matrix_connect(NULL));
}

void test_data_matrix_connect_of_an_unknown_port_on_either_side_is_bad_arg(void) {
  reg(0);
  const data_matrix_link_t no_from = {.from = pid(1), .to = pid(0)};
  const data_matrix_link_t no_to = {.from = pid(0), .to = pid(1)};

  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, data_matrix_connect(&no_from));
  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, data_matrix_connect(&no_to));

  TEST_ASSERT_EQUAL_UINT32(0, data_matrix_links(NULL, 0));
}

void test_data_matrix_connect_of_a_port_to_itself_is_bad_arg(void) {
  reg(0);
  const data_matrix_link_t self = {.from = pid(0), .to = pid(0)};

  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, data_matrix_connect(&self));

  TEST_ASSERT_FALSE(data_matrix_linked(&s_p[0].port));
}

void test_data_matrix_connect_to_a_port_with_no_input_is_bad_arg_but_from_it_is_a_link(void) {
  reg(0);
  s_p[1].port.in = NULL;
  reg(1);
  const data_matrix_link_t to_mute = {.from = pid(0), .to = pid(1)};

  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, data_matrix_connect(&to_mute));
  link_ok(pid(1), pid(0));

  TEST_ASSERT_EQUAL_UINT32(1, data_matrix_links(NULL, 0));
  data_matrix_send(&s_p[1].port, 0, (cmd_in_t){(const uint8_t*)"x", 1}, (cmd_in_t){0});
  TEST_ASSERT_EQUAL_STRING("0", seen());
}

void test_data_matrix_connect_of_a_link_already_there_changes_nothing(void) {
  reg(0);
  reg(1);
  link_ok(pid(0), pid(1));

  link_ok(pid(0), pid(1));

  TEST_ASSERT_EQUAL_UINT32(1, data_matrix_links(NULL, 0));
  data_matrix_send(&s_p[0].port, 0, (cmd_in_t){(const uint8_t*)"x", 1}, (cmd_in_t){0});
  TEST_ASSERT_EQUAL_UINT32(1, s_p[1].calls);
}

void test_data_matrix_connect_past_the_targets_of_a_port_is_full_but_a_link_already_there_is_not(void) {
  for (uint32_t i = 0; i <= CONFIG_DATA_MATRIX_TARGETS + 1; i++) {
    reg(i);
  }
  for (uint32_t i = 1; i <= CONFIG_DATA_MATRIX_TARGETS; i++) {
    link_ok(pid(0), pid(i));
  }
  const data_matrix_link_t more = {.from = pid(0), .to = pid(CONFIG_DATA_MATRIX_TARGETS + 1)};

  err_h e = data_matrix_connect(&more);
  TEST_ASSERT_EQUAL_HEX32(ERR_FULL, err_tag(e));
  TEST_ASSERT_EQUAL_UINT32(CONFIG_DATA_MATRIX_TARGETS, ERR_DATA(e, ERR_FULL)->max);
  TEST_ASSERT_ERR_ONLY(ERR_FULL, e);
  link_ok(pid(0), pid(CONFIG_DATA_MATRIX_TARGETS)); /* the last one again: there, not full */
  link_ok(pid(CONFIG_DATA_MATRIX_TARGETS + 1), pid(1)); /* another port's targets are its own */

  TEST_ASSERT_EQUAL_UINT32(CONFIG_DATA_MATRIX_TARGETS + 1, data_matrix_links(NULL, 0));
  data_matrix_send(&s_p[0].port, 0, (cmd_in_t){(const uint8_t*)"x", 1}, (cmd_in_t){0});
  TEST_ASSERT_EQUAL_UINT32(CONFIG_DATA_MATRIX_TARGETS, s_seen_len);
  TEST_ASSERT_EQUAL_UINT32(0, s_p[CONFIG_DATA_MATRIX_TARGETS + 1].calls);
}

/* ---- disconnecting ---------------------------------------------------------------------------------------------- */

void test_data_matrix_disconnect_of_null_is_bad_arg(void) {
  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, data_matrix_disconnect(NULL));
}

void test_data_matrix_disconnect_takes_out_that_link_only_wherever_it_is_among_the_targets(void) {
  for (uint32_t i = 0; i < 4; i++) {
    reg(i);
  }
  link_ok(pid(0), pid(1));
  link_ok(pid(0), pid(2));
  link_ok(pid(0), pid(3));
  link_ok(pid(2), pid(1));
  const data_matrix_link_t first = {.from = pid(0), .to = pid(1)};

  TEST_ASSERT_NULL(data_matrix_disconnect(&first));

  TEST_ASSERT_EQUAL_UINT32(3, data_matrix_links(NULL, 0));
  data_matrix_send(&s_p[0].port, 0, (cmd_in_t){(const uint8_t*)"x", 1}, (cmd_in_t){0});
  TEST_ASSERT_EQUAL_UINT32(0, s_p[1].calls);
  TEST_ASSERT_EQUAL_UINT32(1, s_p[2].calls);
  TEST_ASSERT_EQUAL_UINT32(1, s_p[3].calls);
  data_matrix_send(&s_p[2].port, 0, (cmd_in_t){(const uint8_t*)"y", 1}, (cmd_in_t){0});
  TEST_ASSERT_EQUAL_UINT32(1, s_p[1].calls); /* 2 -> 1 is another link */

  const data_matrix_link_t last = {.from = pid(0), .to = pid(3)};
  TEST_ASSERT_NULL(data_matrix_disconnect(&last));
  probes_clear();
  data_matrix_send(&s_p[0].port, 0, (cmd_in_t){(const uint8_t*)"x", 1}, (cmd_in_t){0});
  TEST_ASSERT_EQUAL_STRING("2", seen());
}

void test_data_matrix_disconnect_finds_a_target_past_the_first(void) {
  for (uint32_t i = 0; i < 4; i++) {
    reg(i);
  }
  link_ok(pid(0), pid(1));
  link_ok(pid(0), pid(2));
  link_ok(pid(0), pid(3));
  const data_matrix_link_t middle = {.from = pid(0), .to = pid(2)};
  const data_matrix_link_t end = {.from = pid(0), .to = pid(3)};

  TEST_ASSERT_NULL(data_matrix_disconnect(&middle));
  data_matrix_send(&s_p[0].port, 0, (cmd_in_t){(const uint8_t*)"x", 1}, (cmd_in_t){0});
  TEST_ASSERT_EQUAL_UINT32(0, s_p[2].calls);
  TEST_ASSERT_EQUAL_UINT32(2, s_seen_len);

  TEST_ASSERT_NULL(data_matrix_disconnect(&end)); /* now second of two */
  probes_clear();
  data_matrix_send(&s_p[0].port, 0, (cmd_in_t){(const uint8_t*)"x", 1}, (cmd_in_t){0});
  TEST_ASSERT_EQUAL_STRING("1", seen());
}

void test_data_matrix_disconnect_of_a_link_not_there_changes_nothing(void) {
  reg(0);
  reg(1);
  reg(2);
  link_ok(pid(0), pid(1));
  const data_matrix_link_t other_to = {.from = pid(0), .to = pid(2)};
  const data_matrix_link_t reverse = {.from = pid(1), .to = pid(0)};
  const data_matrix_link_t unknown = {.from = pid(7), .to = pid(1)};

  TEST_ASSERT_NULL(data_matrix_disconnect(&other_to));
  TEST_ASSERT_NULL(data_matrix_disconnect(&reverse));
  TEST_ASSERT_NULL(data_matrix_disconnect(&unknown));

  TEST_ASSERT_EQUAL_UINT32(1, data_matrix_links(NULL, 0));
  TEST_ASSERT_TRUE(data_matrix_linked(&s_p[0].port));
}

void test_data_matrix_disconnect_frees_room_for_another_target(void) {
  for (uint32_t i = 0; i <= CONFIG_DATA_MATRIX_TARGETS + 1; i++) {
    reg(i);
  }
  for (uint32_t i = 1; i <= CONFIG_DATA_MATRIX_TARGETS; i++) {
    link_ok(pid(0), pid(i));
  }
  const data_matrix_link_t one = {.from = pid(0), .to = pid(1)};
  TEST_ASSERT_NULL(data_matrix_disconnect(&one));

  link_ok(pid(0), pid(CONFIG_DATA_MATRIX_TARGETS + 1));

  data_matrix_send(&s_p[0].port, 0, (cmd_in_t){(const uint8_t*)"x", 1}, (cmd_in_t){0});
  TEST_ASSERT_EQUAL_UINT32(CONFIG_DATA_MATRIX_TARGETS, s_seen_len);
  TEST_ASSERT_EQUAL_UINT32(0, s_p[1].calls);
  TEST_ASSERT_EQUAL_UINT32(1, s_p[CONFIG_DATA_MATRIX_TARGETS + 1].calls);
}

/* ---- sending ---------------------------------------------------------------------------------------------------- */

void test_data_matrix_send_hands_the_packet_unchanged_to_every_target_with_the_senders_name(void) {
  static const uint8_t packet[] = {0xC1, 0x00, 0x23, 0x05, 0x00, 0x99};
  reg(0);
  reg(1);
  reg(2);
  reg(3);
  link_ok(pid(0), pid(1));
  link_ok(pid(0), pid(3));

  data_matrix_send(&s_p[0].port, CMD_SEND_URGENT | CMD_SEND_NOWAIT, (cmd_in_t){packet, sizeof packet}, (cmd_in_t){0});

  for (uint32_t i = 1; i <= 3; i += 2) {
    TEST_ASSERT_EQUAL_UINT32(1, s_p[i].calls);
    TEST_ASSERT_EQUAL_HEX16(pid(0), s_p[i].from);
    TEST_ASSERT_EQUAL_HEX8(CMD_SEND_URGENT | CMD_SEND_NOWAIT, s_p[i].flags);
    TEST_ASSERT_EQUAL_UINT32(sizeof packet, s_p[i].len);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(packet, s_p[i].data, sizeof packet);
  }
  TEST_ASSERT_EQUAL_UINT32(0, s_p[2].calls);
  TEST_ASSERT_EQUAL_UINT32(0, s_p[0].calls); /* a link is one way */
}

void test_data_matrix_send_of_a_port_with_no_link_reaches_nobody(void) {
  reg(0);
  reg(1);
  link_ok(pid(1), pid(0));

  data_matrix_send(&s_p[0].port, 0, (cmd_in_t){(const uint8_t*)"x", 1}, (cmd_in_t){0});

  TEST_ASSERT_EQUAL_STRING("", seen());
}

void test_data_matrix_send_of_an_unregistered_port_reaches_nobody_even_at_a_linked_place(void) {
  reg(0); /* place 0: what a never registered port's `place` names */
  reg(1);
  link_ok(pid(0), pid(1));
  s_p[2].port.id = pid(0);

  data_matrix_send(&s_p[2].port, 0, (cmd_in_t){(const uint8_t*)"x", 1}, (cmd_in_t){0});
  s_p[2].port.place = 0xFF;
  data_matrix_send(&s_p[2].port, 0, (cmd_in_t){(const uint8_t*)"x", 1}, (cmd_in_t){0});
  data_matrix_send_except(&s_p[2].port, pid(9), 0, (cmd_in_t){(const uint8_t*)"x", 1}, (cmd_in_t){0});
  s_p[2].port.place = CONFIG_DATA_MATRIX_PORTS; /* one past the table */
  data_matrix_send(&s_p[2].port, 0, (cmd_in_t){(const uint8_t*)"x", 1}, (cmd_in_t){0});

  TEST_ASSERT_EQUAL_STRING("", seen());
}

void test_data_matrix_send_of_an_unregistered_port_reaches_nobody_after_its_place_is_taken(void) {
  reg(0);
  reg(1);
  TEST_ASSERT_NULL(data_matrix_unregister(&s_p[0].port));
  reg(2); /* place 0 */
  link_ok(pid(2), pid(1));
  s_p[0].port.place = 0; /* a stale place: the switch looks at who holds it */

  data_matrix_send(&s_p[0].port, 0, (cmd_in_t){(const uint8_t*)"x", 1}, (cmd_in_t){0});

  TEST_ASSERT_EQUAL_STRING("", seen());
  TEST_ASSERT_FALSE(data_matrix_linked(&s_p[0].port));
}

/** @brief An input that passes on what it got to its own targets, but not back. */
static void pass_on(probe_t* p) {
  data_matrix_send_except(&p->port, p->from, p->flags, (cmd_in_t){p->data, p->len}, (cmd_in_t){0});
}

void test_data_matrix_send_from_inside_an_input_goes_on_and_not_back(void) {
  reg(0);
  reg(1);
  reg(2);
  s_p[1].then = pass_on;
  link_ok(pid(0), pid(1));
  link_ok(pid(1), pid(0));
  link_ok(pid(1), pid(2));

  data_matrix_send(&s_p[0].port, CMD_SEND_URGENT, (cmd_in_t){(const uint8_t*)"ab", 2}, (cmd_in_t){0});

  TEST_ASSERT_EQUAL_STRING("12", seen());
  TEST_ASSERT_EQUAL_HEX16(pid(1), s_p[2].from);
  TEST_ASSERT_EQUAL_HEX8(CMD_SEND_URGENT, s_p[2].flags);
  TEST_ASSERT_EQUAL_MEMORY("ab", s_p[2].data, 2);
}

/* ---- to one port ------------------------------------------------------------------------------------------------ */

void test_data_matrix_send_to_hands_it_to_the_named_port_with_no_link(void) {
  reg(0);
  reg(1);
  reg(2);
  link_ok(pid(0), pid(2));

  TEST_ASSERT_TRUE(data_matrix_send_to(&s_p[0].port, pid(1), CMD_SEND_NOWAIT,
                                       (cmd_in_t){(const uint8_t*)"abc", 3}, (cmd_in_t){0}));

  TEST_ASSERT_EQUAL_STRING("1", seen()); /* not to the linked one */
  TEST_ASSERT_EQUAL_HEX16(pid(0), s_p[1].from);
  TEST_ASSERT_EQUAL_HEX8(CMD_SEND_NOWAIT, s_p[1].flags);
  TEST_ASSERT_EQUAL_UINT32(3, s_p[1].len);
  TEST_ASSERT_EQUAL_MEMORY("abc", s_p[1].data, 3);
}

void test_data_matrix_send_to_an_unknown_port_or_one_with_no_input_is_false(void) {
  reg(0);
  s_p[1].port.in = NULL;
  reg(1);

  TEST_ASSERT_FALSE(data_matrix_send_to(&s_p[0].port, pid(2), 0, (cmd_in_t){(const uint8_t*)"x", 1}, (cmd_in_t){0}));
  TEST_ASSERT_FALSE(data_matrix_send_to(&s_p[0].port, pid(1), 0, (cmd_in_t){(const uint8_t*)"x", 1}, (cmd_in_t){0}));

  TEST_ASSERT_EQUAL_STRING("", seen());
}

/* ---- to all but one --------------------------------------------------------------------------------------------- */

void test_data_matrix_send_except_leaves_out_that_target_only(void) {
  for (uint32_t i = 0; i < 4; i++) {
    reg(i);
  }
  link_ok(pid(0), pid(1));
  link_ok(pid(0), pid(2));
  link_ok(pid(0), pid(3));

  data_matrix_send_except(&s_p[0].port, pid(2), CMD_SEND_URGENT, (cmd_in_t){(const uint8_t*)"q", 1}, (cmd_in_t){0});

  TEST_ASSERT_EQUAL_STRING("13", seen());
  TEST_ASSERT_EQUAL_HEX16(pid(0), s_p[3].from);
  TEST_ASSERT_EQUAL_HEX8(CMD_SEND_URGENT, s_p[3].flags);
  TEST_ASSERT_EQUAL_UINT8('q', s_p[3].data[0]);
}

void test_data_matrix_send_except_of_a_port_not_linked_reaches_every_target(void) {
  reg(0);
  reg(1);
  reg(2);
  link_ok(pid(0), pid(1));
  link_ok(pid(0), pid(2));

  data_matrix_send_except(&s_p[0].port, pid(0), 0, (cmd_in_t){(const uint8_t*)"q", 1}, (cmd_in_t){0});

  TEST_ASSERT_EQUAL_STRING("12", seen());
}

/* ---- linked ----------------------------------------------------------------------------------------------------- */

void test_data_matrix_linked_is_true_only_while_a_registered_port_has_a_link_out(void) {
  TEST_ASSERT_FALSE(data_matrix_linked(&s_p[0].port)); /* not registered */
  reg(0);
  reg(1);
  TEST_ASSERT_FALSE(data_matrix_linked(&s_p[0].port)); /* no link */
  link_ok(pid(1), pid(0));
  TEST_ASSERT_FALSE(data_matrix_linked(&s_p[0].port)); /* a link in only */
  link_ok(pid(0), pid(1));
  TEST_ASSERT_TRUE(data_matrix_linked(&s_p[0].port));

  const data_matrix_link_t l = {.from = pid(0), .to = pid(1)};
  TEST_ASSERT_NULL(data_matrix_disconnect(&l));
  TEST_ASSERT_FALSE(data_matrix_linked(&s_p[0].port));
  link_ok(pid(0), pid(1));
  TEST_ASSERT_NULL(data_matrix_unregister(&s_p[1].port)); /* its only target goes */
  TEST_ASSERT_FALSE(data_matrix_linked(&s_p[0].port));
}

void test_data_matrix_linked_of_a_port_unregistered_with_links_is_false(void) {
  reg(0);
  reg(1);
  link_ok(pid(0), pid(1));

  TEST_ASSERT_NULL(data_matrix_unregister(&s_p[0].port));

  TEST_ASSERT_FALSE(data_matrix_linked(&s_p[0].port));
  TEST_ASSERT_EQUAL_UINT8(0xFF, s_p[0].port.place);
}

void test_data_matrix_linked_of_a_port_with_a_place_out_of_the_table_is_false(void) {
  s_p[0].port.place = CONFIG_DATA_MATRIX_PORTS;

  TEST_ASSERT_FALSE(data_matrix_linked(&s_p[0].port));
}

/* ---- the links' list -------------------------------------------------------------------------------------------- */

void test_data_matrix_links_counts_them_all_and_writes_the_first_max(void) {
  for (uint32_t i = 0; i < 4; i++) {
    reg(i);
  }
  link_ok(pid(2), pid(3));
  link_ok(pid(0), pid(1));
  link_ok(pid(0), pid(2));
  data_matrix_link_t got[4];
  memset(got, 0xAB, sizeof got);

  TEST_ASSERT_EQUAL_UINT32(3, data_matrix_links(NULL, 0));
  TEST_ASSERT_EQUAL_UINT32(3, data_matrix_links(got, 2));

  TEST_ASSERT_EQUAL_HEX16(pid(0), got[0].from); /* by the place of `from` */
  TEST_ASSERT_EQUAL_HEX16(pid(1), got[0].to);
  TEST_ASSERT_EQUAL_HEX16(pid(0), got[1].from);
  TEST_ASSERT_EQUAL_HEX16(pid(2), got[1].to);
  TEST_ASSERT_EQUAL_HEX16(0xABAB, got[2].from); /* past max: not written */

  TEST_ASSERT_EQUAL_UINT32(3, data_matrix_links(got, 4));
  TEST_ASSERT_EQUAL_HEX16(pid(2), got[2].from);
  TEST_ASSERT_EQUAL_HEX16(pid(3), got[2].to);
  TEST_ASSERT_EQUAL_HEX16(0xABAB, got[3].from);
}

void test_data_matrix_links_skips_the_free_places_between_ports(void) {
  for (uint32_t i = 0; i < 4; i++) {
    reg(i);
  }
  link_ok(pid(3), pid(0));
  TEST_ASSERT_NULL(data_matrix_unregister(&s_p[1].port));
  TEST_ASSERT_NULL(data_matrix_unregister(&s_p[2].port));
  data_matrix_link_t got[2];

  TEST_ASSERT_EQUAL_UINT32(1, data_matrix_links(got, 2));

  TEST_ASSERT_EQUAL_HEX16(pid(3), got[0].from);
  TEST_ASSERT_EQUAL_HEX16(pid(0), got[0].to);
}

void test_data_matrix_link_is_four_bytes_from_then_to_little_endian(void) {
  const data_matrix_link_t l = {.from = 0x8123, .to = 0x0105};
  uint8_t bytes[sizeof l];
  static const uint8_t want[] = {0x23, 0x81, 0x05, 0x01};

  memcpy(bytes, &l, sizeof l);

  TEST_ASSERT_EQUAL_HEX8_ARRAY(want, bytes, sizeof want);
}
