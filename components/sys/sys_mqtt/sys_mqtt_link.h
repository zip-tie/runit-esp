/**
 * @file sys_mqtt_link.h
 * @brief The board's MQTT link: TCP and the MQTT session kept up by one worker task while Wi-Fi is connected, the
 * broker, and channels: a pair of topics under a number, what comes in on one handed to its reader, what is sent on
 * one queued and published by the worker. provider_mqtt makes a channel of each MQTT provider; sys_mqtt_link_publish
 * sends on any topic without one. The MQTT client is the link's: nothing else reaches it. The worker's stack is made
 * by the first connect, the send queue when the link is first online: a board that never starts MQTT holds neither.
 */
#ifndef SYS_MQTT_LINK_H
#define SYS_MQTT_LINK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cmd_types.h"
#include "sys_mqtt_client.h"
#include "sys_mqtt_errors.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief The most bytes of a topic, its NUL included. */
#define SYS_MQTT_LINK_TOPIC_MAX 64u

/** @brief The most bytes of the broker's host name or address, its NUL included. */
#define SYS_MQTT_LINK_HOST_MAX 64u

/** @brief The most bytes kept per channel for polling the latest received payload (`sys_mqtt_link_poll_rx`). */
#define SYS_MQTT_LINK_RX_MAX SYS_MQTT_MAX_MSG_SIZE

/**
 * @brief A channel's reader, on the worker task: one message in (`data`, `len`), or with `data` NULL the link's
 * state (`len` != 0: online).
 */
typedef void (*sys_mqtt_link_rx_t)(void *ctx, const uint8_t *data, uint32_t len);

/**
 * @brief Sets the link up, once: its MQTT client, over the TCP socket of sys_tcp.h. No worker yet: it stays offline
 * until sys_mqtt_link_connect (the app's or the boot record's), which makes the worker; the worker then connects as
 * soon as Wi-Fi is connected (sys_wifi_connect is the app's or the boot's, never the link's).
 * @param broker_host The broker's host name or IPv4 address (1..63 characters).
 * @param broker_port The broker's TCP port (not 0).
 * @param client_id   The client ID of every connection (1..31 characters): no other client of the broker may have it.
 * @return NULL on success, ERR_MQTT_BAD_ARG for a bad argument or a second init, or ERR_MQTT_NO_MEM when the client's
 * mutex is not made.
 */
err_h sys_mqtt_link_init(const char *broker_host, uint16_t broker_port, const char *client_id);

/**
 * @brief Sets the broker the next connect goes to.
 * @param broker_host The host name or IPv4 address (1..63 characters).
 * @param broker_port The TCP port (not 0).
 * @return NULL on success, ERR_MQTT_BAD_ARG when the link is not initialised or the broker is not valid.
 */
MUST_USE err_h sys_mqtt_link_set_broker(const char *broker_host, uint16_t broker_port);

/**
 * @brief The broker's host and port.
 * @param[out] host_buf Receives the NUL-terminated host name or address.
 * @param      max_len  Size of `host_buf` in bytes.
 * @param[out] out_port Receives the TCP port.
 * @return NULL on success, or ERR_MQTT_BUFFER_FULL when the host does not fit `host_buf`.
 */
MUST_USE err_h sys_mqtt_link_get_broker(char *host_buf, size_t max_len, uint16_t *out_port);

/**
 * @brief Connects (TCP, MQTT) whenever Wi-Fi is connected, and reconnects after a loss. The first call makes the worker.
 * @return NULL on success, ERR_MQTT_BAD_ARG when the link is not initialised, or ERR_MQTT_NO_MEM when the worker is
 * not made.
 */
MUST_USE err_h sys_mqtt_link_connect(void);

/**
 * @brief Ends the session, closes the socket and stops reconnecting.
 * @return NULL on success, or ERR_MQTT_BAD_ARG when the link is not initialised.
 */
MUST_USE err_h sys_mqtt_link_disconnect(void);

/**
 * @brief The broker login the next connect gives ("" user: none) and the keepalive (0: none).
 * @param username      The user name, NUL-terminated; "" for none.
 * @param password      The password, NUL-terminated.
 * @param keepalive_sec The Keep-Alive interval in seconds; 0 turns it off.
 * @return NULL on success, ERR_MQTT_BAD_ARG when the link is not initialised or a name is too long.
 */
MUST_USE err_h sys_mqtt_link_set_login(const char *username, const char *password, uint16_t keepalive_sec);

/**
 * @brief The login's user name and the keepalive.
 * @param[out] user_buf          Receives the NUL-terminated user name.
 * @param      max_len           Size of `user_buf` in bytes.
 * @param[out] out_keepalive_sec Receives the Keep-Alive interval in seconds.
 * @return NULL on success, or ERR_MQTT_BUFFER_FULL when the user name does not fit `user_buf`.
 */
MUST_USE err_h sys_mqtt_link_get_login(char *user_buf, size_t max_len, uint16_t *out_keepalive_sec);

/**
 * @brief The client's state and id.
 * @param[out] out_state Receives the client's connection state.
 * @param[out] id_buf    Receives the NUL-terminated client ID.
 * @param      max_len   Size of `id_buf` in bytes.
 * @return NULL on success, or ERR_MQTT_BUFFER_FULL when the ID does not fit `id_buf`.
 */
MUST_USE err_h sys_mqtt_link_get_session(sys_mqtt_client_state_e *out_state, char *id_buf, size_t max_len);

/**
 * @brief Whether the MQTT session is up.
 * @return true when the session is online.
 */
bool sys_mqtt_link_is_online(void);

/**
 * @brief Whether the link is wanted: from sys_mqtt_link_connect to sys_mqtt_link_disconnect.
 * @return true while the link is wanted.
 */
bool sys_mqtt_link_is_enabled(void);

/**
 * @brief Opens channel `id`: `pub` the topic it publishes on, `sub` the filter it hears ("" = none; not both). `sub`
 * is a filter ("+" a level, "#" the rest; sys_mqtt_topic.h); every channel it matches gets a message, a filter shared
 * by channels is subscribed once and kept while one hears it. `pub` has no wildcard but for a last level "+", filled
 * when a message is sent with the level the last "+" of `sub` took from the last message in.
 * `id` is not open already (the registry's ids are unique); the calls below on it come only while it is open.
 * @param id  The channel's ID, not open already.
 * @param pub The topic it publishes on; "" for none.
 * @param sub The filter it hears; "" for none (`pub` and `sub` are not both "").
 * @param rx  The reader, called on the worker task with each message.
 * @param ctx Passed to `rx`.
 * @return ERR_MQTT_BAD_ARG, ERR_MQTT_TOPIC_TOO_LONG, ERR_MQTT_BAD_TOPIC, ERR_MQTT_PROVIDER_FULL, or the subscribe's
 * error when online.
 */
err_h sys_mqtt_link_open(uint8_t id, const char *pub, const char *sub, sys_mqtt_link_rx_t rx, void *ctx);

/**
 * @brief Closes channel `id`: its reader is not called again.
 * @param id The channel's ID.
 */
void sys_mqtt_link_close(uint8_t id);

/**
 * @brief Queues a message on channel `id`'s publish topic (CMD_SEND_URGENT: before the others). No room: it waits up to
 * `wait_ms` (CMD_SEND_NOWAIT: not at all), then ERR_BUSY. CMD_SEND_SPARE: ERR_BUSY at once when it would take the queue
 * past half. Before the link is first online: ERR_MQTT_NOT_CONNECTED.
 * A "/+" channel with no peer yet drops the message and returns NULL.
 * @param id      The channel's ID.
 * @param head    The payload, or its first part: 1..SYS_MQTT_MAX_MSG_SIZE bytes in all.
 * @param body    The rest of a payload in two parts, {0}: none.
 * @param flags   CMD_SEND_* (link_txq.h), or 0.
 * @param wait_ms How long to wait for room in the queue [ms].
 * @return NULL on success, ERR_MQTT_BAD_ARG for an empty payload, ERR_MQTT_BUFFER_FULL for a payload longer than
 * SYS_MQTT_MAX_MSG_SIZE, ERR_MQTT_NO_CHANNEL when the channel is not open or has no publish topic, ERR_MQTT_NOT_CONNECTED,
 * or ERR_BUSY.
 */
err_h sys_mqtt_link_send(uint8_t id, cmd_in_t head, cmd_in_t body, cmd_send_flag_e flags, uint32_t wait_ms);

/**
 * @brief Queues a message on `topic`, no channel needed: as sys_mqtt_link_send. Nothing comes in this way: receiving
 * needs a channel.
 * @param topic   The topic to publish on; it must not contain a wildcard.
 * @param data    The payload.
 * @param len     Payload length in bytes, 1..SYS_MQTT_MAX_MSG_SIZE.
 * @param flags   CMD_SEND_* (link_txq.h), or 0.
 * @param wait_ms How long to wait for room in the queue [ms].
 * @return NULL on success, ERR_MQTT_BAD_ARG for an empty topic or one ending in "/+", ERR_MQTT_BAD_TOPIC for another
 * wildcard, ERR_MQTT_TOPIC_TOO_LONG, or the errors of sys_mqtt_link_send for the payload.
 */
err_h sys_mqtt_link_publish(const char *topic, const uint8_t *data, uint32_t len, cmd_send_flag_e flags,
                            uint32_t wait_ms);

/**
 * @brief Sets channel `id`'s publish (`pub`) or subscribe topic, checked as by open; the subscription follows when
 * online.
 * @param id    The channel's ID.
 * @param pub   true for the publish topic, false for the subscribe filter.
 * @param topic The new topic or filter; "" for none (both topics of a channel may not be empty).
 * @return NULL on success, ERR_MQTT_BAD_ARG when both topics would be empty, or a check or subscribe error as by open.
 */
MUST_USE err_h sys_mqtt_link_set_topic(uint8_t id, bool pub, const char *topic);

/**
 * @brief Channel `id`'s publish (`pub`) or subscribe topic.
 * @param id          The channel's ID.
 * @param pub         true for the publish topic, false for the subscribe filter.
 * @param[out] buf    Receives the NUL-terminated topic.
 * @param      max_len Size of `buf` in bytes.
 * @return NULL on success, or ERR_MQTT_BUFFER_FULL when the topic does not fit `buf`.
 */
MUST_USE err_h sys_mqtt_link_get_topic(uint8_t id, bool pub, char *buf, size_t max_len);

/**
 * @brief Reads the latest message received on channel `id` since `*seq` (0 = any message received so far).
 * Copies up to `max_len` bytes into `buf`, writes the copied byte count to `*out_len`, and advances `*seq`
 * to the channel's monotonic message counter. Non-blocking; safe to call from the VM task.
 * @return true when a newer message was copied; false when no channel `id` is open or no new message arrived.
 */
bool sys_mqtt_link_poll_rx(uint8_t id, uint32_t *seq, uint8_t *buf, size_t max_len, size_t *out_len);

#ifdef __cplusplus
}
#endif

#endif /* SYS_MQTT_LINK_H */
