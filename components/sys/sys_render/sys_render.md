# sys_render

The render adapter: runs the graphics engine on one display, with its own task, lock, memory pool and draw buffers. It is not a device; it is controlled through its own module commands.

## Logic
- States: empty (nothing installed, no memory held), stopped (installed or stopped, screen kept), running (draws), paused (the display is suspended).
- Install reads the display's geometry and orientation, takes the pool and the draw buffers and starts the engine. A failure frees everything and leaves it empty.
- The pool prefers PSRAM, the draw buffers prefer fast internal DMA RAM; each falls back to the other memory where the hardware allows it.
- The engine is reached only through an interface table, so it can be swapped or faked. Everything above (screens, VM) calls the engine only under the render lock.
- Before anything that makes the engine allocate, callers check that the pool keeps its reserve free. The test screen is checked for all it takes at once.
- The test screen is drawn on the screen shown, in place of what is on it, and ends with that screen.
- Only one pixel format is drawn.

## Flow
1. Install → stopped. Start → running, with a full redraw; if the display is suspended → paused.
2. The render task sleeps until woken or until the engine's next round, then runs one round. Each rendered window is handed to the display; the next waits for the previous transfer to finish.
3. A flush that does not finish in time is reported and can reset the display. If its end comes later, it does not count as the end of the next one.
4. Display events are followed: suspend/resume → paused/running; display reset → the rotation is applied again and the screen redrawn; display removed → the adapter drops everything and becomes empty.
5. Rotation turns the panel, then the engine. While paused only the engine turns; the panel takes it on resume.
6. Reset: wait for the last flush, announce the reset (listeners drop their engine objects right away, under the lock), free everything → empty.

## Constraints
- One display at a time.
- The render lock is never taken under the device registry's lock, nor from an ISR.
- The render task runs on the second core so radio and bus interrupts do not preempt drawing.
