/**
 * @file fake_broker.h
 * @brief An MQTT broker behind lwIP's sockets (sys_tcp's lwip/ headers), for the tests of the link: it accepts every
 *        connection, answers CONNECT and SUBSCRIBE, and keeps the messages the board publishes, in order.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

/** @brief What the broker holds at most: messages, the bytes of each. Past them a send fails the test. */
#define FAKE_BROKER_MSGS  32
#define FAKE_BROKER_BYTES 512

/** @brief One message the board published. */
typedef struct {
  char topic[64];
  uint8_t data[FAKE_BROKER_BYTES];
  uint32_t len;
} fake_broker_msg_t;

typedef struct {
  char client_id[32];         /**< The client ID of the last CONNECT */
  bool refuses;               /**< A send of the board fails, as when the connection is reset */
  void (*on_publish)(void);   /**< Called once, on the link's worker, when the next message has come; NULL: none */
  fake_broker_msg_t msgs[FAKE_BROKER_MSGS];
  uint32_t count;
  uint8_t answer[16];         /**< What the board has not read yet */
  uint32_t answer_len;
  bool unreachable;           /**< A connection to it fails */
  uint32_t tries;             /**< The connections tried, failed ones too */
  void (*on_try)(void);       /**< Called once, on the link's worker, during the next try; NULL: none */
} fake_broker_t;

extern fake_broker_t g_broker;
