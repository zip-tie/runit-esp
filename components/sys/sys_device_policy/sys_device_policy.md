# sys_device_policy

Decides how the board reacts to errors on devices. It runs responses on a task of its own, so it adds no locking or response logic to the registry or to the reporting task.

## Logic

- Each device has an importance and one action for each severity level. An action can be none, a built-in response (suspend or reset), or a stored action.
- Admission: critical errors are always admitted. Other errors are admitted only when severity plus importance is above critical, so a more important device reacts to milder errors. Importance "none" ignores the device's errors and every cause below it.
- The policy follows the registry's events. A new device gets the default policy. A removal clears the policy only when the generation matches, so a stale event cannot erase the policy of a newer device.

## Flow

1. The app's error sink hands every chain to the policy on the reporting task, which walks it from the outermost node:
   - A critical error requests the safe state right there, at most once per chain, naming the device it belongs to, if any. The request never waits and does not go through the queue.
   - If a device in the chain has an action to run, the chain is serialized as a record and queued without blocking.
2. The policy task parses the record, walks it the same way and runs the actions.
   - Each device's first node counts. Its severity is the severity of the chain from that node down.
   - The walk stops at the boundary of a remote board's error, because device IDs below it belong to another board.
3. A response that fails is reported as a fault-response error.

## Constraints

- No loops. Chains that contain a fault-response error, and errors reported by the policy task itself, are ignored. A stored action is not run again for a failure of its own step.
- When the queue is full, the actions are dropped (never the safe state) and a fault-response error is reported.
- A record that is too small loses its innermost nodes, which can change which action runs.
- The policy task runs above the event and router work tasks.
