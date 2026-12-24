# sys_wifi

The board's Wi-Fi station: one per board, with no handle. It holds the network to join and keeps it joined while that is wanted.

## Logic

- States: off (not wanted), connecting (joining or waiting for an IP), connected. The last error records why the network was last lost or refused.
- Wanted, not waited for: connect marks the network as wanted and returns at once. Status shows when the board is connected. While Wi-Fi is wanted, the board rejoins by itself after a drop, a refused try or a leave the access point sent, with a retry delay, for as long as it is wanted. Disconnect marks it unwanted and stops the radio.
- Only the app (commands), the boot record and a built-in network want Wi-Fi. Users such as MQTT only wait for it to be connected, so two owners never race.
- The driver is created on first use (connect or scan) and kept until restart, so a board that never uses Wi-Fi spends no RAM on it. A driver that cannot be created fails the call and leaves Wi-Fi unwanted.
- Configure sets the network. While it is wanted, the board joins the new network at once.
- Scan starts and returns at once, in any state. When off, the radio runs only for the scan. While connecting, the join in progress is paused and resumes after the scan. Results are one entry per SSID (strongest access point, secured or not), strongest first, with hidden networks left out. A scan that a connect, a new network or a disconnect cuts short keeps the results of the one before.
- Sockets are not part of this module. They belong to `sys_tcp`, and their users close them when the state leaves connected.

## Constraints

- Driver calls are serialized by a control lock. The state lock is never held across a driver call, so the event handler never stalls.
- Station only, IPv4, no Wi-Fi NVS. WPA2 and WPA3 networks are supported.
- Connect returns at once and the module rejoins by itself while wanted, so the router's task is never held waiting for an address.
- Only the app, the boot record and the built-in network want Wi-Fi. Other users wait for it.
- The driver is made at first use and kept until restart, so the heap does not churn on every toggle.
- A scan returns at once. A join in progress waits for the scan to end, so the networks can be seen exactly when the one set is not found.
