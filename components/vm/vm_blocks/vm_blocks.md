# vm_blocks

The block palette: the block types the VM can run. The core knows no block. It looks a type up in the palette and calls it. Dependencies run from blocks to core, never back.

## Logic

- Logic blocks:
  - formulas: float and bitwise
  - routing: IF (its condition is always a formula) and SWITCH (each case has its value: numbers, or texts)
  - loops: FOR, and ITERATE (for each element, or for each base item of nested arrays)
  - data: SET (copies an object, or writes a constant: a number, or a text into a text), CLONE
  - texts: TEXT (a text with the values of its inputs in it)
  - timing and pulses: EDGE (a signal turns), ON_CHANGE (any value, a whole folder too, is another one), TOGGLE (each press turns a held level), IEC timers, LATCH, PERIODIC, COUNTER (IEC up, down and up/down), INCREMENT
  - levels: THRESHOLD (on at one value of a signal, off at another)
  - values: MAP, RAMP (follows a target at a limited rate), RANDOM, CLOCK
  - messages: MQTT_SEND, MQTT_RECV, BLE_SEND and BLE_RECV, on one shared part (a value or folder to JSON and back; a send goes on each run, or on each change of the value); each names only its way
  - side effects: ACTION (queues a stored action), ON_EVENT, SHOW_SCREEN (shows a screen, or keeps an element of one shown or hidden while enabled)
- Device blocks: one block per device contract (IO, HBRIDGE, power monitor, regulator, supply, USB-PD) and one for the own ops of any device type, all running on one shared engine. The LED strip has a block of its own on it. LED_COLORS has a body of its own: it draws arrays of the program on an LED strip.
- Each block registers itself with a fixed number. Logic blocks use the low numbers and device blocks the high ones. There is no central list, and numbers never change.
- The pin shape and the state size are enforced at load, before the block's own check. Block bodies never check them again.
- The body of a block is marked as hot (`VM_HOT`), so it lies in flash with the other code of a pass (`vm_core.md`). Its check at load is not.
- Each block has a descriptor that is published to the app.
- The block for the own ops of any device type has no table: the app writes how the op runs into the block's state, from the descriptors of the device and of the block (`integration: device`). So the block of a device type is a descriptor next to its driver and no code, also in a package. A wrong one is refused at the load, or by the device, which checks the size and the range of every call.

## Device blocks

- Inputs are the op's argument fields in order. A field with no wire uses a constant from the state. The device does the range checks.
- Kinds of op:
  - change: a setting, sent on the first enabled pass after each start of the program and whenever an argument changes
  - edge: sent once per rising enable; an enable that is on when the program starts counts as one
  - read: asked on every enabled pass and written to the outputs
- While disabled, a block may send one idle op of the same contract (for example force low, brake or coast), using the address fields it last sent.
- Several blocks may set one device by its type's own ops. When one of them sends its idle op, the enabled ones send their settings again in the next pass, so one may take over from another in any order. The idle op of an action (brake) does not make them.
- ENO is on while the device accepts the calls (for edge ops, a pulse). A failed call is reported and clears ENO.
- A wireless remote read with no value yet, or a stale one, keeps the outputs, clears ENO and is not reported.
- Ops that do not map to one value (masks, setup structs) are not exposed as blocks. An op that takes an array has a block of its own.

## Constraints

- COUNTER reads its count from its output every pass, so a retained value or a write from the app carries on with no second copy. Up and down are sampled every pass, so enabling the block is never an edge.
- RAMP goes on from what its output holds, as COUNTER does, so a retained value or a write from the app is where it starts. Its state keeps the exact value, as an integer output cannot.
- THRESHOLD takes its direction from the order of its two values, so there is one block for a fan and a heater. The level is its ENO, as LATCH's is.
- ITERATE links each element into its item cell rather than copying it, so the body works on the element itself. It resolves the array again on every turn, because the body may replace it. Elements of a heap tree cannot be linked and are walked by index.
- ITERATE over base items finds the item of a turn from the start of the array each time, as the body may change any of the arrays. It links the innermost array, so numbers are written in place there too.
- A send on a change looks at the VM's change marks first and builds the message only when one is newer; it then compares the message with the one sent last by a checksum, so a value written there and back sends nothing.
- ON_CHANGE compares with the value it last looked at, also across passes it was not enabled in, so it may be enabled by the pulse of the block that makes the value.
- TOGGLE's level is its ENO, as LATCH's is.
- Several blocks may draw on one LED strip; what changed last is seen. One that is disabled turns the whole strip off, and in the next pass the enabled ones draw theirs again. The strip shows the dark only a frame later, so a block takes over from another in any order with no flash.
- LED_COLORS sends its arrays when their checksum is another one, after the change marks say that one was written: a mark still stands at the next look. A long strip goes in parts, shown as one picture.
- TEXT renders its template with the code that renders the labels of a screen, so both show a value alike. Its values are inputs, not object IDs, so each can be anything a wire can read.
- TIMER's inputs are its preset, then Reset. A reset timer does not run, so a pulse waits for the next rise.
- INCREMENT works in place in the variable's own type and holds at the ends of that type. A counter that wraps is COUNTER.
- IF's condition is always a formula, so there is one block and one path for conditions.
- INCREMENT is one block with a direction, and COUNTER one block for counting up, down or both: the wired pins choose.
