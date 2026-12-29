#include "vm_blocks.h"

#include "cmd.h"
#include "sys_mqtt_link.h"
#include "vm_message.h"

/*
 *  VM_BLK_MQTT_SEND -- Publishes VALUE on an MQTT channel (provider ID created in Project, Wi-Fi & MQTT) via
 *  sys_mqtt_link_send. The block is a SEND of vm_message.h.
 *
 *  Queued with CMD_SEND_NOWAIT (never blocks the VM task). When the broker is offline (ERR_MQTT_NOT_CONNECTED) or the
 *  queue is full (ERR_BUSY), ENO stays false without faulting the program. A channel that is not there
 *  (ERR_MQTT_NO_CHANNEL) is an error of the block.
 */

_Static_assert(VM_MESSAGE_MAX == SYS_MQTT_MAX_MSG_SIZE, "a message is one MQTT payload");

static err_h mqtt_send(uint8_t channel, const uint8_t* data, uint32_t len, bool* sent) {
  err_h err = sys_mqtt_link_send(channel, (cmd_in_t){data, len}, (cmd_in_t){0}, CMD_SEND_NOWAIT, 0u);
  *sent = err == NULL;
  (void)(err_drop(&err, ERR_MQTT_NOT_CONNECTED) || err_drop(&err, ERR_BUSY));  // it can't go now: not sent, no error
  return err;
}

static VM_HOT void vm_blk_mqtt_send(vm_block_h b) {
  vm_message_send(b, mqtt_send);
}

// MQTT send
VM_BLOCK_TYPE_DEFINE(VM_BLK_MQTT_SEND, 23, .run = vm_blk_mqtt_send, .check = vm_message_send_verify, .max_in = 1,
                     .required_in = 0x1u, .state_len = sizeof(vm_message_send_data_t));
