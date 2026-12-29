/**
 * @file vm_stats.c
 * @brief Pass statistics and optional profiling implementation (vm_stats.h).
 */

#include "vm_stats.h"
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "kconfig/vm_core.h"
#include "vm_clock.h"
#include "vm_store.h"

/** @brief Pass counters written by the VM task and read lock-free by STATUS. */
static struct {
  volatile uint32_t pass_cnt;      /**< Completed pass count */
  volatile uint32_t last_pass_us;  /**< Wall duration of last completed pass (us) */
} s_stats;

uint32_t vm_exec_pass_count(void) {
  return s_stats.pass_cnt;
}

uint32_t vm_exec_last_pass_us(void) {
  return s_stats.last_pass_us;
}

void vm_exec_reset_stats(void) {
  s_stats.pass_cnt = 0;
  s_stats.last_pass_us = 0;
}

#if CONFIG_VM_PASS_PROFILE

/** @brief Log tag for pass profiling (matches supervisor tag). */
static const char* TAG = "vm_exec";

/** @brief The slowest blocks a log names. */
#define VM_PROFILE_TOP 4

/** @brief Single-writer pass profiling accumulators (VM task only, no lock required). */
static struct {
  uint64_t pass_start_us;  /**< Previous pass start timestamp (0 = none yet) */
  uint64_t mark_us;        /**< Timestamp at end of previous phase */
  uint32_t cycle_us;       /**< Start-to-start cycle period of last pass (us) */

  uint64_t win_start_us;   /**< Start of current reporting window (us) */
  uint32_t win_passes;     /**< Passes completed in current window */
  uint32_t win_max;        /**< Max pass duration in window (us) */
  uint64_t win_sum;        /**< Sum of pass durations in window (us) */

  uint32_t ph_sum[VM_PH_COUNT];          /**< Sum of phase durations in window (us) */
  uint32_t ph_max[VM_PH_COUNT];          /**< Max phase duration in window (us) */
  uint32_t blocks_min;                   /**< Min blocks-phase duration in window (us; 0 = none) */
  uint32_t blk_sum[CONFIG_VM_PASS_PROFILE_BLOCKS]; /**< Sum of durations per block (us) */
  uint32_t blk_max[CONFIG_VM_PASS_PROFILE_BLOCKS]; /**< Max duration per block (us) */
  uint32_t blk_runs[CONFIG_VM_PASS_PROFILE_BLOCKS];/**< Invocation count per block */
  uint8_t blk_type[CONFIG_VM_PASS_PROFILE_BLOCKS]; /**< Block type ID per block */
} s_prof;

void vm_stats_pass_begin(uint64_t t0_us) {
  if (s_prof.pass_start_us != 0) s_prof.cycle_us = (uint32_t)(t0_us - s_prof.pass_start_us);
  s_prof.pass_start_us = t0_us;
  s_prof.mark_us = t0_us;
}

void vm_stats_phase_end(vm_phase_e phase) {
  const uint64_t now = vm_clock_us();
  const uint32_t us = (uint32_t)(now - s_prof.mark_us);
  s_prof.mark_us = now;
  s_prof.ph_sum[phase] += us;
  if (us > s_prof.ph_max[phase]) s_prof.ph_max[phase] = us;
  if (phase == VM_PH_BLOCKS && (!s_prof.blocks_min || us < s_prof.blocks_min)) s_prof.blocks_min = us;
}

void vm_stats_block(uint16_t idx, uint8_t type, uint32_t us) {
  if (idx >= CONFIG_VM_PASS_PROFILE_BLOCKS) return;
  s_prof.blk_sum[idx] += us;
  if (us > s_prof.blk_max[idx]) s_prof.blk_max[idx] = us;
  s_prof.blk_runs[idx]++;
  s_prof.blk_type[idx] = type;
}

/**
 * @brief Logs three summary lines for the finished window: blocks phase, whole pass, and slowest blocks as
 * `#index(type) avg/max us`.
 */
static void log_window(void) {
  const uint32_t n = s_prof.win_passes;
  ESP_LOGI(TAG, "blocks us: min %u max %u avg %u", (unsigned)s_prof.blocks_min, (unsigned)s_prof.ph_max[VM_PH_BLOCKS],
           (unsigned)(s_prof.ph_sum[VM_PH_BLOCKS] / n));
  ESP_LOGI(TAG, "pass us: max %u avg %u (telemetry max %u), %u passes, cycle %u", (unsigned)s_prof.win_max,
           (unsigned)(s_prof.win_sum / n), (unsigned)s_prof.ph_max[VM_PH_SAMPLE], (unsigned)n, (unsigned)s_prof.cycle_us);

  char top[VM_PROFILE_TOP * 34 + 1];
  size_t used = 0;
  bool taken[CONFIG_VM_PASS_PROFILE_BLOCKS] = {0};
  const uint16_t cnt = g_vm_store.reg[VM_REG_BLK].count;
  const uint16_t block_cnt = cnt < CONFIG_VM_PASS_PROFILE_BLOCKS ? cnt : CONFIG_VM_PASS_PROFILE_BLOCKS;
  top[0] = '\0';
  for (int rank = 0; rank < VM_PROFILE_TOP; rank++) {
    int best = -1;
    for (int i = 0; i < block_cnt; i++) {
      if (!taken[i] && s_prof.blk_runs[i] && (best < 0 || s_prof.blk_sum[i] > s_prof.blk_sum[best])) best = i;
    }
    if (best < 0) break;
    taken[best] = true;
    used += (size_t)snprintf(top + used, sizeof(top) - used, "%s#%d(t%u) %u/%u", rank ? ", " : "", best,
                             (unsigned)s_prof.blk_type[best], (unsigned)(s_prof.blk_sum[best] / s_prof.blk_runs[best]),
                             (unsigned)s_prof.blk_max[best]);
    if (used >= sizeof(top)) break;
  }
  ESP_LOGI(TAG, "slowest avg/max: %s", top);
}

/**
 * @brief Accumulates pass duration and logs + resets counters once CONFIG_VM_PASS_PROFILE_PERIOD_S has elapsed.
 * @param[in] dur_us Completed pass duration in microseconds.
 */
static void profile_pass(uint32_t dur_us) {
  const uint64_t now_us = vm_clock_us();
  if (s_prof.win_start_us == 0) s_prof.win_start_us = now_us - dur_us;
  s_prof.win_passes++;
  s_prof.win_sum += dur_us;
  if (dur_us > s_prof.win_max) s_prof.win_max = dur_us;
  if (now_us - s_prof.win_start_us < CONFIG_VM_PASS_PROFILE_PERIOD_S * 1000000ull) return;
  log_window();
  s_prof.win_start_us = now_us;
  s_prof.win_passes = 0;
  s_prof.win_sum = 0;
  s_prof.win_max = 0;
  memset(s_prof.ph_sum, 0, sizeof(s_prof.ph_sum));
  memset(s_prof.ph_max, 0, sizeof(s_prof.ph_max));
  s_prof.blocks_min = 0;
  memset(s_prof.blk_sum, 0, sizeof(s_prof.blk_sum));
  memset(s_prof.blk_max, 0, sizeof(s_prof.blk_max));
  memset(s_prof.blk_runs, 0, sizeof(s_prof.blk_runs));
}

#endif

void vm_stats_pass_end(bool completed, uint32_t dur_us) {
  if (!completed) return;
  s_stats.last_pass_us = dur_us;
  s_stats.pass_cnt++;
#if CONFIG_VM_PASS_PROFILE
  profile_pass(dur_us);
#endif
}
