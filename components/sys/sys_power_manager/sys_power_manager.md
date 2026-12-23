# sys_power_manager

Optional runtime power manager. It watches the board input, the power source and the regulator rails fed from it. It keeps the rails within the source's budget, asks the USB-PD charger for a voltage, estimates the battery, and answers power faults through a response matrix.

## Logic

- Lazy start: the manager does nothing until the first LAYOUT, which describes the input monitor, the limits, the USB-PD sink and the source pins. STOP stops it. While it is stopped, every other command is refused, so a project without a power manager runs none.
- Rails are added at runtime, each a regulator plus its monitor channel. A rail goes away on RAIL_REMOVE or when its device is removed.
- Settings (mode, PSU, battery, PD, matrix) are applied live and stored nothing. The app keeps them as records, and the project runs them at start. After a reset, the defaults apply.
- Modes: strict (hold to the budget), margin (budget plus a soft margin), or disabled (measurement, source, battery and events still work, but there are no limits and every response is notify only).
- Source: read from the eFuse power-good pins when the board has them. The external input wins, and it counts as battery when a battery is configured. Without pins, the configured source is used. The source's current limit caps the budget: the PSU's entered limit, the USB-PD profile in use, or a conservative default while the source is unknown.
- Budget: measured input voltage times source current, capped by the board limits. The input monitor's warning and critical alerts follow the limit.

- The manager is split by what a part may touch. Two parts are arithmetic only, with no device, lock or event: the budget (what a write to a rail becomes, what each rail gets) and the source (the USB-PD offer to take, the source's current, the battery's charge). The others carry it out: the rails with their interceptor, the fault responses, and the lifecycle with the settings and the tick.

## Flow

1. Tick (periodic, and right after any setting change):
   - Measure the input and check for input over-voltage.
   - Recompute the budget, and reprogram the input alerts.
   - Rebalance the automatic rails when the budget moved enough.
   - Estimate the battery.
   - Handle the USB-PD request.
2. Rail writes: the manager is the interceptor of the regulator contract, so every enable, voltage or current write to a rail passes through it first, remote commands included.
   - A fixed rail (one with a user current) must fit the limit minus the reserve and the other fixed rails.
   - Automatic rails share what is left equally.
   - A write that does not fit is clamped to what fits: a lower current, or else a lower voltage. A "limit reached" event is published. The write is refused only when even the minimum current does not fit.
   - When a rail grows, the other automatic rails are lowered first. A failed device op rolls the budget back, and the regulator gets back the current limit it had.
   - A write that is refused changes nothing, also a return to the automatic share that another rail has no room for.
3. Device reset: listened to inline. The rail is forgotten, so it starts again as off and automatic, and its share is rebalanced. The input alerts are reprogrammed.
4. Budget shrinks below the committed power: reported and published once, latched until it fits again.
5. Battery: a per-cell LiPo curve, used only while the source is the battery. Low and critical are published once each, with hysteresis.
6. USB-PD (off until set): pick an offer (max voltage, or a given voltage through PPS/AVS, else the highest fixed profile at or below it) and send it when it changes. If the measured input has not reached the request after a settle time, send it again. A new charger drops the last request. A lower fixed profile than asked is published as information.
7. Faults: regulator and monitor events and the manager's own events are mapped to a fault kind. A rail's events use that rail's row of the matrix and act on that rail. Input, sink and manager events use the board row and act on every rail. The possible responses are notify, suspend, reset, or the board safe state, which is only requested: the router's urgent task suspends the devices, never the manager under its lock. Each fault is also reported as an error that names the response taken.

## Constraints

- One recursive lock guards the whole state, and it is held across the manager's device calls: a decision and the writes that carry it out are one step, so two rails can never be given the same power. The client's own write is part of the step: the lock is let go when the regulator has answered, so a write that fails goes back to the state right before it. Its order is the manager's lock, then a device's. No device op may write a budgeted regulator.
- The interceptor keeps tracking rails while limits are disabled, so turning the limits back on starts from the real state.
- Values above the board's maximum are cut down to the maximum. The device checks its own range.
- A matrix write is checked as a whole before anything changes. Rows are matched by target, and targets left out keep their rows.
- Chip-level protection behaviour belongs to each device's own settings.
- Not yet run on the real PCB.
