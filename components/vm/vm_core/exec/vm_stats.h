/**
 * @file vm_stats.h
 * @brief Pass statistics and optional per-phase / per-block profiling (vm_stats.c).
 */

#pragma once
#include "kconfig/vm_core.h"
#include "utils.h"

/*
 * Pass statistics: the count and the time of the last completed pass (STATUS), and, with CONFIG_VM_PASS_PROFILE,
 * a log of where the time of the passes went (the phases, the slowest blocks), once per CONFIG_VM_PASS_PROFILE_PERIOD_S.
 */

/**
 * @brief Completed passes since the last reset of the statistics.
 * @return Completed pass count.
 */
uint32_t vm_exec_pass_count(void);

/**
 * @brief Wall duration of the last completed pass in microseconds.
 * @return Duration in us.
 */
uint32_t vm_exec_last_pass_us(void);

/** @brief Reset the pass statistics. */
void vm_exec_reset_stats(void);

/**
 * @brief End of a pass. With profiling enabled, updates the window and logs when due.
 * @param[in] completed true when the pass finished normally (else `dur_us` is ignored).
 * @param[in] dur_us    Wall duration of the pass in microseconds.
 */
void vm_stats_pass_end(bool completed, uint32_t dur_us);

/** @brief Execution phases timed within a pass when CONFIG_VM_PASS_PROFILE is enabled. */
typedef enum vm_phase_e {
  VM_PH_EVENTS,  /**< Event/override drain phase */
  VM_PH_BLOCKS,  /**< Block graph execution phase */
  VM_PH_SAMPLE,  /**< Telemetry sample hook phase */
  VM_PH_RETAIN,  /**< Retentive snapshot phase */
  VM_PH_COUNT    /**< Number of profiled phases */
} vm_phase_e;

#if CONFIG_VM_PASS_PROFILE
/**
 * @brief Top of a pass: records cycle time and marks the start of the first phase.
 * @param[in] t0_us Pass start timestamp in microseconds.
 */
void vm_stats_pass_begin(uint64_t t0_us);

/**
 * @brief End of a phase: records time elapsed since the previous phase mark.
 * @param[in] phase Completed phase.
 */
void vm_stats_phase_end(vm_phase_e phase);

/**
 * @brief Records one block invocation's duration (a FOR counts its body).
 * @param[in] idx  Block index.
 * @param[in] type Block type ID.
 * @param[in] us   Execution duration in microseconds.
 */
void vm_stats_block(uint16_t idx, uint8_t type, uint32_t us);
#else
/** @brief No-op pass begin stub when CONFIG_VM_PASS_PROFILE is disabled. */
static inline void vm_stats_pass_begin(uint64_t t0_us) { (void)t0_us; }
/** @brief No-op phase end stub when CONFIG_VM_PASS_PROFILE is disabled. */
static inline void vm_stats_phase_end(vm_phase_e phase) { (void)phase; }
#endif
