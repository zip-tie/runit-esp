/**
 * @file vm_exec.c
 * @brief VM execution supervisor (vm_exec.h): schedules periodic/stepped passes, enforces program barriers, monitors
 * per-block watchdog stalls and coordinates state transitions.
 */

#include "vm_exec.h"
#include "kconfig/vm_core.h"
#include "esp_log.h"
#include "vm_errors.h"
#include "utils.h"
#include "board_deadline.h"
#include "board_timer.h"
#include "vm_block.h"
#include "vm_event.h"
#include "vm_events.h"
#include "vm_override.h"
#include "vm_retain.h"
#include "sys_actions.h"
#include "vm_stats.h"
#include "vm_store.h"


/** @brief Log tag for VM supervisor diagnostics. */
static const char* TAG = "vm_exec";

/* The task runs on U_CORE_APP so a tight pass cannot starve the radio on the other core: a late pass is a late pass, a
   late radio is a dropped connection. It is above the render task there: a pass has its time, a picture can wait. */

/** @brief Supervisor task handle and static stack. */
U_TASK_DEFINE(vm_exec_task_h, CONFIG_VM_EXEC_TASK_STACK);

/** @brief Supervisor runtime state, barriers, cancellation and latched fault status. */
static struct {
  volatile vm_run_mode_e mode;      /**< Active run mode */
  uint8_t span_depth;               /**< Current nested vm_exec_run_range() depth */
  vm_block_h current_block;         /**< Block currently executing on the pass */
  vm_span_t child_bounds;           /**< Allowed child span bounds for current_block */
  bool program_locked;              /**< True while loader/reset holds the program barrier */
  bool held;                        /**< True while no block may run, the mode kept (vm_exec_hold) */
  volatile bool pass_active;        /**< True while a pass is in flight */
  volatile bool cancel;             /**< Cancellation flag checked at block boundaries */
  bool stop_requested;              /**< Pending stop deferred until pass/lock release */
  TaskHandle_t pass_task;           /**< Task currently executing vm_exec_pass() */
  vm_exec_fault_status_t fault;     /**< Latched critical fault snapshot */
  bool waiting;                     /**< True while blocked inside block_gate() */
  vm_run_mode_e resume;             /**< Mode restored by VM_EXEC_RESUME */
  volatile bool save_req;           /**< Pending retentive save requested for safe state */
  volatile bool fresh;              /**< The program starts from the beginning: the next pass clears every
                                         VM_BLK_RT_RAN */
  volatile vm_event_cause_e cause;  /**< Of the last mode change asked for (STATE's cause) */
  vm_run_mode_e published;          /**< Last VM_EV_STATE mode published (VM task only) */
} s_exec;

/** @brief Non-zero initial supervisor presets (kept out of .bss s_exec). */
static struct {
  uint16_t next_block;          /**< Next block index while paused in block_gate(), or UINT16_MAX */
  vm_run_mode_e selected;       /**< Operator-selected run mode (RUNNING, SCAN, BLOCK) */
  volatile uint16_t wd_quiet;   /**< Block index silenced after a watchdog report, or VM_ID_NONE */
} s_exec_preset = {.next_block = UINT16_MAX, .selected = VM_RUN_RUNNING, .wd_quiet = VM_ID_NONE};

/**
 * @brief Block watchdog state: `(seq << 16) | block_id` sampled periodically by a board timer.
 *
 * A block reported hung stays silenced (`s_exec_preset.wd_quiet`) until one of its calls finishes within the period or
 * the program starts again, preventing repeated reports on every pass.
 */
static struct {
  volatile uint32_t word;  /**< `(seq << 16) | block_index`; 0 = idle */
  uint16_t seq;            /**< Wrapping sequence counter (never 0) */
  board_timer_t timer;     /**< Periodic watchdog sampling timer */
  uint32_t last;           /**< Previously sampled `word` */
  bool reported;           /**< Sampler-owned flag preventing duplicate reports for one stall */
  volatile bool rearm;     /**< Set on start command so the next pass clears per-block reported flags */
} s_wd;

/** @brief Spinlock guarding s_exec mode, barrier and pass state. */
static portMUX_TYPE s_program_mux = portMUX_INITIALIZER_UNLOCKED;

/**
 * @brief Checks whether `mode` waits for operator stepping rather than running passes automatically.
 * @param[in] mode Run mode to check.
 * @return true for FROZEN, SCAN or BLOCK.
 */
static inline bool mode_waits(vm_run_mode_e mode) {
  return mode == VM_RUN_FROZEN || mode == VM_RUN_SCAN || mode == VM_RUN_BLOCK;
}

/** @brief Enters VM_RUN_STOPPED and clears stop/cancel flags (caller holds s_program_mux). */
static void enter_stopped_locked(void) {
  s_exec.mode = VM_RUN_STOPPED;
  s_exec.stop_requested = false;
  s_exec.cancel = false;
}

/**
 * @brief Applies an operator start mode and clears pending stop/cancel flags (caller holds s_program_mux).
 * @param[in] mode Target run mode.
 */
static void select_mode_locked(vm_run_mode_e mode) {
  s_exec.stop_requested = s_exec.cancel = false;
  s_exec_preset.selected = s_exec.mode = mode;
}

/** @brief Requests an immediate cancellation and enters STOPPED directly if quiescent (caller holds s_program_mux). */
static void request_stop_locked(void) {
  s_exec.stop_requested = true;
  s_exec.cancel = true;
  if (!s_exec.pass_active && !s_exec.program_locked) {
    enter_stopped_locked();
    s_exec.waiting = false;
    s_exec_preset.next_block = UINT16_MAX;
  }
}

/**
 * @brief Checks whether the calling task is currently inside vm_exec_pass().
 * @return true if this task owns the active pass.
 */
static bool caller_owns_active_pass(void) {
  TaskHandle_t caller = xTaskGetCurrentTaskHandle();
  U_CRITICAL_GUARD(&s_program_mux);
  return s_exec.pass_active && s_exec.pass_task == caller;
}

/**
 * @brief Takes the program barrier and asks the running pass to end at the next block boundary.
 * @param[out] out_previous The mode to restore.
 * @return true when the barrier is held, false while another task has it.
 */
static bool try_barrier(vm_run_mode_e* out_previous) {
  U_CRITICAL_GUARD(&s_program_mux);
  if (s_exec.program_locked) return false;
  s_exec.program_locked = true;
  *out_previous = s_exec.mode;
  s_exec.cancel = true;
  return true;
}

/**
 * @brief Checks that no pass is active, no task waits in block_gate() and nobody holds the blocks. Then the program is
 * stopped.
 * @return true when quiescent.
 */
static bool try_quiescent(void) {
  U_CRITICAL_GUARD(&s_program_mux);
  if (s_exec.pass_active || s_exec.waiting || s_exec.held) return false;
  s_exec.mode = VM_RUN_STOPPED;
  return true;
}

/** @brief Gives the barrier back without a change: the pass did not end in time. A stop asked for meanwhile holds. */
static void drop_barrier(void) {
  U_CRITICAL_GUARD(&s_program_mux);
  s_exec.program_locked = false;
  s_exec.cancel = s_exec.stop_requested;
}

/**
 * @brief ERR_VM_EXEC_BUSY with the block that is running.
 * @return The error, never NULL.
 */
static err_h busy_err(void) {
  const uint32_t running = s_wd.word;
  return ERR_NEW(ERR_VM_EXEC_BUSY, .block_idx = running != 0 ? (uint16_t)running : VM_ID_NONE,
                 .ms = CONFIG_VM_EXEC_LOCK_TIMEOUT_MS);
}

/* Cancel at a block boundary and wait for the stack to release all handles
   before the loader can replace the program. The caller/task check covers
   both the supervisor and a task executing vm_exec_pass() directly. A block
   that does not return (a device call it waits for) must not hold the caller,
   the router's task, for ever: the wait has a limit. */
err_h vm_exec_program_lock(vm_run_mode_e* out_previous) {
  ERR_CHECK(out_previous != NULL, ERR_NULL_PTR);
  if (caller_owns_active_pass()) {
    return ERR_NEW(ERR_VM_EXEC_SELF_BARRIER, .operation = 1);
  }

  board_deadline_t limit;
  board_deadline_arm(&limit, CONFIG_VM_EXEC_LOCK_TIMEOUT_MS);
  while (!try_barrier(out_previous)) {
    if (board_deadline_due(&limit)) return busy_err();
    vTaskDelay(1);
  }
  while (!try_quiescent()) {
    if (board_deadline_due(&limit)) {
      drop_barrier();
      return busy_err();
    }
    vTaskDelay(1);
  }
  return NULL;
}

/** @brief Wakes the supervisor from its wait for the next pass so a new mode takes effect immediately. */
static void wake_supervisor(void) {
  if (vm_exec_task_h != NULL) xTaskNotifyGive(vm_exec_task_h);
}

void vm_exec_program_unlock(vm_run_mode_e mode) {
  {
    U_CRITICAL_GUARD(&s_program_mux);
    if (s_exec.stop_requested || s_exec.fault.latched) {
      enter_stopped_locked();
    } else {
      s_exec.mode = mode;
      s_exec.cancel = false;
    }
    s_exec.program_locked = false;
  }
  wake_supervisor();
}

/**
 * @brief Takes the hold: from here on no pass begins and block_gate() lets none go on.
 * @return true when taken, false while another task holds the blocks or the program barrier.
 */
static bool try_hold(void) {
  U_CRITICAL_GUARD(&s_program_mux);
  if (s_exec.held || s_exec.program_locked) return false;
  s_exec.held = true;
  return true;
}

/** @brief Whether no block runs: no pass is active, or it is parked in block_gate(). */
static bool no_block_runs(void) {
  U_CRITICAL_GUARD(&s_program_mux);
  return !s_exec.pass_active || s_exec.waiting;
}

err_h vm_exec_hold(void) {
  if (caller_owns_active_pass()) {
    return ERR_NEW(ERR_VM_EXEC_SELF_BARRIER, .operation = 1);
  }
  board_deadline_t limit;
  board_deadline_arm(&limit, CONFIG_VM_EXEC_LOCK_TIMEOUT_MS);
  while (!try_hold()) {
    if (board_deadline_due(&limit)) return busy_err();
    vTaskDelay(1);
  }
  while (!no_block_runs()) {
    if (board_deadline_due(&limit)) {
      vm_exec_release();
      return busy_err();
    }
    vTaskDelay(1);
  }
  return NULL;
}

void vm_exec_release(void) {
  U_CRITICAL_GUARD(&s_program_mux);
  s_exec.held = false;
}

/**
 * @brief Publishes a fresh watchdog token when entering block `blk_id`.
 * @param[in] blk_id Block index about to execute.
 */
static __always_inline void wd_enter(uint16_t blk_id) {
  if (++s_wd.seq == 0) ++s_wd.seq;  // block 0 must never publish the idle sentinel
  s_wd.word = ((uint32_t)s_wd.seq << 16) | blk_id;
}

/** @brief Clears the watchdog token upon leaving a block or pausing. */
static __always_inline void wd_leave(void) {
  s_wd.word = 0;
}

/**
 * @brief Watchdog sampler callback (timers task): reports ERR_VM_EXEC_BLOCK_HUNG and VM_EV_HUNG if the same token
 * persists across two consecutive ticks.
 * @param[in] arg Unused.
 */
static void wd_sample(void* arg) {
  (void)arg;
  uint32_t cur = s_wd.word;
  if (cur != s_wd.last) s_wd.reported = false;
  if (cur != 0 && cur == s_wd.last && !s_wd.reported) {
    s_wd.reported = true;
    const uint16_t blk = (uint16_t)(cur & 0xFFFFu);
    if (blk != s_exec_preset.wd_quiet) {
      s_exec_preset.wd_quiet = blk;
      err_report(ERR_NEW(ERR_VM_EXEC_BLOCK_HUNG, .block_idx = blk, .ms = CONFIG_VM_EXEC_BLOCK_WD_MS));
      err_report(SYS_EVENT_PUBLISH_DEFER(VM_EV_HUNG, 0, blk, .block = blk));
    }
  }
  s_wd.last = cur;
}

void vm_exec_report(err_h chain) {
  const uint32_t timed = s_wd.word;
  wd_leave();
  err_report(chain);
  if (timed) wd_enter((uint16_t)timed);
}

/**
 * @brief Clears per-block reported flags and watchdog quiet state at the start of a pass after a start command, and what
 * says that a block ran, when the program starts from the beginning.
 */
static void rearm(void) {
  const uint8_t clear = VM_BLK_RT_REPORTED | (s_exec.fresh ? VM_BLK_RT_RAN : 0u);
  s_wd.rearm = false;
  s_exec.fresh = false;
  s_exec_preset.wd_quiet = VM_ID_NONE;
  for (uint16_t i = 0; i < g_vm_store.reg[VM_REG_BLK].count; i++) {
    vm_block_h b = vm_block_get_by_id(i);
    if (b) b->cfg.rt &= (uint8_t)~clear;
  }
}

/** @brief Registered sample/reset hook pairs (added at startup, invoked on pass end and program reset). */
static vm_exec_hooks_t s_hooks[VM_EXEC_HOOKS_MAX];
/** @brief Number of registered hook entries in s_hooks. */
static uint32_t s_hooks_n;

err_h vm_exec_add_hooks(vm_exec_hooks_t hooks) {
  ERR_CHECK(s_hooks_n < VM_EXEC_HOOKS_MAX, ERR_FULL, .max = VM_EXEC_HOOKS_MAX);
  s_hooks[s_hooks_n++] = hooks;
  return NULL;
}

void vm_exec_hooks_reset(void) {
  for (uint32_t i = 0u; i < s_hooks_n; i++) {
    if (s_hooks[i].reset != NULL) s_hooks[i].reset();
  }
}

/** @brief Closes the object-change pass window first, then invokes every module's `sample` hook. */
static void sample(void) {
  vm_obj_pass_close();
  for (uint32_t i = 0u; i < s_hooks_n; i++) {
    if (s_hooks[i].sample != NULL) s_hooks[i].sample();
  }
}

// Records are queued on the router, never run on this task (vm_exec.h).
err_h vm_exec_request_action(uint32_t id) {
  return sys_actions_request(id, false);
}

/* ==========================================================================
   The pass
   ========================================================================== */

/** @brief Reports any pending event-queue overflow once per drop streak outside block dispatch. */
static void report_event_overflow(void) {
  err_h e = vm_event_take_overflow();
  if (unlikely(e != NULL)) err_report(e);
}

VM_HOT bool vm_exec_cancelled(void) {
  return s_exec.cancel;
}

/**
 * @brief Pauses execution at block `id` when frozen, single-stepping or held, preserving the C stack (including FOR
 * iterators) and excluding operator wait time from both the watchdog and the program clock.
 * @param[in] id Block index about to execute.
 * @return true to execute block `id`, false if cancelled.
 */
static VM_HOT bool block_gate(uint16_t id) {
  // Fast path: in normal continuous run or single-pass step, do not acquire spinlock
  const vm_run_mode_e mode = s_exec.mode;
  if (likely((mode == VM_RUN_RUNNING || mode == VM_RUN_STEP) && !s_exec.cancel)) {
    return true;
  }

  wd_leave();
  const uint64_t wait_t0 = vm_clock_us();
  bool sampled = false;
  portENTER_CRITICAL(&s_program_mux);
  while (s_exec.held || (!s_exec.cancel && mode_waits(s_exec.mode))) {
    s_exec.waiting = true;
    s_exec_preset.next_block = id;
    portEXIT_CRITICAL(&s_program_mux);
    /* Block mode: the operator is stepping, so what the block before this one did is sent now, once per stop, rather than at the end
       of the pass (the pass sample sends only what changed since). This task is the pass: sampling here does not run beside it. */
    if (!sampled && s_exec_preset.selected == VM_RUN_BLOCK) {
      sampled = true;
      sample();
    }
    vTaskDelay(1);
    portENTER_CRITICAL(&s_program_mux);
  }
  const bool run = !s_exec.cancel;
  if (run && s_exec.mode == VM_RUN_BLOCK_STEP) s_exec.mode = VM_RUN_BLOCK;
  s_exec.waiting = false;
  s_exec_preset.next_block = UINT16_MAX;
  portEXIT_CRITICAL(&s_program_mux);
  vm_clock_hold_add(vm_clock_us() - wait_t0);  // waiting for the operator is not program time
  return run;
}

/**
 * @brief Dispatches block `b` via `fn`, updates profiling stats and enforces `b->cfg.on_error`.
 * @param[in,out] b  Block handle.
 * @param[in]     fn Block run function.
 */
static VM_HOT void run_block(vm_block_h b, vm_block_fn fn) {
  // per-call bits only; VM_BLK_RT_SPAN_BAD and anything sticky survives
  b->cfg.rt &= (uint8_t)~VM_BLK_RT_PER_CALL;

#if CONFIG_VM_PASS_PROFILE
  const uint64_t block_t0 = vm_clock_us();
#endif
  fn(b);
#if CONFIG_VM_PASS_PROFILE
  vm_stats_block(b->cfg.block_idx, b->cfg.block_type, (uint32_t)(vm_clock_us() - block_t0));
#endif

  /* cfg.on_error:
     STOP publishes a false ENO, so everything downstream self-skips. CONTINUE
     leaves the flow below untouched, and the error is already on its way to
     the handler either way.

     This has to be out here rather than in the block, because by the time a
     body knows it failed it may already have published and returned. The
     outputs are *not* retracted: whatever the block wrote is what it computed,
     and the flow being stopped is what keeps anything from acting on it. */
  if (unlikely(vm_block_failed(b))) {
    if (b->cfg.on_error == VM_BLK_ERR_STOP) vm_block_set_eno(b, false);
  } else {
    b->cfg.rt &= (uint8_t)~VM_BLK_RT_REPORTED;  // a call that passed ends the episode
  }
  b->cfg.rt |= VM_BLK_RT_RAN;
}

VM_HOT void vm_exec_run_range(uint16_t start, uint16_t end) {
  // Reject self-recursion and range escapes before any nested block can act
  if (s_exec.current_block &&
      (start != s_exec.child_bounds.start || end <= start || end > s_exec.child_bounds.end)) {
    vm_block_mark_failed(s_exec.current_block);
    vm_block_report_bad_span(s_exec.current_block, start, end);
    return;
  }
  if (unlikely(s_exec.span_depth >= CONFIG_VM_EXEC_MAX_SPAN_DEPTH)) {
    if (s_exec.current_block) vm_block_mark_failed(s_exec.current_block);
    err_report(ERR_NEW(ERR_VM_EXEC_SPAN_DEPTH, .block_idx = start, .depth = CONFIG_VM_EXEC_MAX_SPAN_DEPTH));
    return;
  }
  s_exec.span_depth++;
  vm_block_h outer_block = s_exec.current_block;
  const vm_span_t outer_bounds = s_exec.child_bounds;
  const uint32_t outer_wd = s_wd.word;

  for (uint16_t i = start; i < end;) {
    vm_block_h b = vm_block_get_by_id(i);
    if (unlikely(!b)) {
      i++;
      continue;
    }

    if (!block_gate(i)) break;  // cancelled
    s_exec.current_block = b;
    s_exec.child_bounds = (vm_span_t){(uint16_t)(i + 1), end};
    const bool quiet = unlikely(s_exec_preset.wd_quiet == i);  // only a block reported hung is timed here
    const uint64_t call_t0 = quiet ? vm_clock_us() : 0;
    wd_enter(i);
    run_block(b, vm_block_type_of(b->cfg.block_type)->run);  // the load refused an unknown type
    wd_leave();
    if (quiet && vm_clock_us() - call_t0 < (uint64_t)CONFIG_VM_EXEC_BLOCK_WD_MS * 1000u) {
      s_exec_preset.wd_quiet = VM_ID_NONE;  // its episode is over
      err_report(SYS_EVENT_PUBLISH_DEFER(VM_EV_RECOVERED, 0, i, .block = i));
    }

    uint16_t next = (uint16_t)(i + 1);

    // Span owner claimed the following range; advance walk past the span
    if (unlikely(b->cfg.rt & VM_BLK_RT_SPAN)) {
      const vm_span_t* sp = vm_block_get_span(b);
      if (likely(sp && sp->start == next && sp->end > sp->start && sp->end <= end)) {
        next = sp->end;
      } else {
        vm_block_report_bad_span(b, sp ? sp->start : 0, sp ? sp->end : 0);
      }
    }

    i = next;
  }

  s_exec.span_depth--;
  s_exec.current_block = outer_block;
  s_exec.child_bounds = outer_bounds;
  /* Returning from a body is progress: resume timing the owner with a fresh
     token, rather than making repeated visits look like one stalled call. */
  if (outer_wd && !vm_exec_cancelled()) wd_enter((uint16_t)outer_wd);
}

VM_HOT void vm_exec_pass(void) {
  TaskHandle_t pass_task = xTaskGetCurrentTaskHandle();
  {
    U_CRITICAL_GUARD(&s_program_mux);
    /* STOPPED parks the supervisor, but vm_exec_pass() is also the explicit
       synchronous/manual execution entry point used by bring-up and tests.
       A pending stop closes that exception until a new mode is selected. */
    bool stopped_holds_caller =
        s_exec.mode == VM_RUN_STOPPED &&
        (s_exec.stop_requested || s_exec.fault.latched || (vm_exec_task_h && pass_task == vm_exec_task_h));
    if (s_exec.fault.latched || s_exec.program_locked || s_exec.held || s_exec.pass_active || stopped_holds_caller ||
        mode_waits(s_exec.mode)) {
      return;
    }
    s_exec.pass_active = true;
    s_exec.pass_task = pass_task;
  }
  const uint64_t t0 = vm_clock_us();
  vm_clock_pass_start(t0, s_exec_preset.selected != VM_RUN_RUNNING);
  vm_stats_pass_begin(t0);
  if (s_wd.rearm) rearm();

  /* Events, like the clock, are latched once for the whole pass: what this
     drain pulls out of the queue is what every block sees, start to finish. */
  vm_event_drain();
  vm_override_drain();

  report_event_overflow();
  vm_stats_phase_end(VM_PH_EVENTS);
  vm_exec_run_range(0, g_vm_store.reg[VM_REG_BLK].count);
  vm_stats_phase_end(VM_PH_BLOCKS);

  // Order within pass: execute blocks -> sample subscriptions -> retained values
  bool completed = !vm_exec_cancelled();
  if (completed) sample();
  vm_stats_phase_end(VM_PH_SAMPLE);
  if (completed) vm_retain_on_pass(t0 / 1000u);  // retention runs on the real clock, not program time
  vm_stats_phase_end(VM_PH_RETAIN);
  const uint64_t t_end = vm_clock_us();

  {
    U_CRITICAL_GUARD(&s_program_mux);
    if (!s_exec.program_locked && s_exec.mode == VM_RUN_STEP) {
      s_exec.mode = VM_RUN_FROZEN;
      s_exec.resume = VM_RUN_SCAN;
    }
    if (completed && s_exec.mode == VM_RUN_FROZEN && s_exec.resume == VM_RUN_STEP) s_exec.resume = VM_RUN_SCAN;
    if (completed && s_exec.mode == VM_RUN_FROZEN && s_exec.resume == VM_RUN_BLOCK_STEP) s_exec.resume = VM_RUN_BLOCK;
    // Empty programs also consume one NEXT. No dispatch means no gate did it.
    if (s_exec.mode == VM_RUN_BLOCK_STEP) s_exec.mode = VM_RUN_BLOCK;
    s_exec.pass_task = NULL;
    s_exec.pass_active = false;
    /* Publish STOPPED only after the pass no longer owns VM handles. Readers of
       the lock-free mode accessor can therefore treat STOPPED as quiescent. */
    if (!s_exec.program_locked && s_exec.stop_requested) enter_stopped_locked();
  }

  vm_stats_pass_end(completed, (uint32_t)(t_end - t0));  // also the periodic log line
}

/* ==========================================================================
   The task
   ========================================================================== */

/**
 * @brief Captures retained values under the program barrier on the VM task (requested for safe state).
 */
static void save_retained(void) {
  s_exec.save_req = false;
  vm_run_mode_e previous;
  err_h err = vm_exec_program_lock(&previous);
  if (err != NULL) {
    err_report(err);
    return;
  }
  vm_retain_save_stopped();
  vm_exec_program_unlock(previous);
}

/**
 * @brief Publishes VM_EV_STATE when the externally visible mode changes (STEP -> SCAN, BLOCK_STEP -> BLOCK), consuming
 * `s_exec.cause`.
 * @param[in] mode Current supervisor mode.
 */
static void publish_state(vm_run_mode_e mode) {
  if (mode == VM_RUN_STEP) mode = VM_RUN_SCAN;
  if (mode == VM_RUN_BLOCK_STEP) mode = VM_RUN_BLOCK;
  if (mode == s_exec.published) return;
  s_exec.published = mode;
  const vm_event_cause_e cause = s_exec.cause;
  s_exec.cause = VM_EVENT_CAUSE_COMMAND;
  err_report(SYS_EVENT_PUBLISH_DEFER(VM_EV_STATE, 0, (uint16_t)mode, .cause = cause));
}

/**
 * @brief VM supervisor task loop: paces periodic passes at `VM_CLOCK_PASS_MS * slowdown`, yields on overrun, handles
 * stepped modes and wakes immediately on mode changes.
 * @param[in] arg Unused.
 */
static void vm_exec_task(void* arg) {
  (void)arg;
  for (;;) {
    vm_run_mode_e mode = vm_exec_mode();
    publish_state(mode);
    if (mode == VM_RUN_STOPPED || mode_waits(mode)) {
      if (s_exec.save_req) save_retained();
      vm_clock_hold_begin();  // not running passes: this time doesn't count for the program
      (void)ulTaskNotifyTake(pdTRUE, MSEC(10));
      continue;
    }
    vm_clock_hold_end();

    const TickType_t start = xTaskGetTickCount();
    vm_exec_pass();

    const TickType_t period = mode == VM_RUN_RUNNING ? MSEC((uint32_t)VM_CLOCK_PASS_MS * vm_clock_slowdown()) : 1u;
    TickType_t next = start + period;
    TickType_t now = xTaskGetTickCount();
    if ((TickType_t)(next - now) - 1u >= period) next = now + 1u;  // overran: one tick, then start over from here
    while (vm_exec_mode() == mode && (TickType_t)(next - now) - 1u < period) {
      (void)ulTaskNotifyTake(pdTRUE, next - now);
      now = xTaskGetTickCount();
    }
  }
}

err_h vm_exec_start(void) {
  if (vm_exec_task_h != NULL) return NULL;  // idempotent

  board_timer_init(&s_wd.timer, wd_sample, NULL);
  board_timer_start(&s_wd.timer, CONFIG_VM_EXEC_BLOCK_WD_MS);

  U_TASK_START(vm_exec_task_h, vm_exec_task, NULL, CONFIG_VM_EXEC_TASK_PRIO, U_CORE_APP);

  ESP_LOGD(TAG, "supervisor started");
  return NULL;
}

void vm_exec_request_stop(void) {
  {
    U_CRITICAL_GUARD(&s_program_mux);
    request_stop_locked();
  }
  wake_supervisor();
}

void vm_exec_request_retain_save(void) {
  s_exec.save_req = true;
}

void vm_exec_note_cause(vm_event_cause_e cause) {
  s_exec.cause = cause;
}

void vm_exec_fault_latch(uint16_t device_id) {
  s_exec.cause = VM_EVENT_CAUSE_FAULT;
  {
    U_CRITICAL_GUARD(&s_program_mux);
    if (!s_exec.fault.latched) s_exec.fault = (vm_exec_fault_status_t){.latched = true, .device_id = device_id};
    request_stop_locked();
  }
  wake_supervisor();
}

vm_exec_fault_status_t vm_exec_fault_status(void) {
  U_CRITICAL_GUARD(&s_program_mux);
  return s_exec.fault;
}

err_h vm_exec_fault_acknowledge(void) {
  bool valid = false;
  vm_run_mode_e mode = 0;
  {
    U_CRITICAL_GUARD(&s_program_mux);
    valid = s_exec.mode == VM_RUN_STOPPED && !s_exec.pass_active && !s_exec.waiting && !s_exec.program_locked;
    if (valid) s_exec.fault = (vm_exec_fault_status_t){0};
    mode = s_exec.mode;
  }
  if (!valid) return ERR_NEW(ERR_VM_EXEC_CONTROL, .command = VM_EXEC_ACK_FAULT, .mode = mode);
  return NULL;
}

vm_run_mode_e vm_exec_mode(void) {
  return s_exec.mode;
}

vm_exec_status_t vm_exec_status(void) {
  U_CRITICAL_GUARD(&s_program_mux);
  return (vm_exec_status_t){s_exec.mode, s_exec_preset.next_block, s_exec.pass_active, s_exec.waiting,
                            s_exec.stop_requested};
}

/**
 * @brief What a start does before the first pass: after a load the stored retained values go in (a failed restore is
 * reported and the program starts anyway), and the blocks' reports start afresh. From the beginning, the events from
 * before are dropped and every block is told that it runs for the first time.
 * @param[in] fresh The program starts from the beginning (it was stopped, or goes back to the start).
 */
static void prepare_start(bool fresh) {
  err_report(vm_retain_restore());
  if (fresh) {
    vm_event_clear();
    s_exec.fresh = true;
  }
  s_wd.rearm = true;
}

err_h vm_exec_control(vm_exec_command_e command) {
  if (command == VM_EXEC_ACK_FAULT) return vm_exec_fault_acknowledge();

  const vm_exec_fault_status_t fault = vm_exec_fault_status();
  if (fault.latched) {
    return ERR_NEW(ERR_VM_EXEC_FAULT_LATCHED, .device_id = fault.device_id);
  }

  if (command == VM_EXEC_RESET_TO_START) {
    vm_run_mode_e previous;
    ERR_TRY(vm_exec_program_lock(&previous));
    prepare_start(true);
    s_exec.cause = VM_EVENT_CAUSE_COMMAND;
    s_exec.resume = s_exec_preset.selected;
    vm_exec_program_unlock(s_exec_preset.selected == VM_RUN_RUNNING ? VM_RUN_FROZEN : s_exec_preset.selected);
    return NULL;
  }
  if (command == VM_EXEC_NORMAL_MODE || command == VM_EXEC_SCAN_MODE || command == VM_EXEC_BLOCK_MODE) {
    prepare_start(vm_exec_mode() == VM_RUN_STOPPED);
  }

  bool valid = false;
  vm_run_mode_e mode = 0;
  {
    U_CRITICAL_GUARD(&s_program_mux);
    valid = !s_exec.program_locked && !(s_exec.stop_requested && s_exec.pass_active);
    if (valid) switch (command) {
      case VM_EXEC_SCAN_MODE:
        select_mode_locked(VM_RUN_SCAN);
        break;
      case VM_EXEC_BLOCK_MODE:
        select_mode_locked(VM_RUN_BLOCK);
        break;
      case VM_EXEC_NORMAL_MODE:
        select_mode_locked(VM_RUN_RUNNING);
        break;
      case VM_EXEC_ONCE:
        valid = s_exec_preset.selected == VM_RUN_SCAN && (s_exec.mode == VM_RUN_SCAN || s_exec.mode == VM_RUN_FROZEN);
        if (valid) s_exec.mode = VM_RUN_STEP;
        break;
      case VM_EXEC_NEXT:
        valid = s_exec_preset.selected == VM_RUN_BLOCK && s_exec.mode == VM_RUN_BLOCK &&
                (!s_exec.pass_active || s_exec.waiting);
        if (valid) s_exec.mode = VM_RUN_BLOCK_STEP;
        break;
      case VM_EXEC_PAUSE:
        // A stopped program has nothing to pause, and frozen it could be resumed without a start.
        if (s_exec.mode != VM_RUN_FROZEN && s_exec.mode != VM_RUN_STOPPED) {
          s_exec.resume = s_exec.mode;
          s_exec.mode = VM_RUN_FROZEN;
        }
        break;
      case VM_EXEC_RESUME:
        if (s_exec.mode == VM_RUN_FROZEN) s_exec.mode = s_exec.resume;
        break;
      default:
        valid = false;
        break;
    }
    mode = s_exec.mode;
    if (valid) s_exec.cause = VM_EVENT_CAUSE_COMMAND;  // a refused command changes nothing, so it causes nothing
  }
  if (!valid) return ERR_NEW(ERR_VM_EXEC_CONTROL, .command = (uint8_t)command, .mode = mode);
  wake_supervisor();
  return NULL;
}

void vm_exec_reset(void) {
  vm_event_reset();
  vm_override_reset();
  s_exec.span_depth = 0;
  s_exec.current_block = NULL;
  s_exec.child_bounds = (vm_span_t){0, 0};
  {
    U_CRITICAL_GUARD(&s_program_mux);
    s_exec.waiting = false;
    s_exec_preset.next_block = UINT16_MAX;
    s_exec_preset.selected = VM_RUN_RUNNING;
    s_exec.resume = VM_RUN_STOPPED;
    s_exec.stop_requested = false;
    s_exec.pass_task = NULL;
  }
  wd_leave();  // sampler history stays owned by the timer task
  s_exec_preset.wd_quiet = VM_ID_NONE;  // an index of the old program
  vm_clock_reset();
  vm_exec_reset_stats();
}
