/**
 * @file sesstest.h
 * @brief What every test file of the sys_session suite uses: framed test providers (TPA of the sys_data_provider
 *        suite, provtest.h) whose `in` logs what goes onto their line, frames a peer sends on that line, the sessions'
 *        events, module probe ports, and the setup that gives this board the id ME and leaves no session after a test.
 *
 * A test file calls sess_setup() from its setUp and sess_teardown() from its tearDown.
 */
#pragma once

#include "../../sys_data_provider/host_test/provtest.h"

#include "board_id.h"
#include "fake_nvs.h"
#include "host_packet.h"
#include "kconfig/sys_session.h"
#include "nvs_store.h"
#include "router_queue.h"
#include "sys_session.h"
#include "sys_session_events.h"
#include "sys_session_internal.h"

/** @brief This board's id in the tests. */
#define ME        0x10u
/** @brief A board peer's ids, a client's. */
#define PEER      0x20u
#define PEER2     0x21u
#define CLIENT    0xF0u
/** @brief A framed provider that is up. */
#define FRAMED_UP (SYS_DATA_PROVIDER_STATE_FRAMED | SYS_DATA_PROVIDER_STATE_UP)
/** @brief A stream's module, and other modules of the tests (none is a firmware module's number). */
#define STREAM    0x61u
#define MOD2      0x62u
#define MOD3      0x63u
#define MOD4      0x64u

/* ---- frames on a line -------------------------------------------------------------------------------------------- */

/** @brief The frame a test builds. */
static __attribute__((unused)) uint8_t s_f[CMD_FRAME_MAX];

/** @brief [type][src][key][seq][body] into s_f; its bytes. */
static inline uint32_t frame(uint8_t type, uint8_t src, uint8_t key, uint16_t seq, const void* body, uint32_t len) {
  const cmd_hdr_t h = {.type = type, .src = src, .key = key, .seq = seq};
  memcpy(s_f, &h, CMD_HEAD);
  if (len > 0) {
    memcpy(s_f + CMD_HEAD, body, len);
  }
  return CMD_HEAD + len;
}

/** @brief The peer on provider `prov`'s line sends `len` bytes of s_f with `flags`. */
static inline void peer_send_flags(uint8_t prov, uint8_t flags, uint32_t len) {
  data_matrix_send(&tprov_seen[prov].self->base.port, flags, (cmd_in_t){s_f, len}, (cmd_in_t){0});
}

static inline void peer_send(uint8_t prov, uint32_t len) {
  peer_send_flags(prov, 0, len);
}

/** @brief The peer `src` on `prov`'s line says hello `h`. */
static inline void say_hello(uint8_t prov, uint8_t src, sys_session_hello_t h) {
  uint8_t body[1 + sizeof(sys_session_hello_t)] = {SYS_SESSION_HELLO};
  memcpy(body + 1, &h, sizeof h);
  peer_send(prov, frame(CMD_TYPE(CMD_CONTROL), src, MODULE_ID_SESSION, 0, body, sizeof body));
}

/** @brief The hello of a peer that has this board's and waits for the answer: it opens the session here. */
static inline void hello_from(uint8_t prov, uint8_t src, uint32_t boot, uint32_t build) {
  say_hello(prov, src, (sys_session_hello_t){.boot_id = boot, .build_id = build, .peer_boot_id = board_boot_id()});
}

/** @brief The peer `src` on `prov`'s line sends control op `op` with no body. */
static inline void ctrl_from(uint8_t prov, uint8_t src, uint8_t op) {
  peer_send(prov, frame(CMD_TYPE(CMD_CONTROL), src, MODULE_ID_SESSION, 0, &op, 1));
}

/** @brief Packet `i` the providers' `in` got. */
static inline const tprov_pkt_t* out_at(uint32_t i) {
  TEST_ASSERT_TRUE_MESSAGE(i < tprov_logged, "no such frame on a line");
  return &tprov_log[i];
}

/** @brief Asserts that packet `i` is this board's control frame `op` on `prov`'s line, sent NOWAIT. */
static inline void assert_ctrl_out(uint32_t i, uint8_t prov, uint8_t op) {
  const tprov_pkt_t* k = out_at(i);
  TEST_ASSERT_EQUAL_UINT8_MESSAGE(prov, k->id, "the provider");
  TEST_ASSERT_EQUAL_HEX8(CMD_TYPE(CMD_CONTROL), k->data[0]);
  TEST_ASSERT_EQUAL_HEX8(board_id(), k->data[1]);
  TEST_ASSERT_EQUAL_HEX8(MODULE_ID_SESSION, k->data[2]);
  TEST_ASSERT_EQUAL_HEX8(0, k->data[3]);
  TEST_ASSERT_EQUAL_HEX8(0, k->data[4]);
  TEST_ASSERT_EQUAL_HEX8_MESSAGE(op, k->data[CMD_HEAD], "the control op");
  TEST_ASSERT_EQUAL_HEX8(CMD_SEND_NOWAIT, k->flags);
  if (op != SYS_SESSION_HELLO) {
    TEST_ASSERT_EQUAL_UINT16(CMD_HEAD + 1u, k->len);
  }
}

/** @brief Asserts that packet `i` is this board's hello on `prov`'s line: its ids, the boot id of the peer's hello that
 *         it names (0: none) and whether it says the session is open. */
static inline void assert_hello_out(uint32_t i, uint8_t prov, uint32_t peer_boot, uint8_t open) {
  assert_ctrl_out(i, prov, SYS_SESSION_HELLO);
  const tprov_pkt_t* k = out_at(i);
  TEST_ASSERT_EQUAL_UINT16(CMD_HEAD + 1u + sizeof(sys_session_hello_t), k->len);
  sys_session_hello_t h;
  memcpy(&h, k->data + CMD_HEAD + 1, sizeof h);
  TEST_ASSERT_EQUAL_HEX32(board_boot_id(), h.boot_id);
  TEST_ASSERT_EQUAL_HEX32(board_build_id(), h.build_id);
  TEST_ASSERT_EQUAL_HEX32_MESSAGE(peer_boot, h.peer_boot_id, "the peer's boot id");
  TEST_ASSERT_EQUAL_UINT8_MESSAGE(open, h.open, "open");
}

/** @brief How many packets went onto `prov`'s line. */
static inline uint32_t outs_on(uint8_t prov) {
  uint32_t n = 0;
  for (uint32_t i = 0; i < tprov_logged && i < TPROV_LOG_MAX; i++) {
    n += tprov_log[i].id == prov;
  }
  return n;
}

/* ---- the sessions' events ---------------------------------------------------------------------------------------- */

/** @brief The sessions' events since sess_setup. */
static __attribute__((unused)) host_events_t s_sess_events;

/** @brief Asserts event `i`: its tag and its source (the peer). */
static inline void assert_sev(uint32_t i, uint32_t tag, uint8_t source) {
  const host_event_t* e = host_event(&s_sess_events, i);
  TEST_ASSERT_EQUAL_HEX32(tag, e->key.tag);
  TEST_ASSERT_EQUAL_UINT16(source, e->key.source);
  TEST_ASSERT_EQUAL_UINT16(0, e->key.channel);
}

/** @brief Asserts event `i` is GONE of `peer` with its safety, provider and silent. */
static inline void assert_gone(uint32_t i, uint8_t peer, uint8_t safety, uint8_t prov, uint8_t silent) {
  assert_sev(i, SESSION_EV_GONE, peer);
  const evt_data_SESSION_EV_GONE_t* gone = SYS_EVENT_DATA(host_event(&s_sess_events, i), SESSION_EV_GONE);
  TEST_ASSERT_EQUAL_UINT8_MESSAGE(safety, gone->safety, "safety");
  TEST_ASSERT_EQUAL_UINT8_MESSAGE(prov, gone->provider, "provider");
  TEST_ASSERT_EQUAL_UINT8_MESSAGE(silent, gone->silent, "silent");
}

/* ---- module probe ports ------------------------------------------------------------------------------------------ */

typedef struct {
  data_matrix_port_t port;
  bool registered;
  uint32_t calls;
  data_matrix_port_id_t from;
  uint8_t flags;
  uint32_t len;
  uint8_t data[40];
} mod_t;

#define MODS_MAX 4

static __attribute__((unused)) mod_t s_mods[MODS_MAX];

static inline void mod_in(data_matrix_port_t* self, data_matrix_port_id_t from, cmd_send_flag_e flags, cmd_in_t head,
                          cmd_in_t body) {
  uint8_t data[HOST_PACKET_MAX];
  const uint32_t len = host_packet_join(data, head, body);
  mod_t* m = DATA_MATRIX_OWNER(self, mod_t, port);
  m->calls++;
  m->from = from;
  m->flags = flags;
  m->len = len;
  memcpy(m->data, data, len < sizeof m->data ? len : sizeof m->data);
}

/** @brief Registers probe `i` as module `module`'s port. */
static inline mod_t* reg_mod(uint32_t i, uint8_t module) {
  mod_t* m = &s_mods[i];
  memset(m, 0, sizeof *m);
  m->port = (data_matrix_port_t){.id = DATA_MATRIX_PORT(DATA_MATRIX_PORT_MODULE, module), .in = mod_in};
  TEST_ASSERT_NULL(data_matrix_register(&m->port));
  m->registered = true;
  return m;
}

/** @brief Links `from` to `to`; the test fails when the data matrix refuses it. */
static inline void link_ok(data_matrix_port_id_t from, data_matrix_port_id_t to) {
  TEST_ASSERT_NULL(data_matrix_connect(&(data_matrix_link_t){.from = from, .to = to}));
}

/** @brief Whether the data matrix has the link `from` -> `to`. */
static inline bool linked(data_matrix_port_id_t from, data_matrix_port_id_t to) {
  data_matrix_link_t all[64];
  const uint32_t n = data_matrix_links(all, 64);
  bool found = false;
  for (uint32_t i = 0; i < n && i < 64; i++) {
    found = found || (all[i].from == from && all[i].to == to);
  }
  return found;
}

/** @brief Whether a port of that name is registered: the probe's send to it is taken. */
static inline bool registered(data_matrix_port_id_t port) {
  const uint8_t f[CMD_HEAD] = {0};
  return data_matrix_send_to(&s_probe, port, 0, (cmd_in_t){f, 1},
                             (cmd_in_t){0});  // 1 byte: every session port drops it
}

/* ---- sessions ---------------------------------------------------------------------------------------------------- */

/** @brief Makes TPA `prov` with `state` and lets its CREATED pass (no session yet: nobody takes it). */
static inline void mk_line(uint8_t prov, uint8_t state) {
  TEST_ASSERT_NULL(mk_a(prov, state));
  host_idle();
}

/** @brief The sessions now. */
static inline uint8_t sessions(sys_session_info_t out[CONFIG_SYS_SESSION_MAX]) {
  return sys_session_list(out);
}

/** @brief The session of `prov` as listed; the test fails when there is none. */
static inline sys_session_info_t info_of(uint8_t prov) {
  sys_session_info_t all[CONFIG_SYS_SESSION_MAX];
  const uint8_t n = sessions(all);
  for (uint8_t i = 0; i < n; i++) {
    if (all[i].provider == prov) {
      return all[i];
    }
  }
  TEST_FAIL_MESSAGE("no session on that provider");
  return all[0];
}

/** @brief A session on an up provider `prov`, opened by `peer`'s hello: a client and a board have the same sub-ports,
 *         ROUTER and STREAM (sess_setup). The frames and events so far are forgotten. */
static inline void open_with_modules(uint8_t prov, uint8_t peer, uint32_t deadman_ms, sys_session_flag_e flags) {
  mk_line(prov, FRAMED_UP);
  const uint8_t mods[] = {MODULE_ID_ROUTER, STREAM};
  TEST_ASSERT_NULL(sys_session_attach(prov, deadman_ms, flags, mods, sizeof mods));
  hello_from(prov, peer, 0xB0070000u + peer, 0xB111D000u + peer);
  TEST_ASSERT_TRUE(info_of(prov).open);
  tprov_logged = 0;
  host_events_clear(&s_sess_events);
}

static inline void open_session(uint8_t prov, uint8_t peer) {
  open_with_modules(prov, peer, 0, 0);
}

/* ---- the setup of every test ------------------------------------------------------------------------------------- */

/** @brief A board has these sub-ports with no links, unless the test sets others (sys_session_set_boards). */
static const sys_session_sub_t k_board_rows[] = {{MODULE_ID_ROUTER, 0}, {STREAM, 0}};

static inline void sess_setup(void) {
  prov_setup();
  memset(s_mods, 0, sizeof s_mods);
  fake_nvs_reset();
  TEST_ASSERT_NULL(nvs_store_init("nvs"));
  TEST_ASSERT_NULL(board_id_init());
  TEST_ASSERT_NULL(board_id_save(ME, "tester"));
  board_id_apply();
  TEST_ASSERT_NULL(sys_session_set_boards(k_board_rows, ARRAY_LEN(k_board_rows)));
  host_events_listen(&s_sess_events, SYS_EVENT_FILTER(EVT_TAG(MODULE_ID_SESSION, SYS_EVENT_ANY_CODE)));
}

/** @brief Detaches every session, takes the probes out and leaves the rest to prov_teardown. */
static inline void sess_teardown(void) {
  sys_session_info_t all[CONFIG_SYS_SESSION_MAX];
  const uint8_t n = sessions(all);
  for (uint8_t i = 0; i < n; i++) {
    TEST_ASSERT_NULL(sys_session_detach(all[i].provider));
  }
  for (uint32_t i = 0; i < MODS_MAX; i++) {
    if (s_mods[i].registered) {
      err_free(data_matrix_unregister(&s_mods[i].port));
    }
  }
  host_events_stop(&s_sess_events);
  TEST_ASSERT_EQUAL_UINT8_MESSAGE(0, sessions(all), "a session was left");
  prov_teardown();
}
