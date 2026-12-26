#include "vm_blocks.h"

#include "sys_ble_channel.h"
#include "vm_message.h"

/*
 *  VM_BLK_BLE_SEND -- Sends VALUE to the client on a Bluetooth channel (provider ID created in Project, Bluetooth) as one
 *  notification, via sys_ble_channel_send. The block is a SEND of vm_message.h.
 *
 *  Never blocks the VM task. When nobody listens (ERR_BLE_NO_CLIENT) or the queue is full (ERR_BLE_TX_FULL), ENO stays
 *  false without faulting the program. A message over the MTU agreed with the client is an error of the block: it is
 *  never cut.
 */

static err_h ble_send(uint8_t channel, const uint8_t* data, uint32_t len, bool* sent) {
  err_h err = sys_ble_channel_send(channel, (cmd_in_t){.data = data, .len = len});
  *sent = err == NULL;
  (void)(err_drop(&err, ERR_BLE_NO_CLIENT) || err_drop(&err, ERR_BLE_TX_FULL));  // it can't go now: not sent, no error
  return err;
}

static VM_HOT void vm_blk_ble_send(vm_block_h b) {
  vm_message_send(b, ble_send);
}

// Bluetooth send
VM_BLOCK_TYPE_DEFINE(VM_BLK_BLE_SEND, 25, .run = vm_blk_ble_send, .check = vm_message_send_verify, .max_in = 1,
                     .required_in = 0x1u, .state_len = sizeof(vm_message_send_data_t));
