# device_testdev

A test device with most of the contracts and no hardware, answering like a real one. Used to test the firmware and the links between boards.

## Logic
- What a real driver would read from a chip is state here, set by its own fake ops. Every state change is logged and published as the event a real driver would publish.
- Contracts:
  - IO: pins with modes, levels, PWM, ADC and DAC voltages, interrupts and locks. An input reads what was faked; an output reads what was written.
  - I2C: a simulated bus with chips that each have a register file. Other drivers can be created on it. Chips can be added or removed, and a stuck-bus fault holds it until recovered.
  - Power monitor: faked voltage and current, power as their product, current alerts.
  - Regulator, PD (a sink with a few fixed profiles and one programmable profile), supply: the settings are kept.
  - H-bridge: drive, brake and coast are kept; the current follows the drive unless faked.
  - UART: a port with a small receive queue and loopback on by default. One reader at a time.
  - Event: counts the events it receives and keeps the last one.
- Suspend is a real device's safe state: outputs low, PWM and DAC at zero, bridges coasting, regulator and supply off. Resume restores nothing. Reset returns every setting to its default.

## Constraints
- Built only when enabled in the board configuration; otherwise the type is not in the image.
- A subscriber that sends from its own op is refused as reentry, because messages are delivered on the task that made them.
