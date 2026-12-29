# MQTT send (`VM_BLK_MQTT_SEND`)

Publishes a VM object or value on a custom MQTT channel created in **Project → Wi-Fi & MQTT** (`provider_mqtt` / `sys_mqtt_link`).

- **Kind** (`vm_send_mode_e`):
  - **Send when run:** one message per rising edge of `Enable`.
  - **Send when the value changes:** while enabled, the value goes at once when `Enable` turns on, then each time its message differs from the one sent last, at most every `At most every` ms of program time. Changes in between go as one message with the newest value. A write that leaves the message the same sends nothing.
- **Input (`Value`):**
  - **Folder (`VM_OBJ_PTR`) / nested folders / arrays:** serialized into compact UTF-8 JSON (`{"key":value,...}` / `[...]`) via `vm_obj_to_json()`. A list that came in a message stays a list, also with one value or none.
  - **Text (`VM_OBJ_STR`):** sent as raw UTF-8 bytes up to the first NUL byte.
  - **Single scalar (`f32`, `i32`, `u32`, `u8`, `bool`):** a number as its digits, a boolean as `true` or `false`, the same as in JSON.
- **Offline handling:** publishes non-blocking (`CMD_SEND_NOWAIT`). When the broker is offline (`ERR_MQTT_NOT_CONNECTED`) or the TX queue is full (`ERR_BUSY`), `Sent` (`ENO`) stays off without faulting the program. **Send when run** loses that message; **Send when the value changes** tries again after the gap, with the value of then.
- **No channel:** a channel that is not on the board, or publishes on no topic, is an error of the block (`ERR_MQTT_NO_CHANNEL`): `Sent` stays off, since the message could never go.
