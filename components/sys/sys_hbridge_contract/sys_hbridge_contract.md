# sys_hbridge_contract

The HBRIDGE contract: ops that mean the same thing on every motor driver. It is a contract and its errors, and holds no state.

## Logic

- A channel is either a full bridge (a motor, both directions) or a half bridge (a solenoid, one direction), depending on how the driver is configured.
- Ops:
  - drive: a signed PWM step count for a full bridge, unsigned for a half bridge. Integers only.
  - brake: short the terminals.
  - coast: release the motor.
  - current: read the current.
- A full bridge brakes when the drive is close to zero. On a half bridge, zero means PWM 0 with the bridge still enabled. It is not a brake.
- Faults (overcurrent, thermal or undervoltage, external) are published as notify events per channel. A faulted channel stays latched until the driver clears it: when the fault turned the channel off, a drive is refused until then. Brake and coast always work.
- Chip specifics such as current limits and fault clearing are the driver's own ops. System-wide fault policy is not part of this contract.

## Constraints

- Drive, brake and coast are refused while the device is suspended. Current can still be read.
- Nothing is published while the device is suspended.
