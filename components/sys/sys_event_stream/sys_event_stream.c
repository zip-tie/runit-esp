/**
 * @file sys_event_stream.c
 * @brief The event stream (sys_event_stream): the EVENTS data matrix port, the keys peers follow, and the listeners that
 *        send events out of the port and drop the followed keys when a session ends. The API: sys_event_stream.h.
 */
#include "sys_event_stream.h"

#include <string.h>

#include "cmd.h"
#include "kconfig/sys_event_stream.h"
#include "sys_session_events.h"
#include "utils.h"

static void events_in(data_matrix_port_t* self, data_matrix_port_id_t from, cmd_send_flag_e flags, cmd_in_t head,
                      cmd_in_t body);

/** @brief The EVENTS port: its ID (DATA_MATRIX_PORT) and its input handler events_in. */
static data_matrix_port_t s_events = {.id = DATA_MATRIX_PORT(DATA_MATRIX_PORT_MODULE, MODULE_ID_SYS_EVENT),
                                      .in = events_in};

/** @brief One followed key: its owner (the peer's source ID) and the filter. */
typedef struct {
  uint8_t owner;
  sys_event_key_t filter;
} follow_t;

/** @brief The keys peers follow. A slot is used while its owner is not 0 (no peer is 0: a board or a client). */
static follow_t s_follow[CONFIG_SYS_EVENT_STREAM_FOLLOW_MAX];
/** @brief Guards s_follow. */
U_MUTEX_DEFINE(s_follow_mutex);

/**
 * @brief Whether two keys are the same: the same tag, source and channel (no "any" matching).
 * @param[in] a The first key
 * @param[in] b The second key
 * @return true when they are equal.
 */
static bool same_key(const sys_event_key_t* a, const sys_event_key_t* b) {
  return a->tag == b->tag && a->source == b->source && a->channel == b->channel;
}

err_h sys_event_stream_follow(uint8_t owner, const sys_event_key_t* filter) {
  ERR_CHECK(owner != 0u, ERR_BAD_ARG);
  U_MUTEX_GUARD(s_follow_mutex);
  follow_t* free_slot = NULL;
  for (uint32_t i = 0; i < ARRAY_LEN(s_follow); i++) {
    if (s_follow[i].owner == owner && same_key(&s_follow[i].filter, filter)) {
      return NULL;
    }
    if (s_follow[i].owner == 0u && free_slot == NULL) {
      free_slot = &s_follow[i];
    }
  }
  ERR_CHECK(free_slot != NULL, ERR_FULL, .max = CONFIG_SYS_EVENT_STREAM_FOLLOW_MAX);
  *free_slot = (follow_t){.owner = owner, .filter = *filter};
  return NULL;
}

void sys_event_stream_unfollow(uint8_t owner, const sys_event_key_t* filter) {
  U_MUTEX_GUARD(s_follow_mutex);
  for (uint32_t i = 0; i < ARRAY_LEN(s_follow); i++) {
    if (s_follow[i].owner == owner && same_key(&s_follow[i].filter, filter)) {
      s_follow[i].owner = 0u;
    }
  }
}

/**
 * @brief Whether a followed key (an owned slot of s_follow) matches the event.
 * @param[in] event The event
 * @return true when some peer follows it.
 */
static bool followed(const sys_event_t* event) {
  U_MUTEX_GUARD(s_follow_mutex);
  for (uint32_t i = 0; i < ARRAY_LEN(s_follow); i++) {
    if (s_follow[i].owner != 0u && sys_event_match(&s_follow[i].filter, event)) {
      return true;
    }
  }
  return false;
}

/**
 * @brief Sends an event out of EVENTS as it is, when it has the notify flag or a peer follows it: [hdr PUSH urgent,
 * MODULE_ID_SYS_EVENT][sys_event_t]. The port is told nothing of the event's module. NOWAIT: an event never waits for a
 * line. An event too long for one packet is dropped.
 * @param[in] event The event
 * @param[in] ctx   Unused
 * @return NULL.
 */
static err_h on_event(const sys_event_t* event, void* ctx) {
  (void)ctx;
  const uint32_t len = (uint32_t)(sizeof(*event) + event->len);
  if (len > CMD_DATA_MAX || ((event->flags & SYS_EVENT_NOTIFY) == 0u && !followed(event))) {
    return NULL;
  }
  data_matrix_push(&s_events, CMD_SEND_URGENT, NULL, 0, event, len);
  return NULL;
}

/**
 * @brief A session ended (SESSION_EV_GONE; the peer is the event's source): the keys it followed go with it.
 * @param[in] event The SESSION_GONE event; its source is the peer
 * @param[in] ctx   Unused
 * @return NULL.
 */
static err_h on_gone(const sys_event_t* event, void* ctx) {
  (void)ctx;
  U_MUTEX_GUARD(s_follow_mutex);
  for (uint32_t i = 0; i < ARRAY_LEN(s_follow); i++) {
    if (s_follow[i].owner == (uint8_t)event->key.source) {
      s_follow[i].owner = 0u;
    }
  }
  return NULL;
}

/**
 * @brief Passes on a sys_event_t from another board to every port linked from EVENTS but the one it came from (the
 * app's session). A packet whose length does not match an event is dropped. Never published here: its source and
 * channel are that board's own numbers, which mean nothing to this board's listeners; a remote device's events reach
 * them by sys_device_remote, as the local alias's.
 * @param[in] self  The EVENTS port
 * @param[in] from  The port the packet came from
 * @param[in] flags The packet's flags
 * @param[in] head  The packet: the frame header, then the event
 * @param[in] body  Empty: what comes in is in one part
 */
static void events_in(data_matrix_port_t* self, data_matrix_port_id_t from, cmd_send_flag_e flags, cmd_in_t head,
                      cmd_in_t body) {
  sys_event_t event;
  if (head.len < CMD_HEAD + sizeof(event)) {
    return;
  }
  memcpy(&event, head.data + CMD_HEAD, sizeof(event));
  if (head.len != CMD_HEAD + sizeof(event) + event.len) {
    return;
  }
  data_matrix_send_except(self, from, flags, head, body);
}

/**
 * @brief Before app_main: registers the port, subscribes the listener that sends events out of it (every event, first:
 * the notify ones and the followed ones go), and the listener for a session's end.
 */
__attribute__((constructor)) static void stream_start(void) {
  err_boot(data_matrix_register(&s_events));
  sys_event_listen_boot(SYS_EVENT_FILTER(SYS_EVENT_ANY_TAG), on_event, SYS_EVENT_RUN_FIRST);
  sys_event_listen_boot(SYS_EVENT_FILTER(SESSION_EV_GONE), on_gone, SYS_EVENT_RUN_INLINE);
}
