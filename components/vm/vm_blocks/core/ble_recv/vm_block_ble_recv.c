#include "vm_blocks.h"

#include "sys_ble_channel.h"
#include "vm_message.h"

/*
 *  VM_BLK_BLE_RECV -- Polls a Bluetooth channel (provider ID created in Project, Bluetooth) for what the client writes, via
 *  sys_ble_channel_poll: one write is one message. The block is a RECV of vm_message.h.
 */

_Static_assert(VM_MESSAGE_MAX == SYS_BLE_CHANNEL_MAX, "a message is one write");

static VM_HOT void vm_blk_ble_recv(vm_block_h b) {
  vm_message_recv(b, sys_ble_channel_poll);
}

// Bluetooth receive
VM_BLOCK_TYPE_DEFINE(VM_BLK_BLE_RECV, 26, .run = vm_blk_ble_recv, .check = vm_message_recv_verify, .max_q = 1,
                     .state_len = sizeof(vm_message_recv_data_t));
