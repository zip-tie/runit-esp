# sys_power_contract

The power contracts. Four device contracts whose ops mean the same thing on every chip that implements them. Contracts only, no state.

## Logic

- Power monitor: voltage, current and power per channel, plus overcurrent alerts with a threshold. Readings are signed, so a reversed shunt shows a negative current, and they work while the device is suspended. A chip with no power register computes power from voltage and current without overflow. Warning and critical overcurrent are notify events.
- Regulator: one output, with enable, voltage limit and current limit. The values are the requested limits. Protection events (over-voltage, under-voltage, overcurrent, short circuit, over-temperature) are notify events. "Ready" (output settled) is a code-flow event.
- USB-PD sink:
  - settings: the requested voltage and current
  - the charger's offers (fixed, PPS, AVS), a variable-length list
  - the limits of the highest-voltage offer
  An "options changed" event fires when a charger is attached or swapped.
- Supply mux: two inputs into one load, or off. Switching is break-before-make. A failure leaves both inputs off. The chosen source survives suspend, which turns both off, and comes back on resume.

## Constraints

- Values outside the chip's range are refused, never clamped.
- Writes are refused while the device is suspended. Reads are allowed.
- A driver implements only the ops it supports.
