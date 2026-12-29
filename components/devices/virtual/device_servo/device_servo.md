# device_servo

A hobby servo on a 50 Hz PWM pin of any device with the IO contract (MCU GPIO, a PWM expander channel).

## Logic
- Two kinds: an angle servo moves to an angle between its limits; a continuous servo runs at a speed, stopped in the middle of the pulse range with a dead band around it.
- Positions map onto the configured pulse range, optionally inverted. A byte mode spreads 0..255 over the whole range.
- Own ops: home (to the default position), trim (an offset applied by the next move), target, the last pulse sent, and release (no pulse: the servo goes limp until the next move).

## Flow
- Create: check the configuration, claim the pin as PWM, move to the default position.
- Suspend stops the pulse and keeps the last one. Resume sends it again, if there was one.
