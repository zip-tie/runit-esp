/**
 * @file data_matrix.h
 * @brief The data matrix: the switch that links ports (data_matrix.md). A minimal, synchronous implementation: a
 * table of ports and their links and the calls that hand a packet on, on the sender's task; no role, no session, no
 * tag, no format, no queue, no task, no waiting.
 *
 *   module A                         switch                          module B
 *   data_matrix_send(&A.port, ...)  -> for each link A -> B:  ------> B.port.in(&B.port, A, flags, head, body)
 *
 * A port is anything a provider's bytes reach, the commands included: a module's, a provider's, a session's. The
 * owner EMBEDS the port in its own struct and fills `id` and `in`; the switch keeps its place while it is registered.
 * In `in` the owner gets its struct back from `self` (DATA_MATRIX_OWNER).
 *
 *   typedef struct { data_matrix_port_t port; ... } my_t;
 *   static void my_in(data_matrix_port_t* self, data_matrix_port_id_t from, cmd_send_flag_e flags, cmd_in_t head,
 *                     cmd_in_t body) {
 *     my_t* me = DATA_MATRIX_OWNER(self, my_t, port);   // ...
 *   }
 *   static my_t s_me = {.port = {.id = DATA_MATRIX_PORT(DATA_MATRIX_PORT_MODULE, 0x2A), .in = my_in}};
 *   data_matrix_send(&s_me.port, CMD_SEND_URGENT, (cmd_in_t){rec, len}, (cmd_in_t){0});
 *
 * data_matrix_send hands a packet to every port linked from the sender, data_matrix_send_except to all but one (what a
 * port passes on, never back to `from`): where a port's output goes is its links. data_matrix_send_to hands it to one
 * registered port by its name, with no link: an answer to the `from` a packet came with, a call to the port its
 * caller names. data_matrix_push_to is a stream's packet for the one session that asked for it.
 *
 * A packet is `head` and then `body`, so that a header goes before data that lies elsewhere with no copy of both. A
 * provider sends what its line brought in one part (`body` empty), and a session passes it on as it is: a module's
 * `in` finds the whole packet in `head`. The way out has either form, so a session's sub-port and a provider take both;
 * in two parts, `head` has the whole frame header and at most DATA_MATRIX_HEAD_MAX bytes.
 *
 * A packet carries its flags (CMD_SEND_*, cmd_types.h): the sender sets them, the switch hands them on unchanged
 * with the bytes, the taker honours what it can (a provider queues by them).
 *
 * The contract of a port: `in` is short, never blocks, copies what it keeps (the packet is valid for the call only); it
 * runs on the sender's task. The one wait: a provider's `in` waits for room on its line, at most its driver's bound,
 * when the sender did not say CMD_SEND_NOWAIT. Sends only from a task, never from an ISR; a packet with no link is
 * dropped. The switch does not wait for sends in flight, so the port's memory and its `in` stay valid after it is
 * unregistered (a send that took it before may still call it). An owner never frees a registered port: it stops sending
 * before it unregisters the port. The order in which the targets of one port get a packet is no promise.
 *
 * A send inside an `in`: a provider's `in` never sends, so every chain ends at a provider. A session's `in` sends on
 * at once (from its provider out of a sub-port, into a sub-port out to its provider); a module's `in` may pass on
 * what it takes (data_matrix_send_except(from)) or send from a callback (the router's call). Modules' ports that send
 * in their `in` are linked with sessions' sub-ports and providers only, never with each other: so no chain is a cycle,
 * and the switch checks none.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "cmd.h"
#include "errors.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief What a port belongs to: a module (its number), a provider (its id) or a session (its provider's id). */
//#ref-enum @alias Data matrix port kind
typedef enum {
  DATA_MATRIX_PORT_MODULE = 0,      //@alias Module @description A module's port, by its module number
  DATA_MATRIX_PORT_PROVIDER = 1,    //@alias Provider @description A provider's port, by its provider id
  DATA_MATRIX_PORT_SESSION = 0x80,  //@alias Session @description ORed with provider id (<0x80): a session's port or module sub-port
} data_matrix_port_kind_e;

/** @brief A port's name: its kind in the high byte, its id in the low one (DATA_MATRIX_PORT). Compared as a whole. */
typedef uint16_t data_matrix_port_id_t;

/**
 * @brief A port's name from its kind (data_matrix_port_kind_e) and its id (a module's number, a provider's id).
 * @usage DATA_MATRIX_PORT(DATA_MATRIX_PORT_MODULE, MODULE_ID_ROUTER)
 *        DATA_MATRIX_PORT(DATA_MATRIX_PORT_SESSION | provider, MODULE_ID_ROUTER)   // a session's commands
 */
#define DATA_MATRIX_PORT(kind, id) ((data_matrix_port_id_t)(((kind) << 8) | (id)))

/** @brief The struct a port is embedded in, from the port: `type` is the owner's struct, `member` the port's field. */
#define DATA_MATRIX_OWNER(self, type, member) ((type*)(void*)((char*)(self) - offsetof(type, member)))

/** @brief The most bytes of `head` of a packet in two parts: a frame's header and a stream's own fixed part. */
#define DATA_MATRIX_HEAD_MAX 16u
/** @brief The most bytes of a stream's own fixed part (data_matrix_push). */
#define DATA_MATRIX_PUSH_HEAD_MAX (DATA_MATRIX_HEAD_MAX - CMD_HEAD)

/** @brief A port: the switch's handle on an embedded data_matrix_port (see data_matrix_port below). */
typedef struct data_matrix_port data_matrix_port_t;

/**
 * @brief A port's input: bytes for its owner. On the sender's task: short, never blocks (a provider: at most its
 * bound, without CMD_SEND_NOWAIT), copies what it keeps.
 * @param self   The port (DATA_MATRIX_OWNER gives its owner).
 * @param from   The port the packet came out of.
 * @param flags  The sender's CMD_SEND_*.
 * @param head   The packet, or its first part; valid for the call only.
 * @param body   The rest of a packet in two parts, else empty; valid for the call only.
 */
typedef void (*data_matrix_in_f)(data_matrix_port_t* self, data_matrix_port_id_t from, cmd_send_flag_e flags,
                                 cmd_in_t head, cmd_in_t body);

/** @brief One port, embedded in its owner's struct. */
struct data_matrix_port {
  data_matrix_port_id_t id;  /**< The owner's: the port's name, unique among the registered ports */
  data_matrix_in_f in;       /**< The owner's: its input; NULL: the port takes nothing */
  uint8_t place;             /**< The switch's: the port's place in its table while it is registered */
};

/** @brief A link: the output of `from` goes to the input of `to`. */
typedef struct __attribute__((packed)) {
  data_matrix_port_id_t from;  /**< The port that sends (u16 LE) */
  data_matrix_port_id_t to;    /**< The port that takes (u16 LE) */
} data_matrix_link_t;

_Static_assert(sizeof(data_matrix_link_t) == 4, "data_matrix wire size");

/**
 * @brief Registers a port: keeps it and its place. A module's at boot; a provider's by its CREATE.
 * @param port  The port, the owner's (kept by pointer), its id and `in` filled.
 * @return NULL; ERR_BAD_ARG (NULL, a name already registered), ERR_FULL
 *         (CONFIG_DATA_MATRIX_PORTS taken)
 */
MUST_USE err_h data_matrix_register(data_matrix_port_t* port);

/**
 * @brief Unregisters a port: its links go with it. A provider's first thing at its REMOVE.
 * @param port  The port.
 * @return NULL; ERR_BAD_ARG (not registered)
 */
MUST_USE err_h data_matrix_unregister(data_matrix_port_t* port);

/**
 * @brief Links the output of `from` to the input of `to`. The same link again changes nothing.
 * @param link  The link.
 * @return NULL; ERR_BAD_ARG (an unknown port, a port to itself, `to` with no input),
 *         ERR_FULL (`from` already goes to CONFIG_DATA_MATRIX_TARGETS ports)
 */
MUST_USE err_h data_matrix_connect(const data_matrix_link_t* link);

/**
 * @brief Removes a link; not there: nothing changes.
 * @param link  The link.
 * @return NULL
 */
MUST_USE err_h data_matrix_disconnect(const data_matrix_link_t* link);

/**
 * @brief Sends a packet out of a port: to every port linked from it, unchanged, at once. Nothing when the port is not
 * registered or has no link. From a task only.
 * @param port   The owner's port.
 * @param flags  CMD_SEND_*: how the takers send it on.
 * @param head   The packet, or its first part; borrowed for the call.
 * @param body   The rest of a packet in two parts, {0}: none; borrowed for the call.
 */
void data_matrix_send(data_matrix_port_t* port, cmd_send_flag_e flags, cmd_in_t head, cmd_in_t body);

/**
 * @brief Sends a packet out of a port to one registered port by its name, with no link: an answer to `from`, a call
 * to the port its caller names.
 * @param port   The owner's port.
 * @param to     The target's name.
 * @param flags  CMD_SEND_*.
 * @param head   The packet, or its first part; borrowed for the call.
 * @param body   The rest of a packet in two parts, {0}: none; borrowed for the call.
 * @return true when `to` is registered and took it; false: no such port, or it takes nothing.
 */
bool data_matrix_send_to(data_matrix_port_t* port, data_matrix_port_id_t to, cmd_send_flag_e flags, cmd_in_t head,
                         cmd_in_t body);

/**
 * @brief Sends a packet out of a port to every port linked from it but one: what a port passes on, never back to the
 * port it came from.
 * @param port    The owner's port.
 * @param except  The port left out (the `from` of what is passed on).
 * @param flags   CMD_SEND_*.
 * @param head    The packet, or its first part; borrowed for the call.
 * @param body    The rest of a packet in two parts, {0}: none; borrowed for the call.
 */
void data_matrix_send_except(data_matrix_port_t* port, data_matrix_port_id_t except, cmd_send_flag_e flags,
                             cmd_in_t head, cmd_in_t body);

/**
 * @brief Whether a port has a link out: a sender skips building what nobody would get.
 * @param port  The owner's port.
 * @return true when it is registered and linked to at least one port.
 */
bool data_matrix_linked(const data_matrix_port_t* port);

/**
 * @brief Sends a PUSH out of a port, NOWAIT: [hdr PUSH, key = the port's number][head][data] to every port linked
 * from it, in two parts: `data` is not copied. A PUSH over CMD_FRAME_MAX, or a head over DATA_MATRIX_PUSH_HEAD_MAX, is
 * dropped.
 * @param port     The owner's port: a module's stream, named by its module number.
 * @param urgent   CMD_SEND_URGENT or 0.
 * @param head     A fixed part before the data (NULL: none), borrowed for the call.
 * @param head_len Bytes in head, at most DATA_MATRIX_PUSH_HEAD_MAX.
 * @param data     The data, borrowed for the call.
 * @param len      Bytes in data.
 */
void data_matrix_push(data_matrix_port_t* port, uint8_t urgent, const void* head, uint32_t head_len, const void* data,
                      uint32_t len);

/**
 * @brief data_matrix_push of what one session asked for: it goes to `to`, with no link needed, and to every linked port
 * that is no session's (a raw output carries the whole stream). Another session gets nothing, linked or not.
 * @param port     The owner's port: a module's stream, named by its module number.
 * @param to       The session's sub-port; 0: who asked has none, only the raw outputs get it.
 * @param urgent   CMD_SEND_URGENT or 0.
 * @param head     A fixed part before the data (NULL: none), borrowed for the call.
 * @param head_len Bytes in head.
 * @param data     The data, borrowed for the call.
 * @param len      Bytes in data.
 */
void data_matrix_push_to(data_matrix_port_t* port, data_matrix_port_id_t to, uint8_t urgent, const void* head,
                         uint32_t head_len, const void* data, uint32_t len);

/**
 * @brief The links, port by port: each output's targets.
 * @param out  Where the links go, may be NULL when max is 0.
 * @param max  Room in out, in links.
 * @return How many links there are; only the first `max` are written.
 */
uint32_t data_matrix_links(data_matrix_link_t* out, uint32_t max);

#ifdef __cplusplus
}
#endif
