#include "vm_blocks.h"

#include "sys_mqtt_link.h"
#include "vm_message.h"

/*
 *  VM_BLK_MQTT_RECV -- Polls an MQTT channel (provider ID created in Project, Wi-Fi & MQTT) for incoming messages via
 *  sys_mqtt_link_poll_rx. The block is a RECV of vm_message.h.
 */

_Static_assert(VM_MESSAGE_MAX == SYS_MQTT_LINK_RX_MAX, "a message is one MQTT payload");

static VM_HOT void vm_blk_mqtt_recv(vm_block_h b) {
  vm_message_recv(b, sys_mqtt_link_poll_rx);
}

// MQTT receive
VM_BLOCK_TYPE_DEFINE(VM_BLK_MQTT_RECV, 24, .run = vm_blk_mqtt_recv, .check = vm_message_recv_verify, .max_q = 1,
                     .state_len = sizeof(vm_message_recv_data_t));
