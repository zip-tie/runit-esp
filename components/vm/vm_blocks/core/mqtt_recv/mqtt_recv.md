# MQTT receive (`VM_BLK_MQTT_RECV`)

Polls a custom MQTT channel created in **Project → Wi-Fi & MQTT** (`provider_mqtt` / `sys_mqtt_link`) for incoming messages.

- **Activation:** every enabled pass (`enabled`). Pulses `Received` (`ENO`) for one pass whenever a newer message arrived.
- **Output (`Message`, pointer to object by default):**
  - **Unwired or wired to a `Reference` variable (`VM_OBJ_PTR`):** parses the incoming JSON payload into a dynamic VM object/folder tree via `vm_obj_from_json()` and links it into slot 0 via `vm_obj_link_direct()` (automatically freeing the previous dynamic tree). A block reads a field of it by name through an accessor on the output: slot 0, then name and position steps (`Message.temp`, `Message.motor.speed`, `Message.list[0]`). A field the message does not have fails the read of that block (`ERR_VM_ACC_NAME_NOT_FOUND`), and before the first message slot 0 is empty (`ERR_VM_ACC_NULL_OBJ`): let the reader run on `Received`.
  - **Wired to a `Text` variable (`VM_OBJ_STR`):** writes raw UTF-8 bytes (NUL-padded).
  - **Wired to a numeric or boolean variable:** parses decimal numbers or `true`/`false`/`on`/`off`.
