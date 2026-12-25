# MQTT send (`VM_BLK_MQTT_SEND`)

Publishes a VM object or value on a custom MQTT channel created in **Project → Wi-Fi & MQTT** (`provider_mqtt` / `sys_mqtt_link`).

- **Activation:** rising edge of `Enable` (`enable-rising`).
- **Input (`Value`):**
  - **Folder (`VM_OBJ_PTR`) / nested folders / arrays:** serialized into compact UTF-8 JSON (`{"key":value,...}` / `[...]`) via `vm_obj_to_json()`.
  - **Text (`VM_OBJ_STR`):** sent as raw UTF-8 bytes up to the first NUL byte.
  - **Single scalar (`f32`, `i32`, `u32`, `u8`, `bool`):** formatted as compact ASCII text.
- **Offline handling:** publishes non-blocking (`CMD_SEND_NOWAIT`). When the broker is offline (`ERR_MQTT_NOT_CONNECTED`) or the TX queue is full (`ERR_BUSY`), `Sent` (`ENO`) stays off without faulting the program.
