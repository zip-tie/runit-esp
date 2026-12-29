# vm_core

The program runtime. It runs a program that the app compiles off the device and uploads (objects, accessors and blocks), executed as scan passes like a PLC. This is the core only. The block types live in `vm_blocks`.

## Logic

- One arena per program, with three ID spaces:
  - Objects: typed values or arrays, optionally named. A tree is an array of pointers to child objects.
  - Accessors: a root object plus index steps (fixed, read from another accessor, or child by name). Fixed paths are resolved once at load, with all that a read of their value would check.
  - Blocks: config, input accessors, output objects, enable accessors, state.
- Heap objects are built at run time. Ownership is a tree: a heap object hangs in at most one pointer cell, and losing that cell frees it with everything below it.
- Rules:
  - The client sorts the blocks and the board never does. Block order is execution order.
  - Every block is called every pass and acts on every pass it is enabled. Values are levels with no hidden "new data" state. An event is a pulse that lasts one pass.
  - A block that does not act keeps its outputs and drops ENO. Routers (IF, SWITCH) write every output as an enable gate.
  - On error a block either stops the flow below it (ENO off) or continues. Either way it reports, once per episode of the same root cause.
  - Everything from the wire is untrusted. IDs, counts and lengths are checked before anything is stored.
- Change tracking: every object keeps the window its value last changed in. Readers (telemetry, retained values, screen bindings) compare windows, so readers of any pace share one mark. A write marks an object only when it changes the value.
- Text templates: literal text with marks where values go, rendered in one place (`vm_text`) for the labels of a screen and the TEXT block.
- Hooks let modules follow the program without being part of it. They sample at the end of each pass and reset with the program. They never wait.
- Run modes: normal (fixed pass period, an overrun restarts the period), scan (one pass per command), block (one block per command, sampling at each stop), pause and resume, reset. Slow motion is a debugging aid.
- A block watchdog reports a block that runs too long, once until it recovers.
- Telemetry sends changed objects out of the VM's data matrix port, in the same record format the app uses to write them, so one decoder handles both directions. A lost frame counts as sent.
- There is one subscription, and it belongs to the peer that sent it (the app or another board): a new list replaces it whoever sends it, and an empty list clears only the sender's own. The frames go to the subscriber's session and to the raw outputs linked, never to another session. While that session is closed nothing is sampled, and when it opens again the next pass sends every change since.
- Telemetry of another board that a client subscribed to through this one is passed on to the clients.
- Retained values are kept by name, type and size in one NVS record, captured periodically when they change and on teardown, and restored at load.
- Events: a queued subscription fills the per-pass event queue, only while the program has an event block.
- The VM publishes its own state, load, hang and recovery events.

## Flow

1. Load order: open (an empty program of a given size), objects, initial data and links, accessors, blocks one by one, then start. A start checks that the program is complete, and the first one after a load puts the retained values in. Going back to the start is a start too, whether a resume or a step then runs it.
2. Fail closed: any failing load step discards the whole program and the upload starts again from open. A program is never rolled back piece by piece.
3. While the program runs, adding is refused. Data writes become runtime overrides applied at the next pass start, and protected objects are refused. Open replaces the running program.
   A block's parameters change in any run mode: the pass that runs ends as it is, the bits of the block's state change with no block running, and the block is checked as at load. One that is refused is put back and the program goes on. The mask keeps what the block itself stores in the same bytes. The size of the state never changes, and nothing is written to flash.
4. A program that was stopped, or goes back to the start, starts from the beginning: its variables stay, events from before are dropped, and every block is told that it runs for the first time, so what fires once at a start fires and settings go out again. A stopped program takes no events and cannot be paused.
5. A pass:
   - latch the clock
   - take this pass's events
   - apply the overrides
   - run the blocks in order (a span owner such as FOR runs its range)
   - run the sample hooks
   - hand over the retained values
6. Safe state: the VM listens inline to the board's SAFE. It asks for a retain save and a stop, and never waits. A fault latch records the device until it is acknowledged. While the board is in the safe state, a start or a resume is refused.
7. A command that needs the program to stand still (load, reset, back to the start) cancels the pass at the next block boundary and waits for it with a limit. When a block does not return in time, the command fails and changes nothing.
8. Actions requested by the program are queued to a router task, never run inside a pass.

## Constraints

- Reporting pauses the block watchdog, so logging is not counted as block time.
- What most passes run (the walk, the access to objects, the bodies of the blocks) lies side by side in flash, in less than the size of the instruction cache. Scattered, such functions push each other out of the cache in turns, and the time of a pass depends on where the linker put them.
- The supervisor waits on a notification, so pause, step and load take effect at once.
- The VM sits above `sys_actions` and the device layer. Nothing below it knows the VM.
- There is no limit on the duration of a whole pass. Only individual blocks are watched.
- A change is the sample window in which an object was last written, not a hash of its value. Readers of any pace share one mark, and windows are wide enough not to wrap.
- Blocks never read the change mark: a value is a level, with no hidden "new data" state.
- Passes run at a fixed rate, like a PLC scan. An overrun starts the period afresh instead of catching up in a burst.
- Other modules follow the program through hooks, so none of them knows another.
