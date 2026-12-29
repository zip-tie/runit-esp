# sys_board

The board's profile, kept on the board: a record of frames that create its buses, ports and devices and set it up, plus a JSON the app reads back.

## Logic

- The app writes both parts of the profile and checks them. The firmware only runs the frames. It never parses the JSON and checks nothing in it.
- When the board connects, the app compares the length and CRC of the JSON with its own copy. If they differ, the app takes the board's JSON. If the board has no profile, the app writes one and restarts the board.
- The board's own GPIO is the only device the profile does not create: the app layer creates it before the profile runs.
- A device marked as system in its CREATE cannot be removed and is skipped by the remove sweep. It goes away only when a profile without it is stored and the board restarts.

## Flow

1. Boot: once the router runs and the GPIO exists, the profile record is queued as RUN_ALL.
2. Project boot comes next: Wi-Fi, MQTT, links, then the project. Each one runs as RUN_ALL, so a failing frame is reported and the following frames still run. A record that cannot be read or queued is reported too, and the records after it still run.
3. With no profile, the board has only its GPIO, the console and BLE.

## Boot loop

- A project or a profile that crashes the board does so again at every start, and nobody could reach the board to correct it. So the board counts the crashes (a panic, a watchdog, a brownout) that follow each other soon after a start.
- After a few of them the profile, the links and the project are held back. Wi-Fi and MQTT still start, for a board that is reached only through them. If it goes on crashing, they are held back too, and the console and BLE remain.
- What was held back is reported as an error, so the app shows it. Nothing stored is erased.
- A start that lasts, a restart someone asked for and a power-on clear the count: the next start tries everything again.
- The count is kept in memory that a reset leaves alone, not in flash, so a loop does not wear the flash.

## Constraints

- A profile stored by another firmware version does not run. The app sees it when it connects and writes the profile again.
- The JSON is written by erasing and appending from offset 0. The app then confirms the write by comparing the length and CRC.
