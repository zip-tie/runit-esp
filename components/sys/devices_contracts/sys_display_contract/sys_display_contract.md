# sys_display_contract

The display contract: what every colour panel offers, whatever its controller, so the render adapter can draw on any of them.

## Logic
- Create is the same for all displays: the controller, its size, the pins (chip select and data/command on the MCU; reset and backlight on any device) and flags for how the module differs from the controller's defaults (colour order, inversion, mirroring, backlight polarity, readable panel).
- Ops:
  - geometry: the size in the current orientation and the pixel format
  - backlight: brightness, set and read (reads zero while suspended)
  - orientation: turns the picture in the panel itself; geometry then answers the new size (local)
  - health: whether the panel still answers and still runs as set (local reads only if the module's data-out line is wired; otherwise unknown)
  - flush: draws a window of pixels (local, asynchronous)
- Flush returns once the transfer is queued. The driver signals the end once, from the transfer-done interrupt. A refused flush never signals; nothing signals after a reset.
- Health "restarted" means the panel lost power and needs a reset to run again.

## Constraints
- Flush buffers must be DMA-capable memory, in the format geometry reports.
- The end-of-flush callback runs in an ISR and only wakes someone.
