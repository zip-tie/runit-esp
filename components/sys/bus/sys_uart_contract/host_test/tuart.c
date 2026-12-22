/**
 * @file tuart.c
 * @brief Minimal UART port test driver implementing CONTRACT_UART OP_SUBSCRIBE for sys_uart_contract tests.
 */
#include "sys_uart_contract.h"

SYS_DEVICE_TYPE_DECLARE(TUART, 0x7F71)

typedef struct {
  uint8_t id;
} tuart_t;

#define SYS_DEVICE_CTX tuart_t

uint32_t tuart_sub_calls;
uint16_t tuart_sub_ops[8];
bool tuart_sub_fail;

OP_DECLARE_WRITE(CONTRACT_UART, OP_SUBSCRIBE) {
  (void)c;
  if (tuart_sub_calls < 8) {
    tuart_sub_ops[tuart_sub_calls] = args->op;
  }
  tuart_sub_calls++;
  if (tuart_sub_fail && args->op != 0) {
    return ERR_NEW(ERR_UART_IN_USE, .port = sys_device_self(), .owner = 9);
  }
  return NULL;
}

static err_h create(uint8_t id, tuart_t* c, const cmd_none_t* cfg) {
  (void)cfg;
  c->id = id;
  return NULL;
}

static err_h hook(tuart_t* c) {
  (void)c;
  return NULL;
}

static const sys_device_op_t k_ops[] = {
    OP_ENTRY_W(CONTRACT_UART, OP_SUBSCRIBE),
};

SYS_DEVICE_TYPE_DEFINE(TUART, cmd_none_t, create, hook, hook, k_ops)
