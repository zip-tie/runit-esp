# timer

The board's timers: run code later or periodically. Code uses these, never a platform timer of its own, so the platform changes in one place and host tests can drive time.

## Logic
- A timer lives in its owner's struct: no table, so no capacity limit and no errors.
- All ordinary callbacks run one after another in one timers' task, never in an ISR. A slow callback (I2C) only delays the other ordinary timers.
- Safety timers (the sessions' dead-man) run the same way in a task of their own with a higher priority, so no slow callback delays them.
- Fairness: of the timers that are due, the one that has waited longest runs first.
- A callback that runs late skips the periods it missed; they do not run in a burst.
- Starting with the same period keeps the phase, so a driver may start its timer on every step.

## Flow
1. The task picks the due timer that has waited longest.
2. Under the lock it sets the timer's next time (or removes a one-shot), then calls the callback without the lock.
3. It looks at the list again, because a callback may have started or stopped timers.
4. With nothing due it sleeps until the nearest timer; starting a timer wakes it.

## Constraints
- After a stop no new call starts, but a call already running ends normally. An owner that can go away (a device) passes an id as the context, not a pointer.
- An ordinary callback may block on I/O, but never sleeps and never waits long for a lock. A safety callback waits for nothing.
- A late callback skips periods, so time is never measured by counting calls: whoever needs it reads the clock.
