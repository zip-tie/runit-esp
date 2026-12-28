# runit

The composition: the last layer. It knows every module and starts them in order. No module depends on it. Whatever two modules of one layer must do for each other, without knowing each other, is done here.

## Flow

1. Boot:
   - Open both NVS partitions.
   - Load the packages in the flash: before any command can come, and before the first device.
   - Initialise the board identity, the action store, the board profile store and the log, then the VM's retained values.
   - Set up the data matrix (providers, sessions, links, BLE).
   - Set the error sink and create the board's GPIO as a system device. The errors of the NVS partitions, the packages and the data matrix are kept until now and reported after the GPIO (those of the other steps before the sink are only logged): a critical one puts the board into the safe state, where nothing can be created.
   - Queue the board profile, then the project records, unless the board is in a boot loop. The event STARTED follows them.
2. The console and BLE start first, then Wi-Fi and MQTT. Each way starts whatever happened to the others and reports its own error. If neither the console nor BLE is up, the profile and the project do not start: nobody could stop them.
3. The console provider is created before the GPIO device, so its pins are reserved first. The profile runs last, because its frames name GPIO pins.
4. Wi-Fi and MQTT allocate nothing at boot. They are created on first connect.
5. A firmware that came by an update is judged last (`components/sys/sys_update/sys_update.md`): given up at once when neither the console nor BLE is up, otherwise kept after it has run for a while or when a client says so.

## Logic

- Ports: modules register their own data matrix ports. This layer only links them.
- Ways every board has: the console and a BLE service with these characteristics:
  - a framed session
  - the logs, with no session
  - the telemetry, with no session
  - a bridge
  The same four also exist over MQTT, with topics and a client ID that contain the board's address, so boards with the same name share a broker. The session listens on a wildcard and answers on the sub-topic each frame came from, so every app connection has its own topic. The console and BLE are system providers that cannot be removed, so a board with an empty profile can still be reached.
- Other ways (UARTs to other boards and so on) are created at run time by the board profile's records, never here.
- Another board gets the same on every way, whichever board it is: each hears the other's errors and events, and watch entries, VM telemetry and remote-device frames go only to the board that asked for them.
- Bridge: a BLE characteristic with no session that the board links to nothing. The app links it to another board's way (a tunnel) and opens its own session through it. This board reads none of those frames.
- App BLE link: a PC keeps a BLE link up long after the app is gone, which stops the board advertising. The board therefore disconnects as soon as the app says goodbye or goes silent. A dead-man on the BLE session, without the safety flag, detects the silence.
- Error sink: every reported chain goes to the device policy, to the log (history and errors port) and to the remote subscribers of the device it names.

## Tasks

Every task has a core and a priority of its own kind. A task that is made without a core would be pinned by ESP-IDF to whichever it is on when it first uses a float.

| Core | Priority | Tasks |
|---|---|---|
| 0: the radio, links, commands, devices | 18-23 | ESP-IDF's: Bluetooth, Wi-Fi, esp_timer, NimBLE, lwIP |
| | 10 | the links' receivers: console, UART |
| | 8 | board timers |
| | 7, 6 | events of the system, of the devices |
| | 5 | the router: work, peer |
| | 4 | the links' senders (console, UART, BLE), MQTT, remote devices, the ADC |
| | 2 | the VM's retained values |
| 1: the program and the screen | 15 | the router's urgent commands |
| | 14 | safety timers, the devices' error policy |
| | 6 | the program (VM) |
| | 5 | the render task |

- A receiver only takes bytes and hands frames on, so it is above everything that works on them. A sender is below the router: what a command sends goes out once it has run.
- The safety tasks are on the core without the radio, so no radio work delays a stop.
- The program is above the screen: a pass has its time, a picture can wait.

## Constraints

- Every BLE characteristic of the board is framed, also the logs and the telemetry, because a client may take only short packets: a long log line or watch entry is cut and joined like a session's frame.
- A module with no boot logic of its own (its task, port, subscriptions, timer) starts itself before the app runs. The start sequence keeps only what reads stored data and the wiring between modules.
- Logging is set up in the start sequence, not earlier, because ESP-IDF's log must not be taken over before the scheduler runs.
