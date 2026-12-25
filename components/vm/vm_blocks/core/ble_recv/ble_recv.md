# Bluetooth receive (`VM_BLK_BLE_RECV`)

Polls a raw Bluetooth channel created in **Project → Bluetooth** (`provider_ble` / `sys_ble_channel`) for what the client writes.

- **One write is one message**, up to the longest value of an attribute (512 bytes).
- **Activation and output:** as [MQTT receive](../mqtt_recv/mqtt_recv.md): `Received` (`ENO`) is on for one pass per newer message, and `Message` is the JSON as an object, the text, or the number or boolean, by the variable it is wired to.
- The channel keeps the last message only: of several that come within one pass of the program, the newest is read.
