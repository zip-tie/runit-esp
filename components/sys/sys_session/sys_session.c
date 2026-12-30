/**
 * @file sys_session.c
 * @brief The sessions: the peer table, the frames between a provider's line and the sub-ports of the modules,
 *        the hello and the dead-man, and attach and detach. The state is under s_lock, held for short sections.
 */
#include "sys_session.h"

#include <string.h>

#include "board_id.h"
#include "board_time.h"
#include "board_timer.h"
#include "kconfig/sys_session.h"
#include "router_queue.h"
#include "sys_data_provider.h"
#include "sys_data_provider_events.h"
#include "sys_event.h"
#include "sys_session_events.h"
#include "sys_session_internal.h"
#include "utils.h"

ERR_MODULE_DEFINE(MODULE_ID_SESSION, ERR_SYS_SESSION_MAP)

#define PROVIDER_MAX   0x7Fu  // a provider's id in a session's port name (DATA_MATRIX_PORT_SESSION | provider)

_Static_assert(SYS_SESSION_DEADMAN_MAX_MS <= UINT16_MAX, "a session's dead-man in 16 bits");
_Static_assert(CONFIG_SYS_SESSION_MAX <= UINT8_MAX, "a session's place in 8 bits");
_Static_assert(CONFIG_SYS_SESSION_PORTS <= SYS_SESSION_INFO_MODULES, "a session's modules in a row of PEERS");

/** @brief A sub-port of a session: its place in the table leads straight to its session. */
typedef struct {
  data_matrix_port_t port;  // named by its module
  uint8_t session;          // its session's place in s_state.sessions
  bool client;              // a client has it: the attach names it
  bool board;               // a board has it: the boards' rows name it
} sub_port_t;

/** @brief One session: its provider, its peer once the hello came, its dead-man and its ports. */
typedef struct {
  bool used;
  bool known;                // its peer's hello came: `peer` and `hello` are set
  bool open;                 // known, and the peer has this board's hello too
  bool safety;               // its end is a safety event (sys_system's safe state)
  uint8_t provider;
  uint8_t peer;              // its id, the src of its hello (known)
  uint8_t port_count;        // its sub-ports: the attach's, then the boards' that the attach does not have
  uint8_t client_count;      // the attach's, the first of `ports`
  uint16_t deadman_ms;       // the silence that ends it, 0: never; a third of it the keepalive
  uint16_t attach_ms;        // the attach's dead-man and safety: each new session starts with them
  bool attach_safety;
  uint32_t rx_ms;            // when its last frame came (uptime_ms)
  uint32_t ping_ms;          // when this board's last ping went (not open: its last hello)
  uint16_t push_seq[2];      // the next PUSH seq to its peer: [normal, urgent]
  uint16_t open_seq;         // the number of its last opening (s_state.openings)
  sys_session_hello_t hello; // the peer's (known)
  data_matrix_port_t line;   // linked both ways with its provider
  sub_port_t ports[CONFIG_SYS_SESSION_PORTS];
} session_t;

/** @brief Guards the fields that the sessions share between tasks; held for short sections only */
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;

/** @brief One hello at a time (send_hello): from the state it says to its place in the provider's queue */
U_MUTEX_DEFINE(sys_session_hello_mutex);

/** @brief The module's state: the session table, the board timer and the sub-ports of a peer that is a board */
static struct {
  session_t sessions[CONFIG_SYS_SESSION_MAX];
  board_timer_t timer;
  const sys_session_sub_t* subs;  // sys_session_set_boards's rows
  uint8_t sub_count;
  uint16_t openings;  // counts the openings of all sessions; never 0 once one opened
  bool id_due;       // a new board id was saved: the next tick takes it
  uint32_t tick_ms;  // when on_tick last ran
  bool grace;        // the last tick was late and ended no session
} s_state U_PSRAM_BSS;

/** @brief The board's uptime in ms, 32 bits: differences are right across its wrap */
static uint32_t uptime_ms(void) {
  return (uint32_t)board_time_uptime_ms();
}

/** @brief Loops `s` over every session slot */
#define FOR_EACH_SESSION(s) for (session_t* s = s_state.sessions; s < s_state.sessions + CONFIG_SYS_SESSION_MAX; s++)

/* ----------------------------------------------------------------------------
 * The sessions' state (under s_lock)
 * ------------------------------------------------------------------------- */

/**
 * @brief The open session with a peer. Under s_lock.
 * @param[in] peer A peer's id
 * @return The session, or NULL when no open session has that peer
 */
static session_t* open_with(uint8_t peer) {
  FOR_EACH_SESSION(s) {
    if (s->used && s->open && s->peer == peer) {
      return s;
    }
  }
  return NULL;
}

/**
 * @brief The session attached to a provider, open or not. Under s_lock.
 * @param[in] provider A provider's id
 * @return The session, or NULL when none is attached to it
 */
static session_t* on_provider(uint8_t provider) {
  FOR_EACH_SESSION(s) {
    if (s->used && s->provider == provider) {
      return s;
    }
  }
  return NULL;
}

/**
 * @brief Whether the boards' rows name a module: a peer that is a board has its sub-port.
 * @param[in] module MODULE_ID_*
 * @return true when they do
 */
static bool board_has(uint8_t module) {
  for (uint32_t i = 0; i < s_state.sub_count; i++) {
    if (s_state.subs[i].module == module) {
      return true;
    }
  }
  return false;
}

/**
 * @brief Whether a session's peer has one of its sub-ports: a board the ones of the boards' rows, a client the ones of
 * the attach. Under s_lock.
 * @param[in] s The session, its peer known
 * @param[in] sub One of its sub-ports
 * @return true when the peer has it
 */
static bool peer_has(const session_t* s, const sub_port_t* sub) {
  return s->peer <= CMD_SRC_BOARD_LAST ? sub->board : sub->client;
}

/**
 * @brief The sub-port of a session's peer for a module. Under s_lock.
 * @param[in] s The session, its peer known
 * @param[in] module MODULE_ID_*
 * @return The sub-port, or NULL when the peer has none for that module
 */
static data_matrix_port_t* sub_port(session_t* s, uint8_t module) {
  for (uint32_t i = 0; i < s->port_count; i++) {
    if ((uint8_t)s->ports[i].port.id == module) {
      return peer_has(s, &s->ports[i]) ? &s->ports[i].port : NULL;
    }
  }
  return NULL;
}

/* ----------------------------------------------------------------------------
 * Queries
 * ------------------------------------------------------------------------- */

bool sys_session_find(uint8_t peer, uint8_t module, data_matrix_port_id_t* port) {
  U_CRITICAL_GUARD(&s_lock);
  session_t* s = open_with(peer);
  const data_matrix_port_t* p = s != NULL ? sub_port(s, module) : NULL;
  if (p != NULL) {
    *port = p->id;
  }
  return p != NULL;
}

err_h sys_session_port(uint8_t peer, uint8_t module, data_matrix_port_id_t* port) {
  ERR_CHECK(sys_session_find(peer, module, port), ERR_SESSION_NO_ROUTE, .dst = peer);
  return NULL;
}

err_h sys_session_request(uint8_t peer, cmd_in_t req, router_flag_e flags, uint32_t timeout_ms, router_done_f cb,
                          void* ctx) {
  data_matrix_port_id_t port = 0;
  ERR_TRY(sys_session_port(peer, MODULE_ID_ROUTER, &port));
  return router_request(port, req, flags, timeout_ms, cb, ctx);
}

err_h sys_session_request_wait(uint8_t peer, cmd_in_t req, router_flag_e flags, uint32_t timeout_ms, void* buf,
                               uint32_t cap, uint32_t* len) {
  data_matrix_port_id_t port = 0;
  ERR_TRY(sys_session_port(peer, MODULE_ID_ROUTER, &port));
  return router_request_wait(port, req, flags, timeout_ms, buf, cap, len);
}

bool sys_session_wired(uint8_t board) {
  const session_t* s = NULL;
  uint8_t provider = 0u;
  {
    U_CRITICAL_GUARD(&s_lock);
    s = open_with(board);
    provider = s != NULL ? s->provider : 0u;
  }
  return s != NULL && (sys_data_provider_state(provider) & SYS_DATA_PROVIDER_STATE_WIRED) != 0;
}

uint8_t sys_session_list(sys_session_info_t out[CONFIG_SYS_SESSION_MAX]) {
  uint8_t count = 0;
  U_CRITICAL_GUARD(&s_lock);
  FOR_EACH_SESSION(s) {
    if (s->used) {
      sys_session_info_t* row = &out[count++];
      *row = (sys_session_info_t){
          .provider = s->provider,
          .open = s->open,
          .peer_id = s->open ? s->peer : CMD_SRC_NONE,
          .safety = s->safety,
          .build_id = s->open ? s->hello.build_id : 0,
          .deadman_ms = s->deadman_ms,
          .open_seq = s->open ? s->open_seq : 0,
      };
      for (uint32_t i = 0; i < s->client_count; i++) {
        row->modules[i] = (uint8_t)s->ports[i].port.id;
      }
    }
  }
  return count;
}

/* ----------------------------------------------------------------------------
 * Frames onto the line: out of the session's port to its provider
 * ------------------------------------------------------------------------- */

/**
 * @brief Sends a control frame on a session's line, NOWAIT. A frame a full queue refuses is lost: the hello
 * is said again, and a ping follows.
 * @param[in] s The session
 * @param[in] op SYS_SESSION_* control op
 * @param[in] data Its body, NULL when it has none
 * @param[in] len Its bytes
 */
static void send_control(session_t* s, uint8_t op, const void* data, uint32_t len) {
  uint8_t frame[CMD_HEAD + 1u + sizeof(sys_session_hello_t)];
  const cmd_hdr_t hdr = {.type = CMD_TYPE(CMD_CONTROL), .src = board_id(), .key = MODULE_ID_SESSION};
  memcpy(frame, &hdr, CMD_HEAD);
  frame[CMD_HEAD] = op;
  if (len > 0) {
    memcpy(frame + CMD_HEAD + 1u, data, len);
  }
  data_matrix_send(&s->line, CMD_SEND_NOWAIT, (cmd_in_t){frame, CMD_HEAD + 1u + len}, (cmd_in_t){0});
}

/**
 * @brief Sends this board's hello on a session's line: its boot and build ids, whose hello it has and whether the
 * session is open here. The timer and the line's task send it, one at a time: a hello older than the last one sent
 * would tell the peer that this side lost the session.
 * @param[in] s The session
 */
static void send_hello(session_t* s) {
  sys_session_hello_t me = {.boot_id = board_boot_id(), .build_id = board_build_id()};
  U_MUTEX_GUARD(sys_session_hello_mutex);
  {
    U_CRITICAL_GUARD(&s_lock);
    me.peer_boot_id = s->known ? s->hello.boot_id : 0u;
    me.open = s->open ? 1u : 0u;
  }
  send_control(s, SYS_SESSION_HELLO, &me, sizeof(me));
}

err_h sys_session_broadcast_except(cmd_in_t req, router_flag_e flags, uint8_t except) {
  ERR_CHECK(cmd_is_request(req), ERR_BAD_ARG);
  uint8_t head[CMD_HEAD];
  const cmd_in_t body = cmd_request_head(head, req, ROUTER_FLAG_NOREPLY | (flags & ROUTER_FLAG_URGENT), board_id(), 0);
  FOR_EACH_SESSION(s) {
    bool send = false;
    {
      U_CRITICAL_GUARD(&s_lock);
      send = s->used && s->open && cmd_src_is_board(s->peer) && s->peer != except;
    }
    if (send) {
      data_matrix_send(&s->line, CMD_SEND_NOWAIT | (flags & CMD_SEND_URGENT), (cmd_in_t){head, CMD_HEAD}, body);
    }
  }
  return NULL;
}

err_h sys_session_broadcast(cmd_in_t req, router_flag_e flags) {
  return sys_session_broadcast_except(req, flags, CMD_SRC_NONE);
}

/* ----------------------------------------------------------------------------
 * A session's end and its hello
 * ------------------------------------------------------------------------- */

/**
 * @brief Ends what a session has of its peer: its hello, and when it was open the calls to the peer's commands fail and
 * GONE is published.
 * @param[in] s The session
 * @param[in] silent The dead-man's silence ended it: the peer is gone, its link may still be up
 * @param[in] renamed One side took another id and nothing was lost: GONE without the safety flag
 * @param[in] detached The session goes off its provider too: its slot is free, in the same step
 */
static void end_session(session_t* s, bool silent, bool renamed, bool detached) {
  bool was_open = false;
  uint8_t peer = CMD_SRC_NONE;
  uint8_t safety = 0u;
  uint8_t provider = 0u;
  {
    U_CRITICAL_GUARD(&s_lock);
    was_open = s->open;
    peer = s->peer;
    safety = s->safety && !renamed ? 1u : 0u;
    provider = s->provider;
    s->open = false;
    s->known = false;
    s->used = s->used && !detached;
  }
  if (was_open) {
    router_request_fail_to(SYS_SESSION_PORT(provider, MODULE_ID_ROUTER));
    err_report(SYS_EVENT_PUBLISH(SESSION_EV_GONE, peer, 0, .safety = safety, .provider = provider, .silent = silent));
  }
}

/**
 * @brief Handles a peer's hello, the same way for a board and a client. The session opens when the hello names this
 * board's boot id: the peer has this board's hello, and this board has its. A hello that shows that the peer's side of
 * an open session ended (another boot id, or this board's not named) ends it here first. Answered unless both sides are
 * open. An id another open session holds (ERR_SESSION_CLIENT_TAKEN for a client's) and a bad one (ERR_SESSION_ID_TAKEN)
 * are reported and not answered.
 * @param[in] s The session the hello came on
 * @param[in] src The peer's id, the frame's src
 * @param[in] body The hello's body
 * @param[in] len Its bytes
 */
static void on_hello(session_t* s, uint8_t src, const uint8_t* body, uint32_t len) {
  sys_session_hello_t hello;
  if (len < sizeof(hello)) {
    return;
  }
  memcpy(&hello, body, sizeof(hello));
  const bool board = src <= CMD_SRC_BOARD_LAST;  // CMD_SRC_NONE too: a board with no id given
  const bool client = src >= CMD_SRC_CLIENT_FIRST && src <= CMD_SRC_CLIENT_LAST;

  const bool heard = hello.peer_boot_id == board_boot_id();  // the peer has a hello of this start of the board

  bool refused = false;
  bool taken = false;
  bool ended = false;
  bool renamed = false;
  bool stale = false;
  {
    U_CRITICAL_GUARD(&s_lock);
    const session_t* same = src != CMD_SRC_NONE ? open_with(src) : NULL;
    taken = same != NULL && same != s;  // another open session has it
    refused = taken || !(board || client) || (src != CMD_SRC_NONE && src == board_id());  // nobody's, or this board's
    const bool same_boot = s->known && s->hello.boot_id == hello.boot_id;
    renamed = s->open && same_boot && heard && s->peer != src;  // the same start of the peer, under another id
    ended = s->open && (!same_boot || !heard || renamed);       // it restarted, or its side ended
    // Open at the peer, and this side has nothing of it: it is a session that this side lost.
    stale = heard && hello.open != 0u && !same_boot;
    if (refused && !s->open) {
      s->known = false;  // what it was before is not its id any more
    }
  }
  if (refused) {
    err_report(taken && client ? ERR_NEW(ERR_SESSION_CLIENT_TAKEN, .client = src)
                               : ERR_NEW(ERR_SESSION_ID_TAKEN, .board = src));
    return;
  }
  if (ended || stale) {
    end_session(s, false, renamed, false);  // what it had here is gone
  }
  if (stale) {
    send_hello(s);  // names nobody: the peer ends its side, and both start over
    return;
  }

  bool opened = false;
  bool answer = false;
  {
    U_CRITICAL_GUARD(&s_lock);
    if (!s->used) {
      return;  // detached while this hello was on its way
    }
    s->known = true;
    s->peer = src;
    s->hello = hello;
    s->rx_ms = uptime_ms();
    opened = heard && !s->open;
    if (opened) {  // a new session: the dead-man set in the one before it (DEADMAN, BYE) was that one's
      s->open = true;
      s_state.openings = s_state.openings == UINT16_MAX ? 1u : (uint16_t)(s_state.openings + 1u);
      s->open_seq = s_state.openings;
      s->deadman_ms = s->attach_ms;
      s->safety = s->attach_safety;
    }
    answer = !s->open || hello.open == 0u;  // both open: nothing to say, so no hello is answered for ever
  }
  // Before REACHED: its listeners send to the peer at once, and the peer takes nothing until it has this hello.
  if (answer) {
    send_hello(s);
  }
  if (opened) {
    err_report(SYS_EVENT_PUBLISH(SESSION_EV_REACHED, src, 0));
  }
}

/* ----------------------------------------------------------------------------
 * The ports: the line in, the sub-ports in
 * ------------------------------------------------------------------------- */

/**
 * @brief The line's receive callback: the session's own control frames (HELLO, NO_SESSION, PING, PONG), or a
 * command, answer or PUSH sent out of the sub-port of its module.
 * @param[in] self The line port
 * @param[in] from The sender's port (unused)
 * @param[in] flags The send flags of the frame
 * @param[in] head The frame, whole: a provider sends one part
 * @param[in] body Empty (unused)
 */
static void line_in(data_matrix_port_t* self, data_matrix_port_id_t from, cmd_send_flag_e flags, cmd_in_t head,
                    cmd_in_t body) {
  (void)from;
  session_t* s = DATA_MATRIX_OWNER(self, session_t, line);
  const uint8_t* data = head.data;
  const uint32_t len = head.len;
  if (len < CMD_HEAD) {
    return;
  }
  cmd_hdr_t hdr;
  memcpy(&hdr, data, CMD_HEAD);
  const cmd_kind_e kind = CMD_KIND_OF(hdr.type);
  const uint8_t op = kind == CMD_CONTROL && len > CMD_HEAD ? data[CMD_HEAD] : 0u;
  if (op == SYS_SESSION_HELLO) {
    on_hello(s, hdr.src, data + CMD_HEAD + 1u, len - CMD_HEAD - 1u);
    return;
  }
  if (op == SYS_SESSION_NO_SESSION) {
    end_session(s, false, false, false);  // the peer leaves: no answer, the timer says hello to whoever comes next
    return;
  }
  bool used = false;
  bool open = false;
  uint8_t peer = CMD_SRC_NONE;
  data_matrix_port_t* port = NULL;
  {
    U_CRITICAL_GUARD(&s_lock);
    used = s->used;
    open = s->open;
    peer = s->peer;
    s->rx_ms = uptime_ms();  // every frame of the peer is its sign of life, its PONG too
    port = sub_port(s, kind == CMD_PUSH ? hdr.key : MODULE_ID_ROUTER);
  }
  if (!used) {
    return;
  }
  if (!open) {
    send_hello(s);  // the peer is open and this side is not: its answer says what is missing
    return;
  }
  if (op == SYS_SESSION_PING) {
    // Always, whatever this side's own dead-man: the peer's may be much shorter than a third of it. A PONG is answered
    // by nothing, so there is no ping-pong.
    send_control(s, SYS_SESSION_PONG, NULL, 0);
    return;
  }
  // A frame is the peer's own: one in another's name is dropped, a PUSH of a board behind the peer too (one hop).
  if (kind != CMD_CONTROL && hdr.src == peer && port != NULL) {
    data_matrix_send(port, flags, head, body);
  }
}

/**
 * @brief The sub-port's receive callback: a frame from a module for the peer goes onto the line, unless the peer does
 * not have this sub-port. This board's id is its src when it has none; a PUSH gets the next seq of its class. Only the
 * header changes, so only the first part is copied: the frame leaves in two parts.
 * @param[in] self The sub-port
 * @param[in] from The sender's port (unused)
 * @param[in] flags The send flags of the frame
 * @param[in] head The frame, or its first part
 * @param[in] body The rest of a frame in two parts
 */
static void sub_in(data_matrix_port_t* self, data_matrix_port_id_t from, cmd_send_flag_e flags, cmd_in_t head,
                   cmd_in_t body) {
  (void)from;
  if (head.len < CMD_HEAD || head.len + body.len > CMD_FRAME_MAX) {
    return;
  }
  if (body.len == 0) {
    body = (cmd_in_t){.data = head.data + CMD_HEAD, .len = head.len - CMD_HEAD};
    head.len = CMD_HEAD;
  }
  uint8_t own[DATA_MATRIX_HEAD_MAX];
  if (head.len > sizeof(own)) {
    return;
  }
  cmd_hdr_t hdr;
  memcpy(&hdr, head.data, CMD_HEAD);
  const bool push = CMD_KIND_OF(hdr.type) == CMD_PUSH;
  const sub_port_t* sub = DATA_MATRIX_OWNER(self, sub_port_t, port);
  session_t* s = &s_state.sessions[sub->session];
  bool open = false;
  {
    U_CRITICAL_GUARD(&s_lock);
    // Another board's PUSH goes to a client only: passed on to a board, it would go round a ring of boards for ever.
    const bool foreign = hdr.src != CMD_SRC_NONE && hdr.src != board_id();
    open = s->open && peer_has(s, sub) && !(push && foreign && s->peer <= CMD_SRC_BOARD_LAST);
    if (open && push) {
      hdr.seq = s->push_seq[hdr.type & ROUTER_FLAG_URGENT]++;
    }
  }
  if (!open) {
    return;
  }
  hdr.src = hdr.src != CMD_SRC_NONE ? hdr.src : board_id();
  memcpy(own, &hdr, CMD_HEAD);
  memcpy(own + CMD_HEAD, head.data + CMD_HEAD, head.len - CMD_HEAD);
  // A PUSH never waits and never takes the room an answer or a control frame needs.
  data_matrix_send(&s->line, push ? (uint8_t)(flags | CMD_SEND_NOWAIT | CMD_SEND_SPARE) : flags,
                   (cmd_in_t){.data = own, .len = head.len}, body);
}

/* ----------------------------------------------------------------------------
 * The providers' events and the timer
 * ------------------------------------------------------------------------- */

static err_h link_provider(const session_t* s);

/**
 * @brief The provider events: a session stays attached whatever its provider does. DOWN and REMOVED end it (a
 * removed provider's links are gone with its port), CREATED links its port with the provider made again, UP
 * sends the hello.
 * @param[in] event The provider event
 * @param[in] ctx Unused
 * @return NULL, or the error of a CREATED that cannot be linked
 */
static err_h on_provider_event(const sys_event_t* event, void* ctx) {
  (void)ctx;
  session_t* s = NULL;
  {
    U_CRITICAL_GUARD(&s_lock);
    s = event->key.source <= PROVIDER_MAX ? on_provider((uint8_t)event->key.source) : NULL;
  }
  if (s == NULL) {
    return NULL;
  }
  if (event->key.tag == SYS_DATA_PROVIDER_EV_UP) {
    send_hello(s);
  } else if (event->key.tag == SYS_DATA_PROVIDER_EV_CREATED) {
    const sys_data_provider_state_e state = ((const evt_data_SYS_DATA_PROVIDER_EV_CREATED_t*)event->data)->state;
    ERR_CHECK(state & SYS_DATA_PROVIDER_STATE_FRAMED, ERR_SESSION_NOT_FRAMED);
    ERR_TRY(link_provider(s));
    if (state & SYS_DATA_PROVIDER_STATE_UP) {
      send_hello(s);
    }
  } else {
    end_session(s, false, false, false);  // DOWN, REMOVED
  }
  return NULL;
}

/**
 * @brief This board took another id: every open session says its hello again. A board peer's sessions stay
 * open, and its modules see GONE (without safety) and then REACHED.
 */
static void renamed_self(void) {
  FOR_EACH_SESSION(s) {
    bool open = false;
    uint8_t peer = CMD_SRC_NONE;
    uint8_t provider = 0u;
    {
      U_CRITICAL_GUARD(&s_lock);
      open = s->used && s->open;
      peer = s->peer;
      provider = s->provider;
    }
    if (!open) {
      continue;  // its repeated hello says the new id
    }
    send_hello(s);
    if (peer <= CMD_SRC_BOARD_LAST) {
      router_request_fail_to(SYS_SESSION_PORT(provider, MODULE_ID_ROUTER));
      err_report(SYS_EVENT_PUBLISH(SESSION_EV_GONE, peer, 0, .safety = 0u, .provider = provider, .silent = 0u));
      err_report(SYS_EVENT_PUBLISH(SESSION_EV_REACHED, peer, 0));
    }
  }
}

/**
 * @brief The board timer's step: applies a saved board id, then runs the dead-man, the pings and the hellos of
 * every session, and ends the ones whose provider is down. The silence is read off the clock, not counted in ticks: a late tick skips its periods. After a stall of
 * the whole board (a flash write) the frames that waited meanwhile get one tick to be read before a silence ends anything.
 * @param[in] arg Unused
 */
static void on_tick(void* arg) {
  (void)arg;
  const uint32_t now = uptime_ms();
  s_state.grace = now - s_state.tick_ms > 2u * BOARD_TIMER_STEP_MS && !s_state.grace;
  s_state.tick_ms = now;
  // A saved id is taken a tick after it is seen, so the answer to the command that saved it leaves under the old one.
  if (s_state.id_due) {
    board_id_apply();
    renamed_self();
    err_report(SYS_EVENT_PUBLISH(SESSION_EV_IDENTITY, board_id(), 0));
  }
  s_state.id_due = board_id_pending();
  FOR_EACH_SESSION(s) {
    bool end = false;
    bool ping = false;
    bool hello = false;
    // The provider's DOWN is an event, and a full queue drops it: its state says the same.
    const bool down = (sys_data_provider_state(s->provider) & SYS_DATA_PROVIDER_STATE_UP) == 0;
    bool silent = false;
    {
      U_CRITICAL_GUARD(&s_lock);
      if (s->used && s->open) {
        const int32_t silent_ms = (int32_t)(now - s->rx_ms);  // below 0: a frame came since `now` was read
        silent = s->deadman_ms > 0 && silent_ms > (int32_t)s->deadman_ms && !s_state.grace;
        end = silent || down;
        ping = s->deadman_ms > 0 && !end && now - s->ping_ms >= s->deadman_ms / 3u;
      } else if (s->used) {
        hello = now - s->ping_ms >= CONFIG_SYS_SESSION_HELLO_MS;  // the peer on it may have started after this board
      }
      if (ping || hello) {
        s->ping_ms = now;
      }
    }
    if (end) {
      end_session(s, silent, false, false);
    } else if (ping) {
      send_control(s, SYS_SESSION_PING, NULL, 0);
    } else if (hello) {
      send_hello(s);
    }
  }
}

/* ----------------------------------------------------------------------------
 * Start, attach, detach, dead-man
 * ------------------------------------------------------------------------- */

/** @brief Runs before app_main: subscribes to the provider events and starts the board timer (pings, hellos, dead-man). */
__attribute__((constructor)) static void session_start(void) {
  static const uint32_t k_tags[] = {SYS_DATA_PROVIDER_EV_CREATED, SYS_DATA_PROVIDER_EV_REMOVED, SYS_DATA_PROVIDER_EV_UP,
                                    SYS_DATA_PROVIDER_EV_DOWN};
  for (uint32_t i = 0; i < ARRAY_LEN(k_tags); i++) {
    sys_event_listen_boot(SYS_EVENT_FILTER(k_tags[i]), on_provider_event, SYS_EVENT_RUN_INLINE);
  }
  board_timer_init_safety(&s_state.timer, on_tick, NULL);
  board_timer_start(&s_state.timer, BOARD_TIMER_STEP_MS);
}

/**
 * @brief Whether a dead-man time is valid.
 * @param[in] ms 0 (off), or SYS_SESSION_DEADMAN_MIN_MS .. SYS_SESSION_DEADMAN_MAX_MS
 * @return true when valid
 */
static bool deadman_ok(uint32_t ms) {
  return ms == 0 || (ms >= SYS_SESSION_DEADMAN_MIN_MS && ms <= SYS_SESSION_DEADMAN_MAX_MS);
}

/**
 * @brief Takes a session's line and sub-ports out of the data matrix (their links go with them).
 * @param[in] s The session
 */
static void unregister_ports(session_t* s) {
  err_free(data_matrix_unregister(&s->line));
  for (uint32_t i = 0; i < s->port_count; i++) {
    err_free(data_matrix_unregister(&s->ports[i].port));
  }
}

/**
 * @brief Links a session's line with its provider, both ways.
 * @param[in] s The session
 * @return NULL, or the error of a link
 */
static err_h link_provider(const session_t* s) {
  const data_matrix_port_id_t provider = DATA_MATRIX_PORT(DATA_MATRIX_PORT_PROVIDER, s->provider);
  ERR_TRY(data_matrix_connect(&(data_matrix_link_t){.from = provider, .to = s->line.id}));
  return data_matrix_connect(&(data_matrix_link_t){.from = s->line.id, .to = provider});
}

/**
 * @brief Registers a session's line and sub-ports in the data matrix, then links the line with its provider.
 * @param[in] s The session
 * @return NULL, or the first error
 */
static err_h register_ports(session_t* s) {
  ERR_TRY(data_matrix_register(&s->line));
  for (uint32_t i = 0; i < s->port_count; i++) {
    ERR_TRY(data_matrix_register(&s->ports[i].port));
  }
  return link_provider(s);
}

err_h sys_session_set_boards(const sys_session_sub_t* rows, uint32_t n) {
  ERR_CHECK(n <= CONFIG_SYS_SESSION_PORTS, ERR_BAD_ARG);
  s_state.subs = rows;
  s_state.sub_count = (uint8_t)n;
  return NULL;
}

/**
 * @brief Links a session's sub-ports of the boards' rows with their modules, as the rows say.
 * @param[in] s The session
 * @return NULL, or the first error
 */
static err_h link_board(const session_t* s) {
  const sys_session_sub_t* rows = s_state.subs;
  for (uint32_t i = 0; i < s_state.sub_count; i++) {
    const data_matrix_port_id_t sub = SYS_SESSION_PORT(s->provider, rows[i].module);
    const data_matrix_port_id_t module = DATA_MATRIX_PORT(DATA_MATRIX_PORT_MODULE, rows[i].module);
    if (rows[i].ways & SYS_SESSION_IN) {
      ERR_TRY(data_matrix_connect(&(data_matrix_link_t){.from = sub, .to = module}));
    }
    if (rows[i].ways & SYS_SESSION_OUT) {
      ERR_TRY(data_matrix_connect(&(data_matrix_link_t){.from = module, .to = sub}));
    }
  }
  return NULL;
}

err_h sys_session_attach(uint8_t provider, uint32_t deadman_ms, sys_session_flag_e flags, const uint8_t* modules,
                         uint32_t n) {
  ERR_CHECK(provider <= PROVIDER_MAX && deadman_ok(deadman_ms) && (flags & ~SYS_SESSION_SAFETY) == 0u &&
                n <= CONFIG_SYS_SESSION_PORTS && (n == 0 || modules != NULL),
            ERR_BAD_ARG);
  const bool safety = (flags & SYS_SESSION_SAFETY) != 0u;
  // Its sub-ports: the client's, then what a board has and the client has not. Who the peer is, its hello says.
  uint8_t subs[CONFIG_SYS_SESSION_PORTS];
  uint32_t sub_n = n;
  if (n > 0) {
    memcpy(subs, modules, n);
  }
  for (uint32_t i = 0; i < s_state.sub_count; i++) {
    const uint8_t module = s_state.subs[i].module;
    if (n == 0 || memchr(subs, module, n) == NULL) {
      ERR_CHECK(sub_n < CONFIG_SYS_SESSION_PORTS, ERR_BAD_ARG);
      subs[sub_n++] = module;
    }
  }
  session_t* at = NULL;
  bool same = false;
  bool attached = false;
  {
    U_CRITICAL_GUARD(&s_lock);
    const session_t* was = on_provider(provider);
    if (was != NULL) {
      attached = true;
      same = was->attach_safety == safety && was->attach_ms == deadman_ms && was->client_count == n;
      for (uint32_t i = 0; same && i < n; i++) {
        same = (uint8_t)was->ports[i].port.id == modules[i];
      }
    }
    FOR_EACH_SESSION(s) {
      if (!attached && at == NULL && !s->used) {
        at = s;
        at->used = true;  // taken; its ports are not registered yet, so nothing reaches it
        at->open = at->known = false;
        at->provider = provider;
      }
    }
  }
  if (same) {
    return NULL;  // a stored record that attaches runs at every start
  }
  ERR_CHECK(!attached, ERR_BAD_ARG);
  ERR_CHECK(at != NULL, ERR_FULL, .max = CONFIG_SYS_SESSION_MAX);
  const sys_data_provider_state_e state = sys_data_provider_state(provider);
  err_h err = (state & SYS_DATA_PROVIDER_STATE_FRAMED) != 0 ? NULL : ERR_NEW(ERR_SESSION_NOT_FRAMED);
  if (err == NULL) {
    at->safety = at->attach_safety = safety;
    at->deadman_ms = at->attach_ms = (uint16_t)deadman_ms;
    at->rx_ms = at->ping_ms = uptime_ms();
    at->push_seq[0] = at->push_seq[1] = 0;
    at->port_count = (uint8_t)sub_n;
    at->client_count = (uint8_t)n;
    at->line = (data_matrix_port_t){.id = SYS_SESSION_PORT(provider, 0), .in = line_in};
    for (uint32_t i = 0; i < sub_n; i++) {
      at->ports[i] = (sub_port_t){.port = {.id = SYS_SESSION_PORT(provider, subs[i]), .in = sub_in},
                                  .session = (uint8_t)(at - s_state.sessions),
                                  .client = i < n,
                                  .board = board_has(subs[i])};
    }
    err = register_ports(at);
    if (err == NULL) {
      err = link_board(at);
    }
  }
  if (err != NULL) {
    unregister_ports(at);
    U_CRITICAL_GUARD(&s_lock);
    at->used = false;
    return err;
  }
  if (state & SYS_DATA_PROVIDER_STATE_UP) {
    send_hello(at);
  }
  return NULL;
}

err_h sys_session_detach(uint8_t provider) {
  session_t* s = NULL;
  {
    U_CRITICAL_GUARD(&s_lock);
    s = on_provider(provider);
  }
  if (s != NULL) {
    unregister_ports(s);  // first: the slot may be taken again as soon as it is free
    end_session(s, false, false, true);
  }
  return NULL;
}

err_h sys_session_deadman_set(uint8_t peer, uint32_t ms, bool safety) {
  ERR_CHECK(deadman_ok(ms), ERR_BAD_ARG);
  session_t* s = NULL;
  {
    U_CRITICAL_GUARD(&s_lock);
    s = open_with(peer);
    if (s != NULL) {
      s->safety = safety && ms > 0;
      s->deadman_ms = (uint16_t)ms;
      s->rx_ms = uptime_ms();
    }
  }
  ERR_CHECK(s != NULL, ERR_SESSION_NO_ROUTE, .dst = peer);
  return NULL;
}

err_h sys_session_leave(uint8_t peer) {
  session_t* s = NULL;
  uint8_t provider = 0u;
  {
    U_CRITICAL_GUARD(&s_lock);
    s = open_with(peer);
    provider = s != NULL ? s->provider : 0u;
    if (s != NULL) {
      s->safety = false;
      s->deadman_ms = 0;
    }
  }
  ERR_CHECK(s != NULL, ERR_SESSION_NO_ROUTE, .dst = peer);
  return SYS_EVENT_PUBLISH(SESSION_EV_LEFT, peer, 0, .provider = provider);
}

uint32_t sys_session_deadman_get(uint8_t peer) {
  U_CRITICAL_GUARD(&s_lock);
  const session_t* s = open_with(peer);
  return s != NULL ? s->deadman_ms : 0u;
}
