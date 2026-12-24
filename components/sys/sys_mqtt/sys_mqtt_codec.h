/**
 * @file sys_mqtt_codec.h
 * @brief Interface of the MQTT 3.1.1 frame encoder and decoder. Pointers are not checked: every buffer and every
 * output is required, unless its text says that it may be NULL.
 */
#ifndef SYS_MQTT_CODEC_H
#define SYS_MQTT_CODEC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "sys_mqtt_errors.h"

/**
 * @brief MQTT 3.1.1 control packet types supported by the codec.
 */
typedef enum sys_mqtt_packet_type {
    SYS_MQTT_PKT_CONNECT = 0x10,     /**< CONNECT packet. */
    SYS_MQTT_PKT_CONNACK = 0x20,     /**< CONNACK packet. */
    SYS_MQTT_PKT_PUBLISH = 0x30,     /**< PUBLISH packet. */
    SYS_MQTT_PKT_PUBACK = 0x40,      /**< PUBACK packet. */
    SYS_MQTT_PKT_SUBSCRIBE = 0x82,   /**< SUBSCRIBE packet. */
    SYS_MQTT_PKT_SUBACK = 0x90,      /**< SUBACK packet. */
    SYS_MQTT_PKT_UNSUBSCRIBE = 0xA2, /**< UNSUBSCRIBE packet. */
    SYS_MQTT_PKT_UNSUBACK = 0xB0,    /**< UNSUBACK packet. */
    SYS_MQTT_PKT_PINGREQ = 0xC0,     /**< PINGREQ packet. */
    SYS_MQTT_PKT_PINGRESP = 0xD0,    /**< PINGRESP packet. */
    SYS_MQTT_PKT_DISCONNECT = 0xE0   /**< DISCONNECT packet. */
} sys_mqtt_packet_type_t;

/**
 * @brief Quality of Service (QoS) levels in MQTT 3.1.1.
 */
typedef enum sys_mqtt_qos {
    SYS_MQTT_QOS_0 = 0, /**< At most once (no acknowledgement). */
    SYS_MQTT_QOS_1 = 1, /**< At least once (PUBACK acknowledgement). */
    SYS_MQTT_QOS_2 = 2  /**< Exactly once. */
} sys_mqtt_qos_t;

/**
 * @brief Encodes a Remaining Length value in MQTT variable-length format (1-4 bytes).
 * @param[out] buf         Output buffer for the encoded bytes.
 * @param      buf_sz      Maximum number of bytes to write into @p buf.
 * @param      length      Length to encode (0..268435455).
 * @param[out] out_written Number of bytes written.
 * @return NULL on success, ERR_MQTT_PROTOCOL when @p length > 268435455,
 *         ERR_MQTT_BUFFER_FULL when @p buf_sz is too small.
 */
err_h sys_mqtt_codec_encode_remaining_length(uint8_t *buf, size_t buf_sz, size_t length,
                                             size_t *out_written);

/**
 * @brief Decodes a Remaining Length value from an MQTT byte stream (1-4 bytes).
 * @param[in]  buf      Input buffer holding the encoded value.
 * @param      len      Length of @p buf in bytes.
 * @param[out] out_len  Decoded length.
 * @param[out] consumed Number of length bytes read.
 * @return NULL on success, ERR_MQTT_PROTOCOL when the field is incomplete, non-canonical or exceeds 4 bytes.
 */
err_h sys_mqtt_codec_decode_remaining_length(const uint8_t *buf, size_t len, size_t *out_len,
                                             size_t *consumed);

/**
 * @brief Builds an MQTT CONNECT packet into the output buffer.
 * @param[out] buf           Output buffer for the formatted packet.
 * @param      buf_sz        Size of @p buf in bytes.
 * @param[in]  client_id     Client identifier (NUL-terminated; empty allowed with clean_session).
 * @param[in]  username      User name (NULL or empty: no authentication).
 * @param[in]  password      Password (NULL or empty: no password; sent only with a user name).
 * @param      keepalive_s   Keep-alive interval in seconds.
 * @param      clean_session Clean Session flag.
 * @param[out] out_len       Length of the written packet in bytes.
 * @return NULL on success, ERR_MQTT_BAD_ARG for invalid arguments,
 *         ERR_MQTT_BUFFER_FULL when @p buf_sz is too small.
 */
err_h sys_mqtt_codec_build_connect(uint8_t *buf, size_t buf_sz, const char *client_id, const char *username,
                                   const char *password, uint16_t keepalive_s, bool clean_session,
                                   size_t *out_len);

/**
 * @brief Builds an MQTT PUBLISH packet into the output buffer.
 * @param[out] buf         Output buffer for the formatted packet.
 * @param      buf_sz      Size of @p buf in bytes.
 * @param[in]  topic       Topic name (non-empty, NUL-terminated).
 * @param[in]  payload     Payload pointer (may be NULL only when @p payload_len == 0).
 * @param      payload_len Payload length in bytes.
 * @param      qos         QoS level (0, 1 or 2).
 * @param      retain      RETAIN flag.
 * @param      msg_id      Packet identifier (used and required non-zero for @p qos > 0).
 * @param[out] out_len     Length of the written packet in bytes.
 * @return NULL on success, ERR_MQTT_BAD_ARG for invalid arguments,
 *         ERR_MQTT_BUFFER_FULL when @p buf_sz is too small.
 */
err_h sys_mqtt_codec_build_publish(uint8_t *buf, size_t buf_sz, const char *topic,
                                   const uint8_t *payload, size_t payload_len, sys_mqtt_qos_t qos,
                                   bool retain, uint16_t msg_id, size_t *out_len);

/**
 * @brief Builds an MQTT SUBSCRIBE packet into the output buffer.
 * @param[out] buf     Output buffer for the formatted packet.
 * @param      buf_sz  Size of @p buf in bytes.
 * @param[in]  topic   Topic filter (non-empty, NUL-terminated).
 * @param      qos     Requested QoS level (0, 1 or 2).
 * @param      msg_id  Non-zero packet identifier.
 * @param[out] out_len Length of the written packet in bytes.
 * @return NULL on success, ERR_MQTT_BAD_ARG for invalid arguments,
 *         ERR_MQTT_BUFFER_FULL when @p buf_sz is too small.
 */
err_h sys_mqtt_codec_build_subscribe(uint8_t *buf, size_t buf_sz, const char *topic,
                                     sys_mqtt_qos_t qos, uint16_t msg_id, size_t *out_len);

/**
 * @brief Builds an MQTT UNSUBSCRIBE packet into the output buffer.
 * @param[out] buf     Output buffer for the formatted packet.
 * @param      buf_sz  Size of @p buf in bytes.
 * @param[in]  topic   Topic filter (non-empty, NUL-terminated).
 * @param      msg_id  Non-zero packet identifier.
 * @param[out] out_len Length of the written packet in bytes.
 * @return NULL on success, ERR_MQTT_BAD_ARG for invalid arguments,
 *         ERR_MQTT_BUFFER_FULL when @p buf_sz is too small.
 */
err_h sys_mqtt_codec_build_unsubscribe(uint8_t *buf, size_t buf_sz, const char *topic,
                                       uint16_t msg_id, size_t *out_len);

/**
 * @brief Builds an MQTT PINGREQ packet into the output buffer.
 * @param[out] buf     Output buffer for the formatted packet.
 * @param      buf_sz  Size of @p buf in bytes.
 * @param[out] out_len Length of the written packet in bytes.
 * @return NULL on success, ERR_MQTT_BUFFER_FULL when @p buf_sz is too small.
 */
err_h sys_mqtt_codec_build_pingreq(uint8_t *buf, size_t buf_sz, size_t *out_len);

/**
 * @brief Builds an MQTT DISCONNECT packet into the output buffer.
 * @param[out] buf     Output buffer for the formatted packet.
 * @param      buf_sz  Size of @p buf in bytes.
 * @param[out] out_len Length of the written packet in bytes.
 * @return NULL on success, ERR_MQTT_BUFFER_FULL when @p buf_sz is too small.
 */
err_h sys_mqtt_codec_build_disconnect(uint8_t *buf, size_t buf_sz, size_t *out_len);

/**
 * @brief Builds an MQTT PUBACK packet into the output buffer.
 * @param[out] buf     Output buffer for the formatted packet.
 * @param      buf_sz  Size of @p buf in bytes.
 * @param      msg_id  Non-zero packet identifier.
 * @param[out] out_len Length of the written packet in bytes.
 * @return NULL on success, ERR_MQTT_BAD_ARG for invalid arguments,
 *         ERR_MQTT_BUFFER_FULL when @p buf_sz is too small.
 */
err_h sys_mqtt_codec_build_puback(uint8_t *buf, size_t buf_sz, uint16_t msg_id, size_t *out_len);

/**
 * @brief Identifies the MQTT control packet type from the first byte of the fixed header.
 * @param[in]  buf      Packet buffer.
 * @param      len      Length of @p buf in bytes (must be > 0).
 * @param[out] out_type Detected packet type.
 * @return NULL on success, ERR_MQTT_BAD_ARG for invalid arguments,
 *         ERR_MQTT_PROTOCOL for a forbidden or unsupported packet type.
 */
err_h sys_mqtt_codec_get_packet_type(const uint8_t *buf, size_t len,
                                     sys_mqtt_packet_type_t *out_type);

/**
 * @brief Decodes a received MQTT CONNACK packet.
 * @param[in]  buf                 Buffer holding the complete CONNACK packet.
 * @param      len                 Length of @p buf in bytes.
 * @param[out] out_return_code     CONNACK return code.
 * @param[out] out_session_present Session Present flag.
 * @return NULL on success, ERR_MQTT_PROTOCOL for mismatched length, type or packet structure.
 */
err_h sys_mqtt_codec_parse_connack(const uint8_t *buf, size_t len, uint8_t *out_return_code,
                                   bool *out_session_present);

/**
 * @brief Decodes a received MQTT PUBLISH packet without copying data.
 * @param[in]  buf             Buffer holding the complete PUBLISH packet.
 * @param      len             Length of @p buf in bytes.
 * @param[out] out_topic       Pointer to the start of the topic in @p buf.
 * @param[out] out_topic_len   Topic length in bytes.
 * @param[out] out_payload     Pointer to the payload in @p buf (NULL when @p out_payload_len == 0).
 * @param[out] out_payload_len Payload length in bytes.
 * @param[out] out_qos         Packet QoS level.
 * @param[out] out_msg_id      Packet identifier (0 for QoS 0).
 * @return NULL on success, ERR_MQTT_PROTOCOL for mismatched length, type or packet structure.
 */
err_h sys_mqtt_codec_parse_publish(const uint8_t *buf, size_t len, const char **out_topic,
                                   size_t *out_topic_len, const uint8_t **out_payload,
                                   size_t *out_payload_len, sys_mqtt_qos_t *out_qos,
                                   uint16_t *out_msg_id);

/**
 * @brief Decodes a received MQTT SUBACK packet (single return code).
 * @param[in]  buf             Buffer holding the complete SUBACK packet.
 * @param      len             Length of @p buf in bytes.
 * @param[out] out_msg_id      Packet identifier.
 * @param[out] out_return_code SUBACK return code (0x00, 0x01, 0x02 or 0x80).
 * @return NULL on success, ERR_MQTT_PROTOCOL for mismatched length, type or packet structure.
 */
err_h sys_mqtt_codec_parse_suback(const uint8_t *buf, size_t len, uint16_t *out_msg_id,
                                  uint8_t *out_return_code);

/**
 * @brief Decodes a received MQTT PUBACK packet.
 * @param[in]  buf        Buffer holding the complete PUBACK packet.
 * @param      len        Length of @p buf in bytes.
 * @param[out] out_msg_id Packet identifier.
 * @return NULL on success, ERR_MQTT_PROTOCOL for mismatched length, type or packet structure.
 */
err_h sys_mqtt_codec_parse_puback(const uint8_t *buf, size_t len, uint16_t *out_msg_id);

#endif /* SYS_MQTT_CODEC_H */
