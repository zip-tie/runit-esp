/**
 * @file vm_exec.h
 * @brief The VM supervisor: the execution task, the run modes and commands, the program barrier, the pass and the
 * module hooks (vm_exec_hooks_t).
 */
#pragma once
#include "errors.h"
#include "vm_errors.h"
#include "vm_block.h"
#include "vm_clock.h"  // vm_now_ms(), vm_clock_us(): what the timing blocks read
#include "vm_stats.h"
#include "vm_events.h"


/* ========================================================================= */
/* Execution Modes & Control Commands                                        */
/* ========================================================================= */

/** @brief The run mode of the supervisor. */
//#ref-enum @alias Program Run Mode
typedef enum vm_run_mode_e : uint8_t {
  VM_RUN_STOPPED    = 0,  //@alias Stopped @description Supervisor idle; explicit non-supervisor passes remain available
  VM_RUN_RUNNING    = 1,  //@alias Running @description Continuous cyclic passes (1 pass per tick)
  VM_RUN_FROZEN     = 2,  //@alias Frozen @description Paused before next block dispatch
  VM_RUN_STEP       = 3,  //@alias Step @description Run single pass, then transition to FROZEN
  VM_RUN_SCAN       = 4,  //@alias Scan @description Scan mode; waits for VM_EXEC_ONCE
  VM_RUN_BLOCK      = 5,  //@alias Block @description Block mode; waits for VM_EXEC_NEXT
  VM_RUN_BLOCK_STEP = 6,  //@alias Block step @description Execute single pending block dispatch
} vm_run_mode_e;

/** @brief The run commands of VM_OP_EXEC (vm_exec_control). */
//#ref-enum @alias VM Exec Command
typedef enum vm_exec_command_e : uint8_t {
  VM_EXEC_SCAN_MODE      = 0,  //@alias Scan mode @description Scan mode
  VM_EXEC_ONCE           = 1,  //@alias Once @description Once
  VM_EXEC_BLOCK_MODE     = 2,  //@alias Block mode @description Block mode
  VM_EXEC_NEXT           = 3,  //@alias Next @description Next
  VM_EXEC_RESET_TO_START = 4,  //@alias Reset to start @description Reset to start
  VM_EXEC_NORMAL_MODE    = 5,  //@alias Normal mode @description Normal mode
  VM_EXEC_PAUSE          = 6,  //@alias Pause @description Pause
  VM_EXEC_RESUME         = 7,  //@alias Resume @description Resume
  VM_EXEC_RESET          = 8,  //@alias Reset @description Reset
  VM_EXEC_ACK_FAULT      = 9,  //@alias Ack fault @description Ack fault
  VM_EXEC_RETAIN_CLEAR   = 10,  //@alias Retain clear @description Forget retained values (vm_retain_clear)
} vm_exec_command_e;

/** @brief Snapshot of the supervisor's state (vm_exec_status). */
typedef struct vm_exec_status_t {
  vm_run_mode_e mode;             /**< Current run mode */
  uint16_t      next_block;       /**< Target block ID if paused; UINT16_MAX otherwise */
  bool          scan_active;      /**< Pass is currently executing */
  bool          waiting;          /**< VM pass task parked before next_block */
  bool          stop_requested;   /**< Cancellation requested; mode becomes STOPPED at quiescence */
} vm_exec_status_t;

/** Stable snapshot of the first critical device fault since acknowledgment. */
typedef struct vm_exec_fault_status_t {
  bool     latched;    /**< A fault is latched until acknowledged */
  uint16_t device_id;  /**< The device whose critical error it was; SYS_DEVICE_ID_NONE if none */
} vm_exec_fault_status_t;

#include "vm_blocks.h"

/* ========================================================================= */
/* Supervisor Task & Lifecycle                                               */
/* ========================================================================= */

/**
 * @brief Starts the supervisor FreeRTOS task, on U_CORE_APP. Idempotent.
 * @return NULL on success.
 */
MUST_USE err_h vm_exec_start(void);

/**
 * @brief Request cancellation at the next block boundary without waiting.
 *
 * Safe from a block/sample hook and from other tasks. While a pass is active,
 * vm_exec_mode() retains its current value and status.stop_requested is true;
 * mode becomes VM_RUN_STOPPED only after the pass releases all VM handles.
 */
void vm_exec_request_stop(void);

/**
 * @brief Request a save of the retained values without waiting: the VM task saves them (vm_retain_save_stopped,
 * under the program lock) once no pass runs, so a stop requested with it saves the values the stopped pass left.
 * Any task; the safe state's (SAFE).
 */
void vm_exec_request_retain_save(void);

/**
 * @brief Notes why the next mode change happens: the cause the next VM STATE event carries (vm_events.h), back to
 * COMMAND once told. EXEC notes COMMAND and a fault latch FAULT themselves; the loader notes LOAD, the safe state SAFE.
 * @param cause The cause of the change about to happen.
 */
void vm_exec_note_cause(vm_event_cause_e cause);

/**
 * @brief Latch a critical device fault and request cancellation immediately (STATE's cause FAULT). While one is
 * latched, the first device stays the one named.
 * @param device_id Device whose critical error it was.
 */
void vm_exec_fault_latch(uint16_t device_id);

/**
 * @brief Copies the persistent critical-fault snapshot.
 * @return The latched fault state (latched is false when there is none).
 */
vm_exec_fault_status_t vm_exec_fault_status(void);

/**
 * @brief Clears a latched fault once execution is quiescent and stopped.
 * @return NULL when the fault was cleared, or ERR_VM_EXEC_CONTROL while the VM is not stopped and quiet.
 */
MUST_USE err_h vm_exec_fault_acknowledge(void);

/**
 * @brief Returns the current run mode (lock-free read).
 * @return The run mode.
 */
vm_run_mode_e vm_exec_mode(void);

/**
 * @brief Executes an interactive execution command (VM_OP_EXEC).
 * @param command The command (vm_exec_command_e).
 * @return NULL when applied, or ERR_VM_EXEC_FAULT_LATCHED while a fault is latched, or ERR_VM_EXEC_CONTROL when the
 *         command is not valid in the current mode.
 */
MUST_USE err_h vm_exec_control(vm_exec_command_e command);

/**
 * @brief Queries the current supervisor execution state and debug status.
 * @return A snapshot taken under the program lock.
 */
vm_exec_status_t vm_exec_status(void);

/**
 * @brief Tells whether the current pass has a stop, reset or program-lock cancellation.
 * @return true when the pass must end at the next block boundary.
 */
bool vm_exec_cancelled(void);

/**
 * @brief Acquire the exclusive, quiescent barrier used for program mutation.
 * @param out_previous Receives the mode to restore if the mutation fails.
 * @return NULL with the barrier held, ERR_VM_EXEC_SELF_BARRIER when called
 *         by the task currently executing a pass, or ERR_VM_EXEC_BUSY when the pass
 *         did not end within CONFIG_VM_EXEC_LOCK_TIMEOUT_MS (nothing changed).
 */
MUST_USE err_h vm_exec_program_lock(vm_run_mode_e* out_previous);

/**
 * @brief Releases the execution barrier, restoring the run mode.
 * @param mode The run mode to restore (a latched stop or fault stops the VM instead).
 */
void vm_exec_program_unlock(vm_run_mode_e mode);

/**
 * @brief Keeps every block from running until vm_exec_release, in any run mode: the pass that runs ends first (it is
 * not cut short), or is parked before a block. For a short change of the program in place; the mode stays.
 * @return NULL with the program held, ERR_VM_EXEC_SELF_BARRIER when called by the task that runs a pass, or
 *         ERR_VM_EXEC_BUSY when the pass did not end within CONFIG_VM_EXEC_LOCK_TIMEOUT_MS.
 */
MUST_USE err_h vm_exec_hold(void);

/** @brief Lets the blocks run again after vm_exec_hold. */
void vm_exec_release(void);

/** @brief Resets executor state, event queues, overrides, and statistics. */
void vm_exec_reset(void);

/* ========================================================================= */
/* Pass Execution & Metrics                                                  */
/* ========================================================================= */

/**
 * @brief Execute a single pass across all loaded blocks.
 *
 * A non-supervisor caller may use this as an explicit manual pass while the
 * run mode is STOPPED, unless a stop request is pending. The supervisor stays
 * parked in STOPPED.
 */
void vm_exec_pass(void);

/**
 * @brief Executes a contiguous range of blocks [start, end). Used for spans and loops.
 * @param start First block index (inclusive).
 * @param end   End block index (exclusive).
 */
void vm_exec_run_range(uint16_t start, uint16_t end);

/** @brief The most modules hooked to the program's moments (vm_exec_add_hooks): its telemetry and the screen. */
#define VM_EXEC_HOOKS_MAX 2u

/** @brief What a module that keeps something of the program does at its moments. Either member may be NULL. */
typedef struct {
  /** At the end of each completed pass and at each stop of block mode, on the VM task: no block runs, the values are
   * the pass's, and the window of their changes was just closed (vm_obj_changed_since). Short: the next pass waits for
   * it. */
  void (*sample)(void);  /**< Sample hook: see the description above */
  /** The program is being replaced or reset (OPEN, RESET, a failed load), under the program barrier: drop what names
   * it. Before OPEN returns, so whatever comes after the OPEN is the new program's. */
  void (*reset)(void);   /**< Reset hook: see the description above */
} vm_exec_hooks_t;

/**
 * @brief Adds a module's hooks. At the start, before the VM runs.
 * @param hooks The module's sample and reset hooks.
 * @return ERR_FULL{max} past VM_EXEC_HOOKS_MAX, or NULL
 */
MUST_USE err_h vm_exec_add_hooks(vm_exec_hooks_t hooks);

/** @brief Calls every reset hook: the loader's, under the program barrier. */
void vm_exec_hooks_reset(void);

/**
 * @brief err_report() of @p chain from inside a pass, with the block watchdog paused.
 *
 * Reporting logs the chain to the console, which takes tens of ms: that is not the block's time, so the block being
 * timed starts a fresh token afterwards instead of being reported hung.
 * @param chain Error chain to report (ownership passes on).
 */
void vm_exec_report(err_h chain);

/**
 * @brief Queues record @p id (a sys_actions ID, u32) to run on a router task.
 *
 * A block never runs a record on the VM task: it may rewind or unload the VM itself, and a replay outlasts the
 * block watchdog. This only queues (sys_actions_request), so it is cheap and never blocks.
 * @param id Record ID in sys_actions.
 * @return NULL when queued, or the queue's error (ERR_ROUTER_QUEUE_FULL).
 */
MUST_USE err_h vm_exec_request_action(uint32_t id);

/* The pass statistics (vm_exec_pass_count, vm_exec_last_pass_us) and the profile are in vm_stats.h. */
