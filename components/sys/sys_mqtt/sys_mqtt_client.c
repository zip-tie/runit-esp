/**
 * @file sys_mqtt_client.c
 * @brief The MQTT 3.1.1 client (sys_mqtt_client.h): the packet send and receive paths, the stream decoder, the
 * packet handlers and Keep-Alive. The transport is injected; the TX path is guarded by a FreeRTOS mutex.
 */
#include "sys_mqtt_client.h"

#include <string.h>

#include "board_time.h"
#include "kconfig/sys_mqtt.h"
#include "sys_mqtt_codec.h"
#include "utils.h"

/** @brief Wait for the TX mutex [ms]. */
#define SYS_MQTT_MUTEX_TIMEOUT_MS 1000u
/** @brief Continuation bit of a Remaining Length byte. */
#define SYS_MQTT_RL_CONT_BIT 0x80u
/** @brief Most bytes of a Remaining Length field. */
#define SYS_MQTT_RL_MAX_BYTES 4u
/** @brief Return code of a refused subscription in a SUBACK. */
#define SYS_MQTT_SUBACK_FAIL 0x80u
/** @brief Length of an UNSUBACK packet: fixed header and packet identifier. */
#define SYS_MQTT_UNSUBACK_LEN 4u

/**
 * @brief Takes the TX mutex, waiting up to SYS_MQTT_MUTEX_TIMEOUT_MS. The caller gives it back with xSemaphoreGive.
 * @param self The client.
 * @return NULL, or ERR_MQTT_MUTEX_TIMEOUT when it is not taken in time.
 */
static err_h lock_tx(sys_mqtt_client_t *self)
{
    if (xSemaphoreTake(self->mutex, MSEC(SYS_MQTT_MUTEX_TIMEOUT_MS)) != pdTRUE) {
        return ERR_NEW(ERR_MQTT_MUTEX_TIMEOUT, .wait_ms = SYS_MQTT_MUTEX_TIMEOUT_MS);
    }
    return NULL;
}

/**
 * @brief Sends the first `frame_len` bytes of tx_buffer through the transport. The caller holds the TX mutex.
 * @param self      The client.
 * @param frame_len Length of the frame in bytes.
 * @return NULL, or ERR_MQTT_TRANSPORT when the transport sends another count.
 */
static err_h send_tx_frame(sys_mqtt_client_t *self, size_t frame_len)
{
    int sent = self->transport_ops->send(self->transport_ctx, self->tx_buffer, frame_len);
    if (sent < 0 || (size_t)sent != frame_len) {
        return ERR_NEW(ERR_MQTT_TRANSPORT, .code = (int32_t)sent);
    }
    return NULL;
}

/**
 * @brief Sends the TX frame and, on success, stamps the activity time. A failure moves the client to ERROR.
 * @param self      The client.
 * @param frame_len Length of the frame in bytes.
 * @return NULL, or the transport's error.
 */
static err_h send_and_update_activity(sys_mqtt_client_t *self, size_t frame_len)
{
    err_h err = send_tx_frame(self, frame_len);
    if (err != NULL) {
        self->state = SYS_MQTT_STATE_ERROR;
        return err;
    }

    self->last_activity_time_ms = (uint32_t)board_time_uptime_ms();
    return NULL;
}

/**
 * @brief Advances the packet identifier counter; identifiers run 1..65535 and skip 0.
 * @param self The client.
 * @return The new packet identifier.
 */
static uint16_t next_packet_id(sys_mqtt_client_t *self)
{
    self->packet_id_counter++;
    if (self->packet_id_counter == 0u) {
        self->packet_id_counter = 1u;
    }
    return self->packet_id_counter;
}

/**
 * @brief Resets the stream decoder to wait for the type byte of the next frame.
 * @param self The client.
 */
static void parser_reset(sys_mqtt_client_t *self)
{
    self->parser_state = SYS_MQTT_PARSER_READ_TYPE;
    self->rx_total_len = 0u;
    self->rx_consumed_len = 0u;
    self->rx_remaining_len = 0u;
}

/**
 * @brief Takes the TX mutex of a CONNECTED client. The state is looked at with the mutex held: once
 * sys_mqtt_client_lost() has returned, nobody sends on the transport any more.
 * @param self The client.
 * @return NULL with the mutex held, ERR_MQTT_NOT_CONNECTED, or the mutex's error.
 */
static err_h lock_connected(sys_mqtt_client_t *self)
{
    err_h err = lock_tx(self);
    if (err != NULL) {
        return err;
    }
    if (self->state != SYS_MQTT_STATE_CONNECTED) {
        (void)xSemaphoreGive(self->mutex);
        return ERR_NEW(ERR_MQTT_NOT_CONNECTED);
    }
    return NULL;
}

err_h sys_mqtt_client_init(sys_mqtt_client_t *self, const sys_mqtt_transport_ops_t *transport_ops,
                           void *transport_ctx, const char *client_id)
{
    size_t id_len = strlen(client_id);
    if (id_len == 0u || id_len >= SYS_MQTT_CLIENT_ID_MAX) {
        return ERR_NEW(ERR_MQTT_BAD_ARG);
    }

    SemaphoreHandle_t mutex = xSemaphoreCreateMutex();
    if (mutex == NULL) {
        return ERR_NEW(ERR_MQTT_NO_MEM);
    }

    memset(self, 0, sizeof(*self));
    self->transport_ops = transport_ops;
    self->transport_ctx = transport_ctx;
    self->state = SYS_MQTT_STATE_DISCONNECTED;
    self->parser_state = SYS_MQTT_PARSER_READ_TYPE;
    self->keepalive_sec = SYS_MQTT_DEFAULT_KEEPALIVE_S;
    memcpy(self->client_id, client_id, id_len);
    self->client_id[id_len] = '\0';
    self->mutex = mutex;

    return NULL;
}

void sys_mqtt_client_set_keepalive(sys_mqtt_client_t *self, uint16_t keepalive_sec)
{
    self->keepalive_sec = keepalive_sec;
}

sys_mqtt_client_state_t sys_mqtt_client_get_state(const sys_mqtt_client_t *self)
{
    return self->state;
}

err_h sys_mqtt_client_set_client_id(sys_mqtt_client_t *self, const char *client_id)
{
    size_t len = strlen(client_id);
    if (len == 0u || len >= sizeof(self->client_id)) {
        return ERR_NEW(ERR_MQTT_BAD_ARG);
    }
    memcpy(self->client_id, client_id, len + 1u);
    return NULL;
}

err_h sys_mqtt_client_set_credentials(sys_mqtt_client_t *self, const char *username, const char *password)
{
    if (strlen(username) >= sizeof(self->username) || strlen(password) >= sizeof(self->password)) {
        return ERR_NEW(ERR_MQTT_BAD_ARG);
    }
    memset(self->username, 0, sizeof(self->username));
    memset(self->password, 0, sizeof(self->password));
    memcpy(self->username, username, strlen(username));
    memcpy(self->password, password, strlen(password));
    return NULL;
}

const char *sys_mqtt_client_get_username(const sys_mqtt_client_t *self)
{
    return self->username;
}

uint16_t sys_mqtt_client_get_keepalive(const sys_mqtt_client_t *self)
{
    return self->keepalive_sec;
}

bool sys_mqtt_client_is_connected(const sys_mqtt_client_t *self)
{
    return self->state == SYS_MQTT_STATE_CONNECTED;
}

const char *sys_mqtt_client_get_client_id(const sys_mqtt_client_t *self)
{
    return self->client_id;
}

err_h sys_mqtt_client_connect(sys_mqtt_client_t *self)
{
    err_h err = lock_tx(self);
    if (err != NULL) {
        return err;
    }

    size_t frame_len = 0u;
    err = sys_mqtt_codec_build_connect(self->tx_buffer, sizeof(self->tx_buffer), self->client_id,
                                       self->username, self->password, self->keepalive_sec, true, &frame_len);
    if (err == NULL) {
        err = send_tx_frame(self, frame_len);
        if (err != NULL) {
            self->state = SYS_MQTT_STATE_ERROR;
        } else {
            self->state = SYS_MQTT_STATE_CONNECTING;
            self->ping_outstanding = false;
            self->last_activity_time_ms = (uint32_t)board_time_uptime_ms();
            self->asked_ms = self->last_activity_time_ms;
            parser_reset(self); /* a new stream: the last one may have ended inside a packet */
        }
    }

    (void)xSemaphoreGive(self->mutex);
    return err;
}

err_h sys_mqtt_client_disconnect(sys_mqtt_client_t *self)
{
    if (self->state == SYS_MQTT_STATE_DISCONNECTED) {
        return NULL;
    }

    err_h err = lock_tx(self);
    if (err != NULL) {
        return err;
    }

    size_t frame_len = 0u;
    err = sys_mqtt_codec_build_disconnect(self->tx_buffer, sizeof(self->tx_buffer), &frame_len);
    if (err == NULL) {
        err = send_tx_frame(self, frame_len);
    }

    self->state = SYS_MQTT_STATE_DISCONNECTED;
    self->ping_outstanding = false;
    (void)xSemaphoreGive(self->mutex);
    return err;
}

void sys_mqtt_client_lost(sys_mqtt_client_t *self)
{
    err_h err = lock_tx(self);
    self->state = SYS_MQTT_STATE_DISCONNECTED;
    self->ping_outstanding = false;
    if (err != NULL) {
        err_report(err); /* a send that never returns: closing its socket ends it */
        return;
    }
    (void)xSemaphoreGive(self->mutex);
}

err_h sys_mqtt_client_publish(sys_mqtt_client_t *self, const char *topic, const uint8_t *payload,
                              size_t len)
{
    return sys_mqtt_client_publish_ex(self, topic, payload, len, SYS_MQTT_QOS_0, false, NULL);
}

err_h sys_mqtt_client_publish_ex(sys_mqtt_client_t *self, const char *topic, const uint8_t *payload,
                                 size_t len, sys_mqtt_qos_t qos, bool retain, uint16_t *out_msg_id)
{
    if (len > SYS_MQTT_MAX_MSG_SIZE) {
        return ERR_NEW(ERR_MQTT_BUFFER_FULL, .needed_len = (uint32_t)len,
                       .buffer_len = SYS_MQTT_MAX_MSG_SIZE);
    }

    err_h err = lock_connected(self);
    if (err != NULL) {
        return err;
    }

    uint16_t msg_id = (qos > SYS_MQTT_QOS_0) ? next_packet_id(self) : 0u;
    size_t frame_len = 0u;
    err = sys_mqtt_codec_build_publish(self->tx_buffer, sizeof(self->tx_buffer), topic, payload,
                                       len, qos, retain, msg_id, &frame_len);
    if (err == NULL) {
        err = send_and_update_activity(self, frame_len);
    }
    if (err == NULL && out_msg_id != NULL) {
        *out_msg_id = msg_id;
    }

    (void)xSemaphoreGive(self->mutex);
    return err;
}

err_h sys_mqtt_client_subscribe(sys_mqtt_client_t *self, const char *topic,
                                sys_mqtt_message_callback_t cb, void *ctx, uint16_t *out_msg_id)
{
    err_h err = lock_connected(self);
    if (err != NULL) {
        return err;
    }

    uint16_t msg_id = next_packet_id(self);
    size_t frame_len = 0u;
    err = sys_mqtt_codec_build_subscribe(self->tx_buffer, sizeof(self->tx_buffer), topic,
                                         SYS_MQTT_QOS_1, msg_id, &frame_len);
    if (err == NULL) {
        err = send_and_update_activity(self, frame_len);
    }
    if (err == NULL) {
        self->message_cb = cb;
        self->user_ctx = ctx;
        if (out_msg_id != NULL) {
            *out_msg_id = msg_id;
        }
    }

    (void)xSemaphoreGive(self->mutex);
    return err;
}

err_h sys_mqtt_client_unsubscribe(sys_mqtt_client_t *self, const char *topic, uint16_t *out_msg_id)
{
    err_h err = lock_connected(self);
    if (err != NULL) {
        return err;
    }

    uint16_t msg_id = next_packet_id(self);
    size_t frame_len = 0u;
    err = sys_mqtt_codec_build_unsubscribe(self->tx_buffer, sizeof(self->tx_buffer), topic, msg_id,
                                           &frame_len);
    if (err == NULL) {
        err = send_and_update_activity(self, frame_len);
    }
    if (err == NULL && out_msg_id != NULL) {
        *out_msg_id = msg_id;
    }

    (void)xSemaphoreGive(self->mutex);
    return err;
}

/**
 * @brief Sends a PUBACK for `msg_id` under the TX mutex.
 * @param self   The client.
 * @param msg_id The packet identifier to acknowledge.
 * @return NULL, or the error of the mutex or of the send.
 */
static err_h send_puback(sys_mqtt_client_t *self, uint16_t msg_id)
{
    err_h err = lock_tx(self);
    if (err != NULL) {
        return err;
    }

    size_t frame_len = 0u;
    err = sys_mqtt_codec_build_puback(self->tx_buffer, sizeof(self->tx_buffer), msg_id, &frame_len);
    if (err == NULL) {
        err = send_and_update_activity(self, frame_len);
    }

    (void)xSemaphoreGive(self->mutex);
    return err;
}

/**
 * @brief Sends a PINGREQ under the TX mutex. On success a ping is outstanding and the activity time is `now_ms`.
 * @param self   The client.
 * @param now_ms The current time [ms].
 * @return NULL, or the error of the mutex or of the send (a failed send moves the client to ERROR).
 */
static err_h send_pingreq(sys_mqtt_client_t *self, uint32_t now_ms)
{
    err_h err = lock_tx(self);
    if (err != NULL) {
        return err;
    }

    size_t frame_len = 0u;
    err = sys_mqtt_codec_build_pingreq(self->tx_buffer, sizeof(self->tx_buffer), &frame_len);
    if (err == NULL) {
        err = send_tx_frame(self, frame_len);
        if (err != NULL) {
            self->state = SYS_MQTT_STATE_ERROR;
        } else {
            self->ping_outstanding = true;
            self->last_activity_time_ms = now_ms;
            self->asked_ms = now_ms;
        }
    }

    (void)xSemaphoreGive(self->mutex);
    return err;
}

/**
 * @brief Handles a CONNACK: return code 0 makes the session CONNECTED; any other code moves the client to ERROR.
 * @param self The client.
 * @return NULL, ERR_MQTT_CONNECT_FAIL for a refused CONNECT, or a parse error.
 */
static err_h handle_connack(sys_mqtt_client_t *self)
{
    uint8_t rc = 0u;
    bool session_present = false;
    err_h err =
        sys_mqtt_codec_parse_connack(self->rx_buffer, self->rx_total_len, &rc, &session_present);
    if (err != NULL) {
        return err;
    }
    if (rc != 0u) {
        self->state = SYS_MQTT_STATE_ERROR;
        return ERR_NEW(ERR_MQTT_CONNECT_FAIL, .return_code = rc);
    }

    self->state = SYS_MQTT_STATE_CONNECTED;
    self->ping_outstanding = false;
    return NULL;
}

/**
 * @brief Handles a PUBLISH: a QoS 1 message is acknowledged first, then the message callback runs.
 * @param self The client.
 * @return NULL, or the parse error or the PUBACK's error.
 */
static err_h handle_publish(sys_mqtt_client_t *self)
{
    const char *topic = NULL;
    size_t topic_len = 0u;
    const uint8_t *payload = NULL;
    size_t payload_len = 0u;
    sys_mqtt_qos_t qos = SYS_MQTT_QOS_0;
    uint16_t msg_id = 0u;

    err_h err = sys_mqtt_codec_parse_publish(self->rx_buffer, self->rx_total_len, &topic,
                                             &topic_len, &payload, &payload_len, &qos, &msg_id);
    if (err != NULL) {
        return err;
    }

    if (qos == SYS_MQTT_QOS_1) {
        err = send_puback(self, msg_id);
        if (err != NULL) {
            return err;
        }
    }

    if (self->message_cb != NULL && topic_len > 0u) {
        self->message_cb(self->user_ctx, topic, topic_len, payload, payload_len);
    }
    return NULL;
}

/**
 * @brief Handles a SUBACK: reports a refused subscription. The session goes on: the broker refused one filter (0x80), the others work.
 * @param self The client.
 * @return NULL, or a parse error.
 */
static err_h handle_suback(sys_mqtt_client_t *self)
{
    uint16_t msg_id = 0u;
    uint8_t rc = 0u;
    err_h err = sys_mqtt_codec_parse_suback(self->rx_buffer, self->rx_total_len, &msg_id, &rc);
    if (err != NULL) {
        return err;
    }

    if (rc == SYS_MQTT_SUBACK_FAIL) {
        err_report(ERR_NEW(ERR_MQTT_SUB_FAIL, .msg_id = msg_id, .return_code = rc));
    }
    return NULL;
}

/**
 * @brief Handles a PUBACK: checks it.
 * @param self The client.
 * @return NULL, or a parse error.
 */
static err_h handle_puback(sys_mqtt_client_t *self)
{
    uint16_t msg_id = 0u;
    return sys_mqtt_codec_parse_puback(self->rx_buffer, self->rx_total_len, &msg_id);
}

/**
 * @brief Handles an UNSUBACK: checks its length and packet identifier.
 * @param self The client.
 * @return NULL, or ERR_MQTT_PROTOCOL for a bad length or a zero packet identifier.
 */
static err_h handle_unsuback(sys_mqtt_client_t *self)
{
    if (self->rx_total_len != SYS_MQTT_UNSUBACK_LEN) {
        return ERR_NEW(ERR_MQTT_PROTOCOL, .packet_type = (uint8_t)SYS_MQTT_PKT_UNSUBACK);
    }

    uint16_t msg_id = (uint16_t)(((uint16_t)self->rx_buffer[2] << 8u) | self->rx_buffer[3]);
    if (msg_id == 0u) {
        return ERR_NEW(ERR_MQTT_PROTOCOL, .packet_type = (uint8_t)SYS_MQTT_PKT_UNSUBACK);
    }
    return NULL;
}

MUST_USE err_h sys_mqtt_client_dispatch_packet(sys_mqtt_client_t *self)
{
    sys_mqtt_packet_type_t pkt_type = SYS_MQTT_PKT_CONNECT;
    err_h err = sys_mqtt_codec_get_packet_type(self->rx_buffer, self->rx_total_len, &pkt_type);
    if (err != NULL) {
        return err;
    }

    switch (pkt_type) {
    case SYS_MQTT_PKT_CONNACK:
        return handle_connack(self);
    case SYS_MQTT_PKT_PUBLISH:
        return handle_publish(self);
    case SYS_MQTT_PKT_SUBACK:
        return handle_suback(self);
    case SYS_MQTT_PKT_PUBACK:
        return handle_puback(self);
    case SYS_MQTT_PKT_UNSUBACK:
        return handle_unsuback(self);
    case SYS_MQTT_PKT_PINGRESP:
        self->ping_outstanding = false;
        return NULL;
    default:
        return ERR_NEW(ERR_MQTT_PROTOCOL, .packet_type = (uint8_t)pkt_type);
    }
}

/**
 * @brief Takes one byte of the Remaining Length field. When the field is complete, a frame with no payload is dispatched
 * at once, and a frame with a payload is read into rx_buffer. A frame longer than rx_buffer is reported and skipped; a
 * malformed field resets the decoder.
 * @param self The client.
 * @param byte The next byte of the field.
 * @return NULL, or a protocol error (the decoder is reset then).
 */
static err_h parser_handle_length(sys_mqtt_client_t *self, uint8_t byte)
{
    if (self->rx_consumed_len == SYS_MQTT_RL_MAX_BYTES && (byte & SYS_MQTT_RL_CONT_BIT) != 0u) {
        uint8_t pkt_type = self->rx_buffer[0];
        parser_reset(self);
        return ERR_NEW(ERR_MQTT_PROTOCOL, .packet_type = pkt_type);
    }

    self->rx_buffer[self->rx_consumed_len] = byte;
    self->rx_consumed_len++;
    if ((byte & SYS_MQTT_RL_CONT_BIT) != 0u) {
        return NULL;
    }

    size_t rem_len = 0u;
    size_t consumed = 0u;
    err_h err = sys_mqtt_codec_decode_remaining_length(
        &self->rx_buffer[1], self->rx_consumed_len - 1u, &rem_len, &consumed);
    if (err != NULL) {
        parser_reset(self);
        return err;
    }

    /* A packet longer than rx_buffer: reported and its bytes skipped; the session goes on. */
    if (rem_len > SYS_MQTT_CLIENT_BUFFER_SIZE - self->rx_consumed_len) {
        err_report(ERR_NEW(ERR_MQTT_RX_TOO_LONG, .len = (uint32_t)(self->rx_consumed_len + rem_len),
                           .max_len = SYS_MQTT_CLIENT_BUFFER_SIZE));
        parser_reset(self);
        self->rx_remaining_len = rem_len;
        self->parser_state = SYS_MQTT_PARSER_SKIP;
        return NULL;
    }

    self->rx_remaining_len = rem_len;
    self->rx_total_len = self->rx_consumed_len + rem_len;
    if (rem_len == 0u) {
        err = sys_mqtt_client_dispatch_packet(self);
        parser_reset(self);
        return err;
    }

    self->parser_state = SYS_MQTT_PARSER_READ_PAYLOAD;
    return NULL;
}

/**
 * @brief Feeds one byte to the stream decoder: the type byte, a Remaining Length byte, or a payload byte.
 * @param self The client.
 * @param byte The byte.
 * @return NULL, or the error of the length decoding or of the dispatched frame.
 */
static err_h parser_step(sys_mqtt_client_t *self, uint8_t byte)
{
    if (self->parser_state == SYS_MQTT_PARSER_READ_TYPE) {
        self->rx_buffer[0] = byte;
        self->rx_consumed_len = 1u;
        self->rx_total_len = 0u;
        self->rx_remaining_len = 0u;
        self->parser_state = SYS_MQTT_PARSER_READ_LENGTH;
        return NULL;
    }

    if (self->parser_state == SYS_MQTT_PARSER_READ_LENGTH) {
        return parser_handle_length(self, byte);
    }

    self->rx_buffer[self->rx_consumed_len] = byte;
    self->rx_consumed_len++;
    if (self->rx_consumed_len == self->rx_total_len) {
        err_h err = sys_mqtt_client_dispatch_packet(self);
        parser_reset(self);
        return err;
    }
    return NULL;
}

err_h sys_mqtt_client_parser_feed(sys_mqtt_client_t *self, const uint8_t *data, size_t len)
{
    size_t i = 0u;
    while (i < len) {
        if (self->parser_state == SYS_MQTT_PARSER_SKIP) {
            size_t skip = (len - i < self->rx_remaining_len) ? len - i : self->rx_remaining_len;
            self->rx_remaining_len -= skip;
            i += skip;
            if (self->rx_remaining_len == 0u) {
                parser_reset(self);
            }
            continue;
        }
        err_h err = parser_step(self, data[i]);
        if (err != NULL) {
            return err;
        }
        i++;
    }
    return NULL;
}

/**
 * @brief The time limits of the peer. A CONNACK has CONFIG_SYS_MQTT_CONNECT_TIMEOUT_MS. After it, when nothing was sent or
 * nothing came for the keep-alive interval, a PINGREQ goes out (a board that only publishes hears nothing, and its sends
 * alone do not show a dead link), and its PINGRESP has that long. A keep-alive of 0 sends none.
 * @param self The client.
 * @return NULL, ERR_MQTT_TIMEOUT when the peer did not answer in time, or the error of the PINGREQ.
 */
static err_h handle_keepalive(sys_mqtt_client_t *self)
{
    const bool connecting = self->state == SYS_MQTT_STATE_CONNECTING;
    const uint32_t limit_ms = connecting ? (uint32_t)CONFIG_SYS_MQTT_CONNECT_TIMEOUT_MS : self->keepalive_sec * 1000u;
    if (limit_ms == 0u) {
        return NULL;
    }

    uint32_t now_ms = (uint32_t)board_time_uptime_ms();
    if (connecting || self->ping_outstanding) {
        if (now_ms - self->asked_ms < limit_ms) {
            return NULL;
        }
        self->state = SYS_MQTT_STATE_ERROR;
        return ERR_NEW(ERR_MQTT_TIMEOUT, .timeout_ms = limit_ms);
    }

    if (now_ms - self->last_activity_time_ms < limit_ms && now_ms - self->heard_ms < limit_ms) {
        return NULL;
    }
    return send_pingreq(self, now_ms);
}

err_h sys_mqtt_client_yield(sys_mqtt_client_t *self)
{
    if (self->state != SYS_MQTT_STATE_CONNECTED && self->state != SYS_MQTT_STATE_CONNECTING) {
        return ERR_NEW(ERR_MQTT_NOT_CONNECTED);
    }

    err_h err = handle_keepalive(self);
    if (err != NULL) {
        return err;
    }

    uint8_t chunk[SYS_MQTT_CLIENT_BUFFER_SIZE];
    int received = self->transport_ops->receive(self->transport_ctx, chunk, sizeof(chunk));
    if (received < 0) {
        self->state = SYS_MQTT_STATE_ERROR;
        return ERR_NEW(ERR_MQTT_TRANSPORT, .code = (int32_t)received);
    }
    if (received == 0) {
        return NULL;
    }

    self->heard_ms = (uint32_t)board_time_uptime_ms();
    return sys_mqtt_client_parser_feed(self, chunk, (size_t)received);
}
