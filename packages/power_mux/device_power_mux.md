# device_power_mux

A power mux: two switched sources feeding one load (ideal diodes in front of an H-bridge), each switched by an enable pin of another device.

## Logic
- Implements the supply contract: choose and read the source.
- Break before make: the active source goes off, the hardware's switching delay passes, then the new one goes on. The two are never on together: the new one goes on only once the old one was switched off, and a failure to switch it on switches both off. A source whose pin could not be switched off still counts as on, so the next choice switches it off again.

## Flow
- Create: claim both enable pins with both sources off. Nothing is fed until a source is chosen.
- Suspend turns both off and keeps the choice. Resume switches the chosen source on again.

## Constraints
- Each source needs its own pin; one pin for both is refused.
- Both stay off on remove.
- The switching delay is a bounded wait inside an op.
