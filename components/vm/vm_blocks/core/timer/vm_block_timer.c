/**
 * @file vm_block_timer.c
 * @brief The TIMER block (VM_BLK_TIMER): IEC TON, TOF and TP timers (with optional output inversion).
 */
#include <string.h>
#include "vm_blocks.h"
#include "vm_time_unit.h"
#include "vm_exec.h"

/*
 *           -------------
 *  ->EN     |   TIMER   | ->ENO
 *  ->PT     | (TON/TOF/ | ->ET
 *  ->RESET  |    TP)    |
 *           -------------
 *
 *  VM_BLK_TIMER -- IEC standard timer (TON, TOF, TP, plus inverted variants).
 *  Computes the output Q (published as ENO) and elapsed time ET from the enable EN (the timer's input) and preset duration PT.
 *  Time base is load-configurable: ms (0), s (1), min (2), hr (3).
 *  RESET holds the timer at its start while it is on: ET 0, Q off (inverted: on). Then TON counts anew, a TOF or TP that
 *  was running is over, and a TP waits for the next rise of EN. Unwired it reads false.
 */

/** @brief Operating mode of a TIMER block. */
typedef enum vm_timer_mode_e : uint8_t {
  VM_TIMER_TON      = 0,  /**< The output turns on after the preset time */
  VM_TIMER_TOF      = 1,  /**< The output turns off after the preset time */
  VM_TIMER_TP       = 2,  /**< The output is on for the preset time */
  VM_TIMER_TON_INV  = 3,  /**< On-delay with the output inverted */
  VM_TIMER_TOF_INV  = 4,  /**< Off-delay with the output inverted */
  VM_TIMER_TP_INV   = 5,  /**< Pulse with the output inverted */
  VM_TIMER_MODE_CNT = 6,
} vm_timer_mode_e;

/** @brief Option and runtime state flags for vm_block_timer_data_t::flags. */
typedef enum vm_timer_flag_e : uint8_t {
  VM_TIMER_F_INITIALIZED = 1u << 0,  /**< At least one scan has executed */
  VM_TIMER_F_RUNNING     = 1u << 1,  /**< Timer is actively counting */
  VM_TIMER_F_PREV_IN     = 1u << 2,  /**< Enable state on the previous scan */
  VM_TIMER_F_INVERTED    = 1u << 3,  /**< Invert Q output (app-configured) */
} vm_timer_flag_e;

/** @brief The state of a TIMER block: mode, time base, preset and start timestamp. */
typedef struct __attribute__((aligned(8))) {
  vm_timer_mode_e mode;       /**< Timer behavior: on-delay, off-delay or pulse, and their inverted versions */
  vm_timer_flag_e flags;      /**< Option/runtime bits; only VM_TIMER_F_INVERTED (0x08) is set by the app */
  vm_timer_unit_e time_base;  /**< Unit of the preset and of the elapsed time */
  uint8_t  _pad;              /**< Padding */
  uint32_t pt;                /**< Preset time constant used while PT pin is unwired */
  uint64_t start_ms;          /**< Program timestamp (ms) when timing started */
} vm_block_timer_data_t;

_Static_assert(sizeof(vm_block_timer_data_t) == 16, "vm_block_timer_data_t must be 16 bytes");
_Static_assert(offsetof(vm_block_timer_data_t, time_base) == 2, "time_base must be at offset 2");
_Static_assert(offsetof(vm_block_timer_data_t, pt) == 4, "pt must be at offset 4");
_Static_assert(offsetof(vm_block_timer_data_t, start_ms) == 8, "start_ms must be at offset 8");

/**
 * @brief Initializes timer configuration in block custom data with millisecond units.
 * @param[out] buffer   Destination buffer of sizeof(vm_block_timer_data_t).
 * @param[in]  mode     Timer mode (vm_timer_mode_e).
 * @param[in]  pt       Preset time in milliseconds.
 * @param[in]  inverted true to invert the Q output.
 */
static inline void vm_block_timer_init_data(void* buffer, vm_timer_mode_e mode, uint32_t pt, bool inverted) {
  const vm_block_timer_data_t data = {
      .mode = (uint8_t)mode,
      .time_base = (uint8_t)VM_TIMER_UNIT_MS,
      .pt = pt,
      .flags = inverted ? VM_TIMER_F_INVERTED : 0,
  };
  memcpy(buffer, &data, sizeof(data));
}

/** @brief The inputs of the TIMER block. */
typedef enum vm_in_timer_e {
  VM_IN_TIMER_PT    = 0,  /**< The preset time, in the chosen time unit */
  VM_IN_TIMER_RESET = 1,  /**< Holds the timer at its start while on */
} vm_in_timer_e;

/** @brief The outputs of the TIMER block. */
typedef enum vm_out_timer_e {
  VM_OUT_TIMER_ET = 0,  /**< Time elapsed, in the chosen time unit */
} vm_out_timer_e;

#include <string.h>

/**
 * @brief The time since `d->start_ms`, clamped at the preset `pt`, and whether the preset has elapsed.
 * @param[in]  d   Timer state.
 * @param[in]  pt  Preset time in `d->time_base` units.
 * @param[in]  now Current program time in milliseconds.
 * @param[out] et  Elapsed time in `d->time_base` units.
 * @return true when elapsed >= pt.
 */
static bool vm_timer_elapsed(const vm_block_timer_data_t* d, uint32_t pt, uint64_t now, uint32_t* et) {
  const uint64_t scale = vm_timer_unit_scale_ms(d->time_base);
  const uint64_t pt_ms_total = (uint64_t)pt * scale;
  const uint64_t elapsed = now >= d->start_ms ? now - d->start_ms : 0;
  if (elapsed >= pt_ms_total) {
    *et = pt;
    return true;
  }
  *et = (uint32_t)(elapsed / scale);
  return false;
}

/**
 * @brief Starts the timer running from timestamp `now`.
 * @param[in,out] d   Timer state.
 * @param[in]     now Current program time in milliseconds.
 */
static void vm_timer_start(vm_block_timer_data_t* d, uint64_t now) {
  d->flags |= VM_TIMER_F_RUNNING;
  d->start_ms = now;
}

/**
 * @brief Pure IEC timer state transition (TON/TOF/TP + inversion): no accessors, outputs, clock reads or diagnostics.
 * @param[in,out] d      Timer state.
 * @param[in]     in_val Current enable state.
 * @param[in]     reset  Holds the timer at its start.
 * @param[in]     pt     Preset time in `d->time_base` units.
 * @param[in]     now    Current program time in milliseconds.
 * @param[out]    et     Elapsed time ET in `d->time_base` units.
 * @return Resulting Q state (after optional inversion).
 */
static bool vm_timer_step(vm_block_timer_data_t* d, bool in_val, bool reset, uint32_t pt, uint64_t now,
                          uint32_t* et) {
  const bool first_scan = !(d->flags & VM_TIMER_F_INITIALIZED);
  const bool prev_in = (d->flags & VM_TIMER_F_PREV_IN) != 0;
  bool q = false;
  *et = 0;

  // Preserve wire aliases: an inverted mode and the inversion flag combine by XOR.
  const uint8_t base_mode = d->mode % 3u;
  const bool invert = (d->mode >= VM_TIMER_TON_INV) != ((d->flags & VM_TIMER_F_INVERTED) != 0);

  if (reset) d->flags &= ~VM_TIMER_F_RUNNING;

  switch (reset ? VM_TIMER_MODE_CNT : base_mode) {
    case VM_TIMER_TON: {
      if (in_val) {
        if (first_scan || !(d->flags & VM_TIMER_F_RUNNING)) {
          vm_timer_start(d, now);
        } else {
          (void)vm_timer_elapsed(d, pt, now, et);
        }
        q = (*et >= pt);
      } else {
        d->flags &= ~VM_TIMER_F_RUNNING;
        q = false;
      }
      break;
    }

    case VM_TIMER_TOF: {
      if (in_val) {
        d->flags &= ~VM_TIMER_F_RUNNING;
        q = true;
      } else {
        if (!first_scan && prev_in) {
          // 1 -> 0 transition: start off-delay timing
          vm_timer_start(d, now);
          q = (pt > 0);
        } else if (d->flags & VM_TIMER_F_RUNNING) {
          if (vm_timer_elapsed(d, pt, now, et)) {
            d->flags &= ~VM_TIMER_F_RUNNING;
            q = false;
          } else {
            q = true;
          }
        } else {
          *et = pt;
          q = false;
        }
      }
      break;
    }

    case VM_TIMER_TP: {
      if (!first_scan && !prev_in && in_val && !(d->flags & VM_TIMER_F_RUNNING)) {
        // 0 -> 1 rising edge trigger
        vm_timer_start(d, now);
        q = (pt > 0);
      } else if (d->flags & VM_TIMER_F_RUNNING) {
        if (vm_timer_elapsed(d, pt, now, et)) {
          d->flags &= ~VM_TIMER_F_RUNNING;
          q = false;
        } else {
          q = true;
        }
      } else {
        q = false;
      }
      break;
    }

    default:
      break;
  }

  // Record history
  d->flags |= VM_TIMER_F_INITIALIZED;
  if (in_val) {
    d->flags |= VM_TIMER_F_PREV_IN;
  } else {
    d->flags &= ~VM_TIMER_F_PREV_IN;
  }

  // Apply optional inversion
  if (invert) {
    q = !q;
  }

  return q;
}

/**
 * @brief Load-time check: timer mode and time base are in range.
 * @param[in] b The block.
 * @return true when the state is valid.
 */
static bool vm_verify_timer(vm_block_h b) {
  vm_block_timer_data_t d;
  memcpy(&d, vm_block_get_custom_data(b), sizeof(d));
  return d.mode < VM_TIMER_MODE_CNT && d.time_base < VM_TIMER_UNIT_CNT;
}

/**
 * @brief The TIMER run function: EN is the timer's input; disabled passes still step with `in_val = false` so TOF and
 * TP complete while TON resets. Drives ENO = Q and writes ET if wired.
 * @param[in] b The block.
 */
static VM_HOT void vm_blk_timer(vm_block_h b) {
  vm_block_timer_data_t state;
  memcpy(&state, vm_block_get_custom_data(b), sizeof(state));
  uint32_t pt = 0;
  bool reset = false;
  if (!vm_block_check(b, VM_BLOCK_GET_PARAM(pt, b, VM_IN_TIMER_PT, state.pt)) ||
      !vm_block_check(b, VM_BLOCK_GET_PARAM(reset, b, VM_IN_TIMER_RESET, false))) {
    // case when error or non activated
    vm_block_set_eno(b, false);
    return;
  }
  const uint64_t now = vm_now_ms();  // program time, latched at the top of the pass; never 0 inside a pass
  uint32_t et = 0;
  const bool q = vm_timer_step(&state, vm_block_is_enabled(b), reset, pt, now, &et);
  memcpy(vm_block_get_custom_data(b), &state, sizeof(state));
  vm_block_set_eno(b, q);
  if (b->cfg.q_cnt > VM_OUT_TIMER_ET) {
    BLOCK_CALL(VM_OBJ_SET_SCALAR(et, vm_block_get_outputs(b)[VM_OUT_TIMER_ET]), b);
  }
}

// Timer
VM_BLOCK_TYPE_DEFINE(VM_BLK_TIMER, 9, .run = vm_blk_timer, .check = vm_verify_timer, .max_in = 2, .max_q = 1,
                     .state_len = sizeof(vm_block_timer_data_t));
