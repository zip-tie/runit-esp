# sys_system

The board's system commands and the two things they control: the safe state and the dead-man. It also keeps the clocks of linked boards together.

## Logic

- The safe state is one switch for the whole board, on or off, with no exception for a single device. While it is on, every write that starts something, every CREATE and every RESUME is refused, and no program starts. Only leaving the safe state turns it off.
- There is exactly one way into the safe state, whoever asks for it:
  - a STOP command
  - the end of a dead-man session that has the safety flag
  - the power manager's response
  - a device's critical error, through the error policy
  Each request carries a reason and, optionally, a device.
- Entering: turn the switch on and note the reason and the time, publish SAFE inline, then suspend every device with a sweep. SAFE listeners (the VM) run before the sweep, so whatever writes to devices stops first.
- A STOP command does all of it itself. Everyone else only requests it: the switch is on at once, on the task that found the reason, and the router's urgent task does the rest. A request never waits and cannot be lost, so it is allowed inside a device op and with a lock held.
- A device whose lock is not free during the sweep is tried again at short intervals until it is suspended.
- A request made in the safe state notes the new reason and publishes SAFE, but does not sweep again. Otherwise a device whose suspend fails with a critical error would ask for ever. A STOP always sweeps.
- Leaving is all or nothing: turn the switch off and resume every device. If one fails to resume, or a new entry comes meanwhile, the board stays in the safe state with every device suspended. Otherwise clear the note and publish SAFE_LEFT. The VM stays stopped until it is started again explicitly.
- An entry whose sweep has not run yet cannot be left.
- Dead-man: each session has its own, set at attach or by command. A session with the safety flag that ends requests the safe state and broadcasts STOP to every other board. BYE is a client leaving on purpose, and it turns the dead-man off.
- Time: event timestamps can be compared across boards, because one board gives its clock to the others: the one a client set last.
  - It sends the time to every open board session at once, when a board is reached, and periodically. Clients never get it.
  - A board that takes a time from another board stops giving its own. Two boards therefore never keep setting each other's clock.
  - A time from another board is passed on only by a board that had none, once and not back to the sender. It so reaches a board further away and never goes round a ring.
  - A board with no clock asks each board it reaches for the time. One that lost its power gets it back with no client.
- Started: a client can connect while the board still starts, before its devices are made. STARTED tells it that the profile's and the project's records have run, so it asks again what the board has.
- Commands: ping (uptime), stop, restart (shortly after the answer), dead-man, bye, time, safe state query and leave, task list with stack margins.

## Constraints

- A SAFE listener only asks for a stop and never waits for it, because the writer may be inside a device op that is waiting on this task.
- The sweeps in and out take every device's lock, so they run on router tasks only, one at a time, never inside a device op.
- One device failing to suspend does not stop the others.
