# time

The board's clock: the one place that sets and reads the time.

## Logic
- There is no battery clock. A client gives the time; it survives a software restart and is lost with the power.
- Until it is set, the clock counts from the start and is "not set". The system clock counts on over a restart that keeps the power, so the start sets it back to the uptime. A stamp that always needs a value uses the time since the start instead.
- Uptime is monotonic and does not move when the clock is set. It can be read in an ISR; the clock cannot.
- A stamp taken in an ISR as uptime is converted to clock time later, in a task.
- What waits until a moment (a timeout, the next try) uses a deadline: a tick that is right across the wrap of the tick count. It is due, not armed, or has time left, and the time left is what a FreeRTOS wait takes.
- What asks how long ago something was, against a limit that may change meanwhile or to show the age, keeps a stamp of the uptime instead.

## Constraints
- A deadline is right for half the range of the tick count, before it and after it (24 days at 1000 Hz). One that may stay past due for longer is taken when it comes, so it is not armed any more.
- A deadline has no lock, and the chip drivers do not use it: it needs FreeRTOS.
- The VM keeps its own program time: it stands still when the program is paused, which this clock never does.
