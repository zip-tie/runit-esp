/**
 * @file provider_mqtt.c
 * @brief The MQTT provider (provider_mqtt.md): a channel of sys_mqtt_link, a pair of topics, as a provider. What the
 * port takes is published on one, what comes in on the other goes out of the port; up while the link is online.
 */

#include <stdbool.h>
#include <string.h>

#include "board_id.h"
#include "cmd.h"
#include "errors.h"
#include "kconfig/provider_mqtt.h"
#include "provider_mqtt.h"
#include "sys_data_provider_driver.h"
#include "sys_mqtt_link.h"

_Static_assert(PROVIDER_MQTT_TOPIC_MAX == SYS_MQTT_LINK_TOPIC_MAX, "provider_mqtt topic = sys_mqtt_link's");

/** @brief The provider: its base, its RX flags, and whether its two topics are the same (the broker echoes back). */
typedef struct {
  sys_data_provider_t base;
  cmd_send_flag_e rx_flags;  /**< The flags of what comes in, out of the port */
  bool echo;                 /**< One topic both ways: the broker sends back what the board publishes */
} provider_mqtt_t;

/**
 * @brief The channel's reader, on the link's worker: a message out of the port with the cfg's flags. NULL data is the
 * link's state (up when `len` is not 0). On one topic both ways a framed provider drops the board's own frames (the
 * header's src): the broker's echo.
 * @param ctx  The provider (provider_mqtt_t*)
 * @param data The message, or NULL for a link state change
 * @param len  Its size; for a link state change, nonzero when up
 */
static void on_mqtt_rx(void* ctx, const uint8_t* data, uint32_t len) {
  provider_mqtt_t* me = ctx;
  if (data == NULL) {
    sys_data_provider_set_up(&me->base, len != 0u);
    return;
  }
  if (__atomic_load_n(&me->echo, __ATOMIC_RELAXED) &&
      (__atomic_load_n(&me->base.state, __ATOMIC_RELAXED) & SYS_DATA_PROVIDER_STATE_FRAMED) != 0u && len >= CMD_HEAD) {
    cmd_hdr_t hdr;
    memcpy(&hdr, data, CMD_HEAD);
    if (hdr.src == board_id()) {
      return;
    }
  }
  data_matrix_send(&me->base.port, me->rx_flags, (cmd_in_t){data, len}, (cmd_in_t){0});
}

/**
 * @brief The port's input: the packet queued on the channel with its flags (NOWAIT: no room, dropped at once; else it
 * waits for room up to CONFIG_PROVIDER_MQTT_SEND_WAIT_MS). What the link does not take is lost.
 * @param self  The port
 * @param from  The sender's port ID (not used)
 * @param flags CMD_SEND_* of the packet
 * @param head  The packet, or its first part
 * @param body  The rest of a packet in two parts
 */
static void mqtt_in(data_matrix_port_t* self, data_matrix_port_id_t from, cmd_send_flag_e flags, cmd_in_t head,
                    cmd_in_t body) {
  (void)from;
  const provider_mqtt_t* me = SYS_DATA_PROVIDER_OF(self, provider_mqtt_t);
  err_free(sys_mqtt_link_send((uint8_t)me->base.port.id, head, body, flags, CONFIG_PROVIDER_MQTT_SEND_WAIT_MS));
}

/**
 * @brief Whether the topic's NUL comes within its bytes.
 * @param t The topic
 * @return true when the topic is NUL-ended
 */
static bool topic_ended(const provider_mqtt_topic_t* t) {
  return memchr(t->topic, '\0', sizeof(t->topic)) != NULL;
}

/**
 * @brief Creates the provider: checks the cfg, sets the echo flag when both topics are the same, sets FRAMED when the cfg
 * asks for it, opens the channel on the two topics, and sets UP when the link is online.
 * @param p      The provider (provider_mqtt_t*)
 * @param cfg_in The CREATE cfg (provider_mqtt_cfg_t)
 * @return NULL, ERR_MQTT_BAD_ARG for unknown flags, ERR_MQTT_TOPIC_TOO_LONG for a topic with no NUL, or the link's error
 */
static err_h mqtt_create(sys_data_provider_t* p, const void* cfg_in) {
  provider_mqtt_t* me = (provider_mqtt_t*)p;
  const provider_mqtt_cfg_t* cfg = cfg_in;
  ERR_CHECK((cfg->flags & (uint8_t)~PROVIDER_MQTT_FRAMED) == 0u, ERR_MQTT_BAD_ARG);
  ERR_CHECK(topic_ended(&cfg->pub_topic) && topic_ended(&cfg->sub_topic), ERR_MQTT_TOPIC_TOO_LONG,
            .len = (uint16_t)PROVIDER_MQTT_TOPIC_MAX, .max_len = (uint16_t)(PROVIDER_MQTT_TOPIC_MAX - 1u));
  me->rx_flags = cfg->rx_flags;
  me->echo = strcmp(cfg->pub_topic.topic, cfg->sub_topic.topic) == 0;
  // FRAMED is set before the channel opens: once it is open, the link's worker may set STATE_UP.
  if ((cfg->flags & PROVIDER_MQTT_FRAMED) != 0u) {
    (void)__atomic_fetch_or(&p->state, (uint8_t)SYS_DATA_PROVIDER_STATE_FRAMED, __ATOMIC_RELAXED);
  }
  ERR_TRY(sys_mqtt_link_open((uint8_t)p->port.id, cfg->pub_topic.topic, cfg->sub_topic.topic, on_mqtt_rx, me));
  if (sys_mqtt_link_is_online()) {
    (void)__atomic_fetch_or(&p->state, (uint8_t)SYS_DATA_PROVIDER_STATE_UP, __ATOMIC_RELAXED);
  }
  return NULL;
}

/**
 * @brief Closes the channel.
 * @param p The provider
 */
static void mqtt_remove(sys_data_provider_t* p) {
  sys_mqtt_link_close((uint8_t)p->port.id);
}

/* ----------------------------------------------------------------------------
 * Own ops: the topics, read and set while the provider runs
 * ------------------------------------------------------------------------- */

/**
 * @brief Answers with one of the topics as a provider_mqtt_topic_t.
 * @param p   The provider
 * @param pub true for the publish topic, false for the subscribe topic
 * @param out The answer
 * @return cmd_reply's result, or the link's error
 */
static err_h topic_read(const sys_data_provider_t* p, bool pub, cmd_out_t* out) {
  provider_mqtt_topic_t res;
  memset(&res, 0, sizeof(res));
  ERR_TRY(sys_mqtt_link_get_topic((uint8_t)p->port.id, pub, res.topic, sizeof(res.topic)));
  return cmd_reply(out, &res, sizeof(res));
}

/**
 * @brief Sets one of the topics while the provider runs, and refreshes the echo flag (both topics the same).
 * @param me  The provider
 * @param pub true for the publish topic, false for the subscribe topic
 * @param in  The new topic (provider_mqtt_topic_t)
 * @return NULL, or ERR_CMD_BAD_LEN, ERR_MQTT_TOPIC_TOO_LONG, or the link's error
 */
static err_h topic_write(provider_mqtt_t* me, bool pub, cmd_in_t in) {
  ERR_CHECK(in.len == sizeof(provider_mqtt_topic_t) && in.data != NULL, ERR_CMD_BAD_LEN, .got = (uint16_t)in.len,
            .need = (uint16_t)sizeof(provider_mqtt_topic_t));
  const provider_mqtt_topic_t* args = (const provider_mqtt_topic_t*)in.data;
  ERR_CHECK(topic_ended(args), ERR_MQTT_TOPIC_TOO_LONG,
            .len = (uint16_t)PROVIDER_MQTT_TOPIC_MAX, .max_len = (uint16_t)(PROVIDER_MQTT_TOPIC_MAX - 1u));
  const uint8_t id = (uint8_t)me->base.port.id;
  ERR_TRY(sys_mqtt_link_set_topic(id, pub, args->topic));
  char other[PROVIDER_MQTT_TOPIC_MAX];
  ERR_TRY(sys_mqtt_link_get_topic(id, !pub, other, sizeof(other)));
  __atomic_store_n(&me->echo, strcmp(args->topic, other) == 0, __ATOMIC_RELAXED);
  return NULL;
}

/**
 * @brief Own op read: the publish topic.
 * @param ctx The provider (sys_data_provider_t*)
 * @param in  Not used
 * @param out The answer: the topic
 * @return NULL, or the read's error
 */
static err_h op_pub_topic_read(void* ctx, cmd_in_t in, cmd_out_t* out) {
  (void)in;
  return topic_read(ctx, true, out);
}

/**
 * @brief Own op write: the publish topic.
 * @param ctx The provider (provider_mqtt_t*)
 * @param in  The new topic (provider_mqtt_topic_t)
 * @param out Not used
 * @return NULL, or the write's error
 */
static err_h op_pub_topic_write(void* ctx, cmd_in_t in, cmd_out_t* out) {
  (void)out;
  return topic_write(ctx, true, in);
}

/**
 * @brief Own op read: the subscribe topic.
 * @param ctx The provider (sys_data_provider_t*)
 * @param in  Not used
 * @param out The answer: the topic
 * @return NULL, or the read's error
 */
static err_h op_sub_topic_read(void* ctx, cmd_in_t in, cmd_out_t* out) {
  (void)in;
  return topic_read(ctx, false, out);
}

/**
 * @brief Own op write: the subscribe topic.
 * @param ctx The provider (provider_mqtt_t*)
 * @param in  The new topic (provider_mqtt_topic_t)
 * @param out Not used
 * @return NULL, or the write's error
 */
static err_h op_sub_topic_write(void* ctx, cmd_in_t in, cmd_out_t* out) {
  (void)out;
  return topic_write(ctx, false, in);
}

/** @brief The provider's own ops: the publish and subscribe topics, each read and written. */
static const sys_data_provider_op_t k_ops[] = {
    {.op = PROVIDER_MQTT_OP_PUB_TOPIC, .read = op_pub_topic_read, .write = op_pub_topic_write},
    {.op = PROVIDER_MQTT_OP_SUB_TOPIC, .read = op_sub_topic_read, .write = op_sub_topic_write},
};

SYS_DATA_PROVIDER_TYPE_DEFINE(SYS_DATA_PROVIDER_TYPE_MQTT, provider_mqtt_cfg_t, provider_mqtt_t, mqtt_create,
                              mqtt_remove, mqtt_in, k_ops, ARRAY_LEN(k_ops))
