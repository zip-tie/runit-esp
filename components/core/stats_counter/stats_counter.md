# stats_counter

A counter for what happens where nothing can be reported: an ISR, a publisher that may not wait, a queue that is full.

## Logic
- Whoever sees it happen only counts. One reader, usually the task of the queue, takes what is new since its last take and reports it, so many losses make one report with their number.
- What is counted is up to the module: lost items, lost bytes, faults.
- When to report, and what the report says, is the module's rule. Taking without reporting forgets what was counted.

## Constraints
- Any number of tasks and ISRs may count at once. Only one reader takes at a time.
- The count wraps. A take is right as long as fewer than 2^32 were counted since the one before.
- A counter that nobody takes from is not added: it tells no one anything.
