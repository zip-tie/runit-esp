# device_dc_motor

A brushed DC motor on one channel of any H-bridge device. The bridge stays the raw output; this device is the motor's behaviour.

## Logic
- Speed is a signed percentage (forward/reverse); a motor on a half bridge runs one way only.
- The target speed is reached along a ramp, never in one jump. A change of direction goes through zero, with an optional pause there to spare the gearbox.
- The output maps onto the bridge: zero stops (brake or coast, as set); anything else goes from the speed where the motor starts turning up to a ceiling (for example a 6 V motor on 12 V), scaled by a trim that matches it to its pair. Direction can be reversed. There is a dead zone around zero.
- Stall: a current over the limit for a set time stops the motor, latches the stall and publishes a stall event. A new speed clears the latch. A failed current reading is reported once and the watch goes on.
- When the target is reached, a reached event is published once.
- A command always reaches the bridge, also when it asks for what the motor does already: the bridge may have stopped by itself (a fault, a reset). Only the steps of the ramp send nothing when nothing changed.
- A step the bridge does not take stops the motor; a new speed starts it again.
- Own ops: speed, output, stop (along the ramp), brake and coast (at once), settings that change live, current, stall state, and a timer tick.

## Flow
- Create: check the settings, require the bridge's drive op, start stopped.
- A timer steps the ramp while there is something to do: the ramp, the pause, or a turning motor to watch for stalls.
- Suspend (also the last state before remove) coasts at once. Resume applies the stop mode; the motor stays stopped until a new speed.
