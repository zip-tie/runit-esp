# sys_update: a new firmware over any link

The flash of the ESP32-S3 has two slots for the firmware. One runs; the other one takes the next firmware, which comes
in parts by commands, over whichever way the client has: USB, BLE, MQTT. The program, the devices and the packages work on
while it comes. Only the restart at the end stops them.

## Flow

1. The client says how large the firmware is, and how large what it sends: the firmware as one zlib stream, about half of
   it. The board unpacks it as it comes, with the inflate of the chip's ROM.
2. It sends the parts in order. A part out of order is refused and the update stays, so a client that lost an answer asks
   how much was taken and goes on from there. Any other failure ends the update.
3. At the end the whole firmware is checked: its chip, its segments, its SHA-256. Only then is it the one the next restart
   starts. Until then nothing has changed for the board: an update that is cut off costs nothing.
4. The restart is the client's: the board never restarts on its own because a firmware is ready.
5. The new firmware is on trial. It is kept once a client that reached it says so, or once it has run for a while. A
   restart before that, by a crash, the watchdog or the power, brings the firmware before it back, and that one says so
   for as long as no other update comes. A new firmware that cannot be reached at all (neither the console nor BLE) gives itself up at once.

## Constraints

- **One update at a time**, and one command of it at a time: a second one is refused, it does not wait.
- **No update on trial**: until the new firmware is kept, the other slot holds the way back, so it is not written.
- **What is stored stays**: the project, the profile and the packages have partitions of their own. A package gets the
  addresses of the new firmware at its start (`components/core/package/package.md`).
- **The partition table never changes by an update.** A board with another one takes its firmware over USB, once. A board
  with one slot, the classic ESP32, says that it has no room.
- **Nobody is asked who sends it.** Whoever can open a session on the board can change its firmware. The check at the end
  finds damage, not a stranger's firmware.
- **The flash stops the program for a moment** at every write and erase, as everywhere. The slot is erased bit by bit as the
  parts come, never at once.
- The state of the inflate, about 43 KB, is there only while an update runs, in PSRAM when the board has it.
