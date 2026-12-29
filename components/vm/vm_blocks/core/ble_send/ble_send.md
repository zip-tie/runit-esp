# Bluetooth send (`VM_BLK_BLE_SEND`)

Sends a VM object or value to the connected client on a raw Bluetooth channel created in **Project → Bluetooth** (`provider_ble` / `sys_ble_channel`).

- **Activation and input:** as [MQTT send](../mqtt_send/mqtt_send.md): one message per rising edge of `Enable`, or one each time the value changes; a folder or array goes as compact JSON, a text as its bytes, a number as its digits, a boolean as `true` or `false`.
- **One message is one notification.** Nothing is added to it and it is never cut: one longer than the MTU agreed with the client less 3 bytes fails the block (`ERR_BLE_TOO_LONG`). On a change it fails once and waits for the next change.
- **Nobody there:** never blocks. When no client has turned on the channel's notifications (`ERR_BLE_NO_CLIENT`) or the TX queue is full (`ERR_BLE_TX_FULL`), `Sent` (`ENO`) stays off without faulting the program, and a change waits until it can go. A client that connects later gets the next change, not the last value.
