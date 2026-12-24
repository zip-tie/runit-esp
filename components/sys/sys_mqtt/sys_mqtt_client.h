/**
 * @file sys_mqtt_client.h
 * @brief The public interface of the standalone MQTT 3.1.1 client.
 */
#ifndef SYS_MQTT_CLIENT_H
#define SYS_MQTT_CLIENT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "sys_mqtt_errors.h"
#include "sys_mqtt_codec.h"

/** @brief The most bytes of an MQTT client identifier, its NUL included. */
#define SYS_MQTT_CLIENT_ID_MAX 32u

/** @brief The most bytes of an MQTT user name, its NUL included. */
#define SYS_MQTT_CLIENT_USER_MAX 32u

/** @brief The most bytes of an MQTT password, its NUL included. */
#define SYS_MQTT_CLIENT_PASS_MAX 64u

/** @brief The default Keep-Alive interval in seconds. */
#define SYS_MQTT_DEFAULT_KEEPALIVE_S 60u

/** @brief The most payload bytes of one MQTT message. */
#define SYS_MQTT_MAX_MSG_SIZE 512u

/** @brief The size of the client's TX and RX working buffers in bytes. */
#define SYS_MQTT_CLIENT_BUFFER_SIZE 640u

/**
 * @brief The states of the MQTT client's connection state machine.
 */
//#ref-enum @alias MQTT client state
typedef enum sys_mqtt_client_state {
    SYS_MQTT_STATE_DISCONNECTED = 0, //@alias Disconnected @description Client disconnected from broker
    SYS_MQTT_STATE_CONNECTING,       //@alias Connecting @description CONNECT sent, waiting for CONNACK
    SYS_MQTT_STATE_CONNECTED,        //@alias Connected @description Active MQTT session
    SYS_MQTT_STATE_ERROR             //@alias Error @description Connection, transport, or keep-alive error
} sys_mqtt_client_state_t;

/**
 * @brief The states of the streaming MQTT frame decoder.
 */
typedef enum sys_mqtt_parser_state {
    SYS_MQTT_PARSER_READ_TYPE = 0, /**< Waiting for the first byte of the fixed header. */
    SYS_MQTT_PARSER_READ_LENGTH,   /**< Decoding 1..4 bytes of Remaining Length. */
    SYS_MQTT_PARSER_READ_PAYLOAD,  /**< Accumulating the payload to complete the frame. */
    SYS_MQTT_PARSER_SKIP           /**< Frame longer than rx_buffer: rx_remaining_len bytes are skipped. */
} sys_mqtt_parser_state_t;

/**
 * @brief The injected interface of the MQTT client's transport layer.
 */
typedef struct sys_mqtt_transport_ops {
    int (*send)(void *context, const uint8_t *data, size_t len); /**< Sends bytes. */
    int (*receive)(void *context, uint8_t *buf, size_t max_len); /**< Receives bytes. */
} sys_mqtt_transport_ops_t;

/** @brief Forward declaration of the MQTT client instance type. */
typedef struct sys_mqtt_client sys_mqtt_client_t;

/**
 * @brief Receive callback for a PUBLISH message: the topic (`topic_len` bytes, no NUL) and the payload, taken directly
 * from the receive buffer.
 */
typedef void (*sys_mqtt_message_callback_t)(void *ctx, const char *topic, size_t topic_len, const uint8_t *payload,
                                            size_t payload_len);

/** @brief Callback for a SUBACK (subscribe acknowledgement). */
typedef void (*sys_mqtt_subscribe_callback_t)(sys_mqtt_client_t *client, uint16_t msg_id,
                                              uint8_t return_code, void *user_ctx);

/** @brief Callback for a publish acknowledgement: PUBACK for QoS 1, or the send itself for QoS 0. */
typedef void (*sys_mqtt_publish_callback_t)(sys_mqtt_client_t *client, uint16_t msg_id,
                                            void *user_ctx);

/** @brief Callback for an UNSUBACK (unsubscribe acknowledgement). */
typedef void (*sys_mqtt_unsubscribe_callback_t)(sys_mqtt_client_t *client, uint16_t msg_id,
                                                void *user_ctx);

/**
 * @brief The MQTT client instance.
 */
struct sys_mqtt_client {
    const sys_mqtt_transport_ops_t *transport_ops; /**< Transport send and receive operations. */
    void *transport_ctx;                           /**< Context of the transport layer. */

    sys_mqtt_client_state_t state;          /**< Current connection state. */
    uint16_t packet_id_counter;             /**< Counter of MQTT packet identifiers. */
    char client_id[SYS_MQTT_CLIENT_ID_MAX]; /**< Client identifier, NUL-terminated. */
    char username[SYS_MQTT_CLIENT_USER_MAX]; /**< Broker user name (empty: none). */
    char password[SYS_MQTT_CLIENT_PASS_MAX]; /**< Broker password (empty: none). */
    uint16_t keepalive_sec;                 /**< Keep-Alive interval in seconds. */
    uint32_t last_activity_time_ms;         /**< Timestamp of the last packet sent [ms]. */
    uint32_t heard_ms;                      /**< Timestamp of the last bytes received [ms]. */
    uint32_t asked_ms;                      /**< Timestamp of the CONNECT or PINGREQ whose answer is awaited [ms]. */
    bool ping_outstanding;                  /**< Whether a PINGRESP is awaited. */

    sys_mqtt_parser_state_t parser_state; /**< Current state of the stream decoder. */
    size_t rx_total_len;                  /**< Total length of the current RX frame. */
    size_t rx_consumed_len;               /**< Bytes collected in rx_buffer so far. */
    size_t rx_remaining_len;              /**< Decoded Remaining Length; while skipping, the bytes still to skip. */

    sys_mqtt_message_callback_t message_cb;         /**< Callback for a received PUBLISH message. */
    sys_mqtt_subscribe_callback_t subscribe_cb;     /**< Callback for SUBACK. */
    sys_mqtt_publish_callback_t publish_cb;         /**< Callback for a publish acknowledgement. */
    sys_mqtt_unsubscribe_callback_t unsubscribe_cb; /**< Callback for UNSUBACK. */
    void *user_ctx;                                 /**< User context passed to the callbacks. */

    SemaphoreHandle_t mutex; /**< FreeRTOS mutex guarding the transmit path. */

    uint8_t tx_buffer[SYS_MQTT_CLIENT_BUFFER_SIZE]; /**< Working transmit buffer. */
    uint8_t rx_buffer[SYS_MQTT_CLIENT_BUFFER_SIZE]; /**< Working receive buffer. */
};

/**
 * @brief Initialises an MQTT client instance, sets its default parameters and creates its mutex.
 * @param self          The instance to initialise.
 * @param transport_ops The complete table of transport operations (send and receive).
 * @param transport_ctx Context passed to the transport operations.
 * @param client_id     Client identifier (non-empty, length < SYS_MQTT_CLIENT_ID_MAX).
 * @return NULL on success, ERR_MQTT_BAD_ARG for bad arguments,
 *         ERR_MQTT_NO_MEM when the FreeRTOS mutex cannot be created.
 */
err_h sys_mqtt_client_init(sys_mqtt_client_t *self, const sys_mqtt_transport_ops_t *transport_ops,
                           void *transport_ctx, const char *client_id);

/**
 * @brief Deinitialises an MQTT client instance: sends DISCONNECT when connected, then releases the mutex.
 * @param self The instance to deinitialise.
 * @return NULL on success, or ERR_MQTT_BAD_ARG when @p self == NULL.
 */
err_h sys_mqtt_client_deinit(sys_mqtt_client_t *self);

/**
 * @brief Replaces the transport layer and its context in an MQTT client instance.
 * @param self          The MQTT client instance.
 * @param transport_ops The complete table of transport operations (send and receive).
 * @param transport_ctx Context passed to the transport operations.
 * @return NULL on success, or ERR_MQTT_BAD_ARG for invalid arguments.
 */
err_h sys_mqtt_client_set_transport(sys_mqtt_client_t *self,
                                    const sys_mqtt_transport_ops_t *transport_ops,
                                    void *transport_ctx);

/**
 * @brief Sets the MQTT client's Keep-Alive interval (0 turns Keep-Alive off).
 * @param self          The MQTT client instance.
 * @param keepalive_sec The new Keep-Alive interval in seconds.
 * @return NULL on success, or ERR_MQTT_BAD_ARG when @p self == NULL.
 */
err_h sys_mqtt_client_set_keepalive(sys_mqtt_client_t *self, uint16_t keepalive_sec);

/**
 * @brief Sets the client identifier used by the next CONNECT.
 * @param self      The MQTT client instance.
 * @param client_id Identifier (non-empty, length < SYS_MQTT_CLIENT_ID_MAX).
 * @return NULL on success, ERR_MQTT_BAD_ARG for bad arguments.
 */
err_h sys_mqtt_client_set_client_id(sys_mqtt_client_t *self, const char *client_id);

/**
 * @brief Sets the user name and password sent in the next CONNECT (empty: no authentication).
 * @param self     The MQTT client instance.
 * @param username User name (length < SYS_MQTT_CLIENT_USER_MAX).
 * @param password Password (length < SYS_MQTT_CLIENT_PASS_MAX).
 * @return NULL on success, ERR_MQTT_BAD_ARG for bad arguments.
 */
err_h sys_mqtt_client_set_credentials(sys_mqtt_client_t *self, const char *username, const char *password);

/**
 * @brief Returns the broker user name (empty string: none).
 * @param self The MQTT client instance.
 * @return Pointer to the string, or NULL when @p self == NULL.
 */
const char *sys_mqtt_client_get_username(const sys_mqtt_client_t *self);

/**
 * @brief Returns the current connection state of the MQTT client.
 * @param self The MQTT client instance (may be NULL).
 * @return The current state, or SYS_MQTT_STATE_DISCONNECTED when @p self == NULL.
 */
sys_mqtt_client_state_t sys_mqtt_client_get_state(const sys_mqtt_client_t *self);

/**
 * @brief Returns the currently configured Keep-Alive interval in seconds.
 * @param self The MQTT client instance (may be NULL).
 * @return The Keep-Alive interval in seconds, or 0 when @p self == NULL.
 */
uint16_t sys_mqtt_client_get_keepalive(const sys_mqtt_client_t *self);

/**
 * @brief Checks whether the MQTT client is in the SYS_MQTT_STATE_CONNECTED state.
 * @param self The MQTT client instance (may be NULL).
 * @return true when @p self != NULL and the state is SYS_MQTT_STATE_CONNECTED, otherwise false.
 */
bool sys_mqtt_client_is_connected(const sys_mqtt_client_t *self);

/**
 * @brief Returns the MQTT client identifier stored in the instance.
 * @param self The MQTT client instance (may be NULL).
 * @return Pointer to the client_id string, or NULL when @p self == NULL.
 */
const char *sys_mqtt_client_get_client_id(const sys_mqtt_client_t *self);

/**
 * @brief Registers (or, with @p cb == NULL, unregisters) the callback for received PUBLISH messages.
 * @param self     The MQTT client instance.
 * @param cb       The callback (may be NULL).
 * @param user_ctx User context passed to the callbacks.
 * @return NULL on success, or ERR_MQTT_BAD_ARG when @p self == NULL.
 */
err_h sys_mqtt_client_set_message_callback(sys_mqtt_client_t *self, sys_mqtt_message_callback_t cb,
                                           void *user_ctx);

/**
 * @brief Registers (or, with @p cb == NULL, unregisters) the SUBACK callback.
 * @param self The MQTT client instance.
 * @param cb   The callback (may be NULL).
 * @return NULL on success, or ERR_MQTT_BAD_ARG when @p self == NULL.
 */
err_h sys_mqtt_client_set_subscribe_callback(sys_mqtt_client_t *self,
                                             sys_mqtt_subscribe_callback_t cb);

/**
 * @brief Registers (or, with @p cb == NULL, unregisters) the publish acknowledgement callback.
 * @param self The MQTT client instance.
 * @param cb   The callback (may be NULL).
 * @return NULL on success, or ERR_MQTT_BAD_ARG when @p self == NULL.
 */
err_h sys_mqtt_client_set_publish_callback(sys_mqtt_client_t *self, sys_mqtt_publish_callback_t cb);

/**
 * @brief Registers (or, with @p cb == NULL, unregisters) the UNSUBACK callback.
 * @param self The MQTT client instance.
 * @param cb   The callback (may be NULL).
 * @return NULL on success, or ERR_MQTT_BAD_ARG when @p self == NULL.
 */
err_h sys_mqtt_client_set_unsubscribe_callback(sys_mqtt_client_t *self,
                                               sys_mqtt_unsubscribe_callback_t cb);

/**
 * @brief Builds and sends an MQTT CONNECT packet under the TX mutex.
 * @param self The MQTT client instance.
 * @return NULL on success, ERR_MQTT_BAD_ARG when @p self == NULL,
 *         ERR_MQTT_MUTEX_TIMEOUT when the TX mutex is not taken, ERR_MQTT_TRANSPORT
 *         on a send error, or the error returned by the codec.
 */
err_h sys_mqtt_client_connect(sys_mqtt_client_t *self);

/**
 * @brief Sends an MQTT DISCONNECT packet under the TX mutex and moves to the DISCONNECTED state.
 * @param self The MQTT client instance.
 * @return NULL on success (also when the client is already disconnected),
 *         ERR_MQTT_BAD_ARG when @p self == NULL, ERR_MQTT_MUTEX_TIMEOUT on a mutex timeout,
 *         or ERR_MQTT_TRANSPORT on a send error.
 */
err_h sys_mqtt_client_disconnect(sys_mqtt_client_t *self);

/**
 * @brief The transport is gone, or is about to be closed: moves to the DISCONNECTED state and sends nothing. It waits for
 * a send of another task to end, and no send starts after it, so the transport can be closed then.
 * @param self The MQTT client instance.
 */
void sys_mqtt_client_lost(sys_mqtt_client_t *self);

/**
 * @brief Publishes an MQTT message on the given topic with QoS 0 and retain = false.
 * @param self    The MQTT client instance.
 * @param topic   Topic name (non-empty, NUL-terminated).
 * @param payload Payload of the message (may be NULL when @p len == 0).
 * @param len     Payload length in bytes (<= SYS_MQTT_MAX_MSG_SIZE).
 * @return NULL on success, or the error code of sys_mqtt_client_publish_ex().
 */
err_h sys_mqtt_client_publish(sys_mqtt_client_t *self, const char *topic, const uint8_t *payload,
                              size_t len);

/**
 * @brief Publishes an MQTT message with an explicit QoS and retain flag, and optionally returns its msg_id.
 * @param self       The MQTT client instance.
 * @param topic      Topic name (non-empty, NUL-terminated).
 * @param payload    Payload of the message (may be NULL when @p len == 0).
 * @param len        Payload length in bytes (<= SYS_MQTT_MAX_MSG_SIZE).
 * @param qos        Quality of Service level (QoS 0, 1 or 2).
 * @param retain     RETAIN flag.
 * @param out_msg_id Optional output: the assigned packet identifier (may be NULL).
 * @return NULL on success, ERR_MQTT_BAD_ARG, ERR_MQTT_NOT_CONNECTED,
 *         ERR_MQTT_BUFFER_FULL, ERR_MQTT_MUTEX_TIMEOUT or ERR_MQTT_TRANSPORT.
 */
err_h sys_mqtt_client_publish_ex(sys_mqtt_client_t *self, const char *topic, const uint8_t *payload,
                                 size_t len, sys_mqtt_qos_t qos, bool retain, uint16_t *out_msg_id);

/**
 * @brief Sends a SUBSCRIBE packet for a topic filter and registers the callback for received PUBLISH messages.
 * @param self       The MQTT client instance.
 * @param topic      Topic filter to subscribe to.
 * @param cb         Callback called for received PUBLISH messages.
 * @param ctx        User context passed to the callbacks.
 * @param out_msg_id Optional output: the assigned packet identifier (may be NULL).
 * @return NULL on success, ERR_MQTT_BAD_ARG, ERR_MQTT_NOT_CONNECTED,
 *         ERR_MQTT_MUTEX_TIMEOUT or ERR_MQTT_TRANSPORT.
 */
err_h sys_mqtt_client_subscribe(sys_mqtt_client_t *self, const char *topic,
                                sys_mqtt_message_callback_t cb, void *ctx, uint16_t *out_msg_id);

/**
 * @brief Sends an UNSUBSCRIBE packet for the given topic filter.
 * @param self       The MQTT client instance.
 * @param topic      Topic filter to unsubscribe from.
 * @param out_msg_id Optional output: the assigned packet identifier (may be NULL).
 * @return NULL on success, ERR_MQTT_BAD_ARG, ERR_MQTT_NOT_CONNECTED,
 *         ERR_MQTT_MUTEX_TIMEOUT or ERR_MQTT_TRANSPORT.
 */
err_h sys_mqtt_client_unsubscribe(sys_mqtt_client_t *self, const char *topic, uint16_t *out_msg_id);

/**
 * @brief Runs one network and Keep-Alive cycle: receives bytes, feeds the parser, and sends PINGREQ or times out.
 * @param self The MQTT client instance.
 * @return NULL on success, ERR_MQTT_BAD_ARG, ERR_MQTT_NOT_CONNECTED,
 *         ERR_MQTT_TIMEOUT, ERR_MQTT_TRANSPORT, ERR_MQTT_PROTOCOL,
 *         or the error returned by the packet dispatcher. A frame longer than the RX buffer is not returned here: it is
 *         reported and skipped, as in sys_mqtt_client_parser_feed().
 */
err_h sys_mqtt_client_yield(sys_mqtt_client_t *self);

/**
 * @brief Feeds a chunk of received bytes to the streaming MQTT frame parser.
 * @param self The MQTT client instance.
 * @param data The received bytes (may be NULL only when @p len == 0).
 * @param len  Number of bytes in @p data.
 * @return NULL on success, ERR_MQTT_BAD_ARG, ERR_MQTT_PROTOCOL,
 *         or the error returned by sys_mqtt_client_dispatch_packet(). A frame longer than the RX buffer is not returned
 *         as an error: it is reported (err_report, ERR_MQTT_RX_TOO_LONG) and skipped, and the session goes on.
 */
err_h sys_mqtt_client_parser_feed(sys_mqtt_client_t *self, const uint8_t *data, size_t len);

/**
 * @brief Decodes the complete MQTT frame held in rx_buffer, updates the state and calls the callbacks.
 * @param self The MQTT client instance.
 * @return NULL on success, ERR_MQTT_BAD_ARG, ERR_MQTT_PROTOCOL,
 *         ERR_MQTT_CONNECT_FAIL, ERR_MQTT_SUB_FAIL, or an error of the PUBACK send.
 */
MUST_USE err_h sys_mqtt_client_dispatch_packet(sys_mqtt_client_t *self);

#endif /* SYS_MQTT_CLIENT_H */
