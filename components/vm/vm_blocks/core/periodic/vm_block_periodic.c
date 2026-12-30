/**
 * @file vm_block_periodic.c
 * @brief The PERIODIC block (VM_BLK_PERIODIC): emits a one-pass ENO pulse every PERIOD while enabled.
 */
#include "vm_blocks.h"
#include "vm_time_unit.h"
#include "vm_exec.h"

/*
 *            -------------
 *  ->EN      |           | ->ENO
 *  ->PERIOD  | PERIODIC  |
 *            -------------
 *
 *  VM_BLK_PERIODIC -- "Every N": a one-pass pulse on ENO (the tick) every PERIOD
 *  while enabled. The root of a timed chain.
 *
 *  - The first tick is on the pass the block becomes enabled, then every PERIOD.
 *    Disabling stops it; enabling again restarts the phase. A PERIOD that gets
 *    shorter counts from now, so the rest of the old one is not waited for.
 *  - The deadline advances by exactly PERIOD, so the rate doesn't drift. A pass
 *    that arrives after the deadline ticks at once (late, not skipped).
 *  - Never more than one tick per pass: ticks a slow pass missed entirely are
 *    dropped, not burst. Dropping is reported once per overrun episode
 *    (ERR_VM_PERIODIC_OVERRUN) and re-armed by the next on-time tick. The pass
 *    (10 ms floor) is the resolution: a shorter PERIOD overruns every pass.
 *  - Time is program time (vm_now_ms): a pause, a stop or stepping doesn't count, so
 *    resuming never reports the ticks that "passed" meanwhile as dropped.
 *  - PERIOD comes from the pin, or from custom_data when the pin is unwired, in
 *    `time_base` units. A PERIOD of 0 from the pin pauses ticking.
 */

/** @brief Option and runtime flags for vm_block_periodic_data_t::flags. */
typedef enum vm_periodic_flag_e : uint8_t {
  VM_PERIODIC_F_ARMED   = 1u << 0,  /**< Running: next_ms is valid */
  VM_PERIODIC_F_OVERRUN = 1u << 1,  /**< Current overrun episode already reported */
} vm_periodic_flag_e;

/** @brief The state of a PERIODIC block: configured period, time unit, flags and next tick deadline. */
typedef struct __attribute__((aligned(8))) {
  uint32_t period;            /**< Constant period used while PERIOD pin is unwired */
  vm_timer_unit_e time_base;  /**< Unit of the period */
  vm_periodic_flag_e flags;   /**< Runtime state */
  uint16_t _pad;              /**< Padding to 8-byte alignment */
  uint64_t next_ms;           /**< Program-time deadline (ms) for the next tick */
} vm_block_periodic_data_t;

_Static_assert(sizeof(vm_block_periodic_data_t) == 16, "vm_block_periodic_data_t must be 16 bytes");
_Static_assert(offsetof(vm_block_periodic_data_t, time_base) == 4, "time_base must be at offset 4");
_Static_assert(offsetof(vm_block_periodic_data_t, next_ms) == 8, "next_ms must be at offset 8");

/** @brief The inputs of the PERIODIC block. */
typedef enum vm_in_periodic_e {
  VM_IN_PERIODIC_PERIOD = 0,  /**< Time between pulses, in the chosen time unit; 0 pauses */
} vm_in_periodic_e;

#include <string.h>

/**
 * @brief Load-time check: time_base is valid and a non-zero period constant is given when PERIOD is unwired.
 * @param[in] b The block.
 * @return true when the state is valid.
 */
static bool vm_verify_periodic(vm_block_h b) {
  vm_block_periodic_data_t d;
  memcpy(&d, vm_block_get_custom_data(b), sizeof(d));
  if (d.time_base >= VM_TIMER_UNIT_CNT) return false;
  // An unwired PERIOD pin needs a real constant.
  if (!vm_block_optional_in(b, VM_IN_PERIODIC_PERIOD) && d.period == 0) return false;
  return true;
}

/**
 * @brief Pure state transition: advances the periodic deadline and reports any missed ticks.
 * @param[in,out] d         Periodic state.
 * @param[in]     period_ms Period in milliseconds (> 0).
 * @param[in]     now       Current program time (ms).
 * @param[out]    missed    Number of ticks skipped since the previous deadline.
 * @return true when this pass ticks.
 */
static bool vm_periodic_step(vm_block_periodic_data_t* d, uint64_t period_ms, uint64_t now, uint32_t* missed) {
  *missed = 0;
  if (!(d->flags & VM_PERIODIC_F_ARMED)) {
    d->flags |= VM_PERIODIC_F_ARMED;
    d->next_ms = now + period_ms;
    return true;
  }
  if (d->next_ms > now + period_ms) d->next_ms = now + period_ms;  // the period got shorter: not the rest of the old one
  if (now < d->next_ms) return false;

  d->next_ms += period_ms;
  if (d->next_ms <= now) {
    const uint64_t behind = (now - d->next_ms) / period_ms + 1u;
    d->next_ms += behind * period_ms;
    *missed = behind > UINT32_MAX ? UINT32_MAX : (uint32_t)behind;
  }
  return true;
}

/**
 * @brief The PERIODIC run function: enable-driven; sets ENO for one pass on each tick and reports overruns.
 * @param[in] b The block.
 */
static VM_HOT void vm_blk_periodic(vm_block_h b) {
  vm_block_periodic_data_t state;
  memcpy(&state, vm_block_get_custom_data(b), sizeof(state));

  if (!vm_block_is_enabled(b)) {
    state.flags &= (uint8_t)~(VM_PERIODIC_F_ARMED | VM_PERIODIC_F_OVERRUN);
    memcpy(vm_block_get_custom_data(b), &state, sizeof(state));
    vm_block_set_eno(b, false);
    return;
  }

  uint32_t period = state.period;
  if (!vm_block_check(b, VM_BLOCK_GET_PARAM(period, b, VM_IN_PERIODIC_PERIOD, state.period))) {
    vm_block_set_eno(b, false);
    return;
  }
  const uint64_t period_ms = (uint64_t)period * vm_timer_unit_scale_ms(state.time_base);
  if (period_ms == 0) {  // paused from the pin
    state.flags &= (uint8_t)~VM_PERIODIC_F_ARMED;
    memcpy(vm_block_get_custom_data(b), &state, sizeof(state));
    vm_block_set_eno(b, false);
    return;
  }

  const uint64_t now = vm_now_ms();  // program time, latched at the top of the pass; never 0 inside a pass
  uint32_t missed = 0;
  const bool tick = vm_periodic_step(&state, period_ms, now, &missed);

  if (missed) {
    /* Reported without marking the block failed: the tick itself is valid and
       on_error must not withdraw it. */
    if (!(state.flags & VM_PERIODIC_F_OVERRUN)) {
      state.flags |= VM_PERIODIC_F_OVERRUN;
      vm_exec_report(ERR_NEW(ERR_VM_PERIODIC_OVERRUN, .block_idx = b->cfg.block_idx, .missed = missed,
                      .period_ms = period_ms > UINT32_MAX ? UINT32_MAX : (uint32_t)period_ms));
    }
  } else if (tick) {
    state.flags &= (uint8_t)~VM_PERIODIC_F_OVERRUN;
  }
  memcpy(vm_block_get_custom_data(b), &state, sizeof(state));

  vm_block_set_eno(b, tick);
}

// Every
VM_BLOCK_TYPE_DEFINE(VM_BLK_PERIODIC, 13, .run = vm_blk_periodic, .check = vm_verify_periodic, .max_in = 1,
                     .state_len = sizeof(vm_block_periodic_data_t));
