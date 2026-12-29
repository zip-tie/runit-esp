# vm_screen_adapter

Binds program values to screen widget properties, on this board or on another board. The VM and `sys_screen` do not know each other. Only this module holds the pairs.

## Logic

- A binding links a program value (an object and an element) to one single-value property of a widget on a board's screen. A template binding fills a widget's text from literal text plus formatted slots of program values.
- The value is packed the way the property expects. Floats are rounded, but for a property that takes one (a chart's sample). Values that do not fit (non-finite, out of range, wrong kind, missing) are not sent. A text goes up to the zeros that fill its buffer, so what follows it in a template is shown.
- Update modes:
  - latest: at most one SET in flight. Changes in the meantime are coalesced, and the newest value goes when the answer comes.
  - every: every pass that writes the object sends a SET, even if the value is the same (for example chart points).
- Bindings are part of the program. They are sent after the program's open and dropped on any program reset.
- A binding is checked as a whole before it is stored (fail closed). A widget property can be bound only once.

## Flow

1. Sample (on the VM task, at the end of a pass): each changed binding is marked dirty. Where it is allowed, its SET is queued to this board's router or sent over the session to another board. The VM task only reads, packs and queues. It never draws and never waits.
2. The target board runs the SET like any command and reports a refusal itself.
3. Answer: clears "in flight". An answer that is not OK leaves the binding dirty, so the newest value is sent again later. This covers widgets that are created later.
4. A board that is reached again gets all its bindings marked dirty, because it has rebuilt its widgets.
5. The Show block queues to this board's router a SHOW of a screen, once per pulse, or a SET of whether a widget is shown, each time that changes.

## Constraints

- The total number of SETs in flight is capped, because they share the router's queue and call slots. A binding that cannot be sent stays dirty, so the pace follows the answers, never the passes.
- A stopped VM runs no passes, so its values reach the screen only after it starts again.
- This is the only module that knows both the VM and the screen. Neither of them knows the other.
- A value goes as the screen's SET command through the router: one path for this board's screen and another board's.
- A refused or lost SET leaves its binding dirty and is sent again at the next pass, because another board's widgets may not exist yet. A board reached again marks its bindings dirty, because a restarted board has lost its widgets' values.
- Formatted text is built on the board from a template (vm_core's `vm_text`), so the board needs no parser for format strings.
