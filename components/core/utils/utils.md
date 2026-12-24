# utils

Shared building blocks with no logic of their own: module numbers, linker sets, command types and static RTOS objects.

## Logic
- Module number: every module has one number, declared once in its own header. It is the module's router key, the high half of its error and event tags and, for a contract, its contract id. No central list exists; two modules with one number fail at build and at start.
- Linker set: modules add const entries (a driver, a router, a block type) from anywhere; the linker gathers them into one array in flash, and the owner of the set walks it. Nothing registers at runtime.
- Command types: a command as it came in (request and origin) and a handler's input and answer, plain enough for the lowest layer.
- Static objects: queues, mutexes, timers, buffers and tasks are allocated statically and created before the application starts, so they are ready from its first line. Scope guards release a mutex, or leave a critical section, on any exit.

## Constraints
- A module number is wire format: never renumber it.
- A source that adds a linker-set entry must be linked whole, or the linker drops it.
- Large PSRAM tables and ring buffer bytes are for tasks only, never an ISR or an RTOS object (a ring buffer's own object stays in internal RAM).
- On the classic ESP32 task stacks come from the heap (static RAM is too small); elsewhere they are static.
