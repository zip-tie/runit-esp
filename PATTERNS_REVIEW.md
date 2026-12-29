# runit-esp: what is left to clean up

Checked against `dev` b6adc1b. Paths are relative to `components/`. Each point is one small branch off `dev`; take it out of here
when it is merged, and delete this file when none is left. In the order to do them.

## Dead code

1. `sys_mqtt_link_publish` has no caller.
2. `SYS_BLE_CHR_INDICATE`: no provider makes such a characteristic, and `sys_ble_stack_notify` does not wait for the confirmation
   it would need. Remove the flag and its path.
3. `CMD_SRC_ALL` for an ended session (`sys_watch.c:191`, `sys_watch_client.c:182`, `sys_device_remote.c:532`): only two tests
   publish it. Remove the branches and those tests.

## Repeated code

4. **Rising edge of a VM block's enable:** the same lines in `vm_block_action.c:69`, `vm_block_mqtt_send.c:112`,
   `vm_block_show_screen.c:58` and `vm_block_device.c:301`. One helper in `vm_block_helpers.h`; the flag stays bit 0, so the
   stored layout does not change. Not for the EDGE block: it takes its first sample as the initial level.
5. **What a provider does with received bytes:** `on_ble_rx`, `on_central_rx`, `on_mqtt_rx` and `on_rx` (UART) all take no data for
   "link up or down" and pass the rest to the data matrix with the provider's flags. One `sys_data_provider_rx`, with `rx_flags` in
   `sys_data_provider_t`. MQTT keeps its echo filter in front of it, UART the clearing of its device ID.
6. **`sys_mqtt`, `sys_wifi` and `sys_tcp` on the core's conventions:**
   - `check_esp` (`sys_wifi.c:272`): `ERR_ESP`
   - `copy_out` (`sys_mqtt_link.c:175`) and `copy_text` (`sys_wifi.c:447`): one shared function
   - `ERR_{MQTT,WIFI,TCP}_BAD_ARG` and `ERR_{MQTT,WIFI}_NO_MEM`: `ERR_BAD_ARG`, `ERR_NO_MEM`. Tags are wire data: the maps, the
     `errors_<module>.json` files and the descriptors change with them
7. **Chip drivers:**
   - reading or writing one register byte with `&v, 1` (12 lines in `ap33772s`, `tps55289`, `pca9685`): `sys_i2c_reg_read_u8`,
     `sys_i2c_reg_write_u8`
   - `LOCAL | ALWAYS | TAIL` of an interrupt op (6 drivers): one name
   - empty `suspend` / `resume` functions: allow `NULL` in `SYS_DEVICE_TYPE_DEFINE`
   - "does this mode want this edge" (`tca6424a`, `ads7128`, `testdev`): one function in the I/O contract
8. **`vm_override_reset`** (`vm_override.c:108`) is `u_ringbuf_clear` written out.

## Docs

9. `AGENTS.md` says every wait has a timeout, but `U_MUTEX_GUARD` and `U_RMUTEX_GUARD` wait for ever. Exempt locks that guard
    state only.
