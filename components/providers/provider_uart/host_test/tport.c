/**
 * @file tport.c
 * @brief The test's UART port (tport.h).
 */
#include "tport.h"

SYS_DEVICE_TYPE_DECLARE(TPORT, TPORT_TYPE_ID)

typedef struct {
  uint8_t mode;
  sys_uart_rx_hook_t hook;
  sys_device_res_t res;
} tport_t;

#define SYS_DEVICE_CTX tport_t

sys_uart_rx_hook_t g_tport_hook;

OP_DECLARE_READ(CONTRACT_UART, OP_INFO) {
  const sys_uart_info_t info = {.mode = c->mode, .baud = 115200, .stop_bits = 1};
  return cmd_reply(out, &info, sizeof(info));
}

OP_DECLARE_WRITE(CONTRACT_UART, OP_RX_HOOK) {
  if (args->cb != NULL || args->ctx == c->hook.ctx) {
    c->hook = args->cb != NULL ? *args : (sys_uart_rx_hook_t){0};
    g_tport_hook = c->hook;
  }
  return NULL;
}

/** @brief The port's resource: tells the reader that the port is gone, as the contract says. */
static err_h port_release(void* arg) {
  tport_t* c = arg;
  if (c->hook.cb != NULL) {
    c->hook.cb(c->hook.ctx, NULL, 0);
  }
  g_tport_hook = (sys_uart_rx_hook_t){0};
  return NULL;
}

static err_h create(uint8_t id, tport_t* c, const tport_cfg_t* cfg) {
  c->mode = cfg->mode;
  return sys_device_res_add(id, &c->res, port_release, c);
}

static err_h hook(tport_t* c) {
  (void)c;
  return NULL;
}

static const sys_device_op_t k_ops[] = {
    OP_ENTRY_R(CONTRACT_UART, OP_INFO),
    OP_ENTRY_W(CONTRACT_UART, OP_RX_HOOK),
};

SYS_DEVICE_TYPE_DEFINE(TPORT, tport_cfg_t, create, hook, hook, k_ops)
