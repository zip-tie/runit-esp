/**
 * @file fake_ble_stack.c
 * @brief The fake of sys_ble_stack.c, the client's side of NimBLE, for sys_ble host tests (fake_ble_stack.h).
 */
#include <stdlib.h>
#include <string.h>

#include "fake_ble_stack.h"
#include "host/ble_hs.h"
#include "sys_ble_internal.h"

fake_ble_t g_fble = {.next_handle = 100};

void fake_ble_reset(void) {
  const uint16_t next = g_fble.next_handle ? g_fble.next_handle : 100;
  memset(&g_fble, 0, sizeof g_fble);
  g_fble.next_handle = next;
}

err_h sys_ble_stack_init(uint16_t adv_service) {
  (void)adv_service;
  g_fble.init_calls++;
  return NULL;
}

err_h sys_ble_stack_add_boot(struct ble_gatt_svc_def* svcs) {
  (void)svcs;
  g_fble.add_boot_calls++;
  return NULL;
}

err_h sys_ble_stack_run(void) {
  g_fble.run_calls++;
  return NULL;
}

err_h sys_ble_compile(struct ble_gatt_svc_def* def, ble_svc_t* s) {
  def[0].uuid = s->uuid;
  for (ble_char_t* c = s->chars; c != NULL; c = c->next) {
    if (!c->removing && c->val_handle == 0) {
      c->val_handle = g_fble.next_handle++;
    }
  }
  return NULL;
}

void sys_ble_free_defs(struct ble_gatt_svc_def* svcs) {
  free(svcs);
}

err_h sys_ble_stack_add(uint16_t uuid, struct ble_gatt_svc_def* svcs) {
  (void)svcs;
  g_fble.add_calls++;
  void (*on_add)(void) = g_fble.on_add;
  g_fble.on_add = NULL;
  if (on_add != NULL) {
    on_add();
  }
  ERR_CHECK(uuid != g_fble.add_refused, ERR_BLE_GATT, .uuid = uuid, .rc = BLE_HS_ENOMEM);
  return NULL;
}

err_h sys_ble_stack_delete(uint16_t uuid) {
  g_fble.delete_calls++;
  ERR_CHECK(uuid != g_fble.delete_refused, ERR_BLE_GATT, .uuid = uuid, .rc = BLE_HS_ENOMEM);
  return NULL;
}

int sys_ble_stack_notify(uint16_t conn, uint16_t val_handle, const uint8_t* data, uint32_t len, bool indicate) {
  (void)conn, (void)val_handle;
  if (g_fble.notify_nomem_once > 0) {
    g_fble.notify_nomem_once--;
    return BLE_HS_ENOMEM;
  }
  if (g_fble.notify_calls < 16) {
    const uint32_t copy = len < sizeof g_fble.notify_pkts[0] ? len : sizeof g_fble.notify_pkts[0];
    memcpy(g_fble.notify_pkts[g_fble.notify_calls], data, copy);
    g_fble.notify_lens[g_fble.notify_calls] = len;
    g_fble.notify_ind[g_fble.notify_calls] = indicate;
  }
  g_fble.notify_calls++;
  if (g_fble.on_notify != NULL) {
    g_fble.on_notify();
  }
  return g_fble.notify_rc;
}

int sys_ble_stack_terminate(uint16_t conn) {
  g_fble.terminated = conn;
  g_fble.terminate_calls++;
  return 0;
}

void sys_ble_stack_hide(void) {
  g_fble.hide_calls++;
}
