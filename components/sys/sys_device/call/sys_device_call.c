/**
 * @file sys_device_call.c
 * @brief The device registry's calls: who calls whom, the interceptors, the call path to a device's op (local, remote
 * or a step), the events held until the task's locks are let go, and the sweeps (one op on every device).
 */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "kconfig/sys_device.h"
#include "sys_device.h"
#include "sys_device_events.h"
#include "sys_device_hooks.h"
#include "sys_device_registry_internal.h"
#include "sys_device_remote_internal.h"
#include "sys_device_slots_internal.h"

/* ----------------------------------------------------------------------------
 * The task's calls: who calls whom, and the events held until its locks are let go
 * ------------------------------------------------------------------------- */

/* Per task. A call made inside an op (a driver calling the device it uses) is nested in the call of that op: the task
 * then holds the lock of every slot on the way. `s_frame` points to the innermost call frame on the task's stack,
 * linked outward by `up` (NULL outside any call; a zeroed `.tbss` pointer). */
typedef struct call_frame_s {
  const struct call_frame_s* up;  // enclosing call frame, or NULL at outermost
  uint8_t id;                     // device whose op runs on this frame, or SYS_DEVICE_ID_NONE if invalid
} call_frame_t;

/** @brief The innermost call frame of this task; NULL outside any call. */
static __thread const call_frame_t* s_frame;

uint8_t sys_device_caller(void) {
  return (s_frame != NULL && s_frame->up != NULL) ? s_frame->up->id : SYS_DEVICE_ID_NONE;
}

uint8_t sys_device_self(void) {
  return s_frame != NULL ? s_frame->id : SYS_DEVICE_ID_NONE;
}

bool sys_device_self_suspended(void) {
  return s_frame != NULL && s_frame->id < SYS_DEVICE_COUNT && sys_device_slot_is_suspended(s_frame->id);
}

/** @brief The safe state's latch (sys_device_safe_set); atomics only. */
static bool s_safe;

void sys_device_safe_set(bool on) {
  __atomic_store_n(&s_safe, on, __ATOMIC_SEQ_CST);
}

bool sys_device_safe(void) {
  return __atomic_load_n(&s_safe, __ATOMIC_SEQ_CST);
}

/* The gate of a SUSPEND sweep: the sweeps running now, on any task. While it is not 0, or the safe state is latched, a
 * write that comes from no device and a CREATE are refused on every device, so nothing starts an output the sweep has
 * not reached yet. A device's own calls pass: a suspend() hook reaches the devices it uses, suspended after it. */
/** @brief Number of SUSPEND sweeps running now; atomics only. */
static uint32_t s_sweep_gate;

/**
 * @brief Counts a SUSPEND sweep into or out of the gate.
 * @param[in] enter true when the sweep starts, false when it ends
 */
static void sweep_gate(bool enter) {
  (void)__atomic_add_fetch(&s_sweep_gate, enter ? 1u : (uint32_t)-1, __ATOMIC_ACQ_REL);
}

/**
 * @brief Whether the gate refuses the call this task makes now: the safe state is latched or a SUSPEND sweep runs, and
 * the call comes from no device.
 * @return true when the call is refused
 */
static bool gated(void) {
  return (sys_device_safe() || __atomic_load_n(&s_sweep_gate, __ATOMIC_ACQUIRE) != 0) &&
         sys_device_caller() == SYS_DEVICE_ID_NONE;
}

/**
 * @brief The refusal of a call the gate or the device's own suspension stops: the safe state when it is latched (only
 * leaving it helps), else the device's.
 * @param[in] id Device ID
 * @return ERR_DEV_SAFE_STATE or ERR_DEV_SUSPENDED
 */
static err_h refusal(uint8_t id) {
  return sys_device_safe() ? ERR_NEW(ERR_DEV_SAFE_STATE, .id = id) : ERR_NEW(ERR_DEV_SUSPENDED, .id = id);
}

/* ----------------------------------------------------------------------------
 * Interceptors: set at boot, read without a lock afterwards
 * ------------------------------------------------------------------------- */

/* The most bytes an interceptor's `out` holds: the command it passes on (a value clamped to a limit). On the caller's
 * stack, only while the call is intercepted. */
#define INTERCEPT_MAX 32u

/** @brief One interceptor: its contract and its two stages. */
typedef struct {
  uint8_t contract;                  /**< The contract whose ops it sees */
  sys_device_interceptor_f fn;       /**< Before the device */
  sys_device_intercept_done_f done;  /**< After it; NULL: none */
} interceptor_t;

/** @brief The interceptors set at boot, one per contract (see sys_device_set_interceptor). */
static interceptor_t s_interceptors[CONFIG_SYS_DEVICE_INTERCEPTORS];
/** @brief How many entries of s_interceptors are in use. */
static uint32_t s_interceptor_count;

err_h sys_device_set_interceptor(uint8_t contract, sys_device_interceptor_f fn, sys_device_intercept_done_f done) {
  ERR_CHECK(fn != NULL, ERR_BAD_ARG);
  ERR_CHECK(s_interceptor_count < CONFIG_SYS_DEVICE_INTERCEPTORS, ERR_FULL, .max = CONFIG_SYS_DEVICE_INTERCEPTORS);
  for (uint32_t i = 0; i < s_interceptor_count; i++) {
    ERR_CHECK(s_interceptors[i].contract != contract, ERR_BAD_ARG);  // one per contract
  }
  s_interceptors[s_interceptor_count++] = (interceptor_t){.contract = contract, .fn = fn, .done = done};
  return NULL;
}

/**
 * @brief The interceptor of the contract of `op`.
 * @param[in] op Op number, SYS_DEVICE_OP(contract, n)
 * @return The interceptor, NULL when its contract has none
 */
static const interceptor_t* find_interceptor(uint16_t op) {
  for (uint32_t i = 0; i < s_interceptor_count; i++) {
    if (s_interceptors[i].contract == (uint8_t)(op >> 8)) {
      return &s_interceptors[i];
    }
  }
  return NULL;
}

/* ----------------------------------------------------------------------------
 * A call: caller -> interceptor -> device -> caller, then the interceptor's `done`
 * ------------------------------------------------------------------------- */

/** @brief How a call is made: by C, as a command, as a device's step (sys_device_step), as a delivery, or in a sweep. */
typedef struct {
  bool routed;  /**< A command: a LOCAL op is refused on every device */
  bool step;    /**< A step: try-lock only and skip when suspended or gated */
  bool try;     /**< Skipped when the device's lock is not free (sys_device_safe_finish) */
  bool sweep;   /**< From sys_device_sweep(): no SUSPENDED / RESUMED / RESET per device (the sweep tells of those once) */
  uint8_t gen;  /**< Generation check (step or deliver): 0 for any other call */
} how_t;

/** @brief A remote device's call checked under the lock: where it goes and its op's flags (SYS_DEVICE_OP_*). */
typedef struct {
  sys_device_remote_t where;  /**< flags 0: not a remote device's call */
  sys_device_op_flag_e op_flags;
} remote_call_t;

/** @brief A NOLOCK op checked under the lock and counted in flight: the caller runs it after the lock. */
typedef struct {
  cmd_f fn;        /**< The handler; NULL: nothing left to run */
  void* instance;  /**< The driver's struct, kept alive by the count (REMOVE drains it) */
} unlocked_t;

/**
 * @brief Suspends a device just made or resumed when the safe state latched meanwhile: its sweep may have passed this
 * slot by. The lock of the slot is held. The fence pairs with the latch: either the sweep sees the device, or the
 * device sees the latch.
 * @param[in]  id  Device ID
 * @param[out] out The op's answer (not used)
 * @return The suspend's error; NULL also when the safe state is not latched
 */
static err_h suspend_if_safe(uint8_t id, cmd_out_t* out) {
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  if (!sys_device_safe()) {
    return NULL;
  }
  return sys_device_registry_op(CONTRACT_SYS_DEVICE_OP_SUSPEND)->write((void*)(uintptr_t)id, (cmd_in_t){0}, out);
}

/** @brief Whether `op` makes a slot a device: CREATE, CREATE_REMOTE. */
static bool makes_device(uint16_t op) {
  return op == CONTRACT_SYS_DEVICE_OP_CREATE || op == CONTRACT_SYS_DEVICE_OP_CREATE_REMOTE;
}

/**
 * @brief The device's stage of a call, with the lock of its slot held. CREATE / CREATE_REMOTE make the slot a device; a
 * registry op runs on the device's ID (any state); a type's op on the driver's struct, a write only while not suspended
 * (ALWAYS aside) and not refused by the safe-state gate. A LOCAL op (its args carry a pointer) is refused to a command
 * (`routed`) and to a remote device. A remote device's type op is checked here and not run: `*remote` gets where it
 * goes, the caller sends it. RESUME is refused while the safe state is latched, and a device that was being made or
 * resumed when it latched is suspended before its lock is let go. A NOLOCK op is checked here, counted in flight and not run: `*later` gets it, the caller
 * runs it without the lock.
 * @param[in]  id     Device ID
 * @param[in]  device The device in the slot now
 * @param[in]  dir    cmd_dir_e: the read or the write side
 * @param[in]  op     Op number, SYS_DEVICE_OP(contract, n)
 * @param[in]  in     The op's payload
 * @param[out] out    The answer
 * @param[in]  routed true for a command (sys_device_call_routed)
 * @param[out] remote Set for a remote device's call: where it goes and the op's flags
 * @param[out] later  Set for a NOLOCK op: the handler to run after the lock is let go
 * @return NULL, or the error of the checks or of the op
 */
static err_h run_locked(uint8_t id, const sys_device_slot_view_t* device, cmd_dir_e dir, uint16_t op, cmd_in_t in,
                        cmd_out_t* out, bool routed, remote_call_t* remote, unlocked_t* later) {
  if (makes_device(op)) {
    ERR_CHECK(dir == CMD_DIR_WRITE, ERR_DEV_UNKNOWN_OP, .op = op);
    if (gated()) {
      return refusal(id);  // no new device in the safe state, or while every device goes into it
    }
    ERR_TRY(op == CONTRACT_SYS_DEVICE_OP_CREATE ? sys_device_registry_create(id, in) : sys_device_remote_create(id, in));
    return suspend_if_safe(id, out);
  }
  ERR_CHECK(device->type != NULL, ERR_DEV_NOT_FOUND, .id = id);
  const sys_device_op_t* own = sys_device_registry_op(op);
  const sys_device_op_t* row = own != NULL ? own : sys_device_type_op(device, op);
  const cmd_f fn = sys_device_op_side(row, dir);
  ERR_CHECK(fn != NULL, ERR_DEV_UNKNOWN_OP, .op = op);
  if (own != NULL) {
    if (op != CONTRACT_SYS_DEVICE_OP_RESUME) {
      return fn((void*)(uintptr_t)id, in, out);
    }
    ERR_CHECK(!sys_device_safe(), ERR_DEV_SAFE_STATE, .id = id);
    ERR_TRY(fn((void*)(uintptr_t)id, in, out));
    ERR_TRY(suspend_if_safe(id, out));
    ERR_CHECK(!sys_device_slot_is_suspended(id), ERR_DEV_SAFE_STATE, .id = id);  // latched while it resumed
    return NULL;
  }
  if (dir != CMD_DIR_READ && (row->flags & SYS_DEVICE_OP_ALWAYS) == 0u && (device->suspended || gated())) {
    return refusal(id);
  }
  ERR_CHECK(!((routed || device->remote) && (row->flags & SYS_DEVICE_OP_LOCAL)), ERR_DEV_LOCAL_OP, .op = op);
  if (device->remote) {
    *remote = (remote_call_t){.where = *(const sys_device_remote_t*)device->instance, .op_flags = row->flags};
    return NULL;
  }
  if (row->flags & SYS_DEVICE_OP_NOLOCK) {
    ERR_TRY(sys_device_slot_enter(id));
    *later = (unlocked_t){.fn = fn, .instance = device->instance};
    return NULL;
  }
  return fn(device->instance, in, out);
}

/**
 * @brief What happened to a device: the change of its slot across one op (taken under its lock), or a RESET of its
 * type that worked. Only the ops of the SYS_DEVICE contract make one. A remote device's RESET is its board's to tell
 * (its events come over).
 * @param[in] id     Device ID
 * @param[in] op     The op that ran
 * @param[in] before The device in the slot before the op
 * @param[in] err    The op's error, NULL when it worked
 * @return The SYS_DEVICE_EV_* of the change, 0 when nothing happened
 */
static uint32_t change_of(uint8_t id, uint16_t op, const sys_device_slot_view_t* before, err_h err) {
  if ((op >> 8) != MODULE_ID_SYS_DEVICE) {
    return 0;
  }
  const sys_device_slot_view_t now = sys_device_slot_view(id);
  const bool installed = now.type != NULL;
  if (installed != (before->type != NULL)) {
    return installed ? SYS_DEVICE_EV_CREATED : SYS_DEVICE_EV_REMOVED;
  }
  if (now.suspended != before->suspended) {
    return now.suspended ? SYS_DEVICE_EV_SUSPENDED : SYS_DEVICE_EV_RESUMED;
  }
  if (installed && op == CONTRACT_SYS_DEVICE_OP_RESET && err == NULL && !now.remote) {
    return SYS_DEVICE_EV_RESET;
  }
  return 0;
}

/**
 * @brief Publishes a change of a device after its lock is let go: it goes into the task's hold with the events of the
 * op and reaches the listeners when the task's outermost call is over, so a listener may call the registry. Its
 * failure is not the op's.
 * @param[in] source SYS_DEVICE_ID_NONE for a sweep, else the device
 * @param[in] change The SYS_DEVICE_EV_* to publish; 0 publishes nothing
 * @param[in] gen   The slot's generation, taken under the lock (CREATED: the new device's; REMOVED: the removed one's,
 *                  which the free slot keeps)
 */
static void publish_change(uint8_t source, uint32_t change, uint8_t gen) {
  switch (change) {
    case SYS_DEVICE_EV_CREATED:
      err_report(SYS_EVENT_PUBLISH(SYS_DEVICE_EV_CREATED, source, 0, .gen = gen));
      break;
    case SYS_DEVICE_EV_REMOVED:
      err_report(SYS_EVENT_PUBLISH(SYS_DEVICE_EV_REMOVED, source, 0, .gen = gen));
      break;
    case SYS_DEVICE_EV_SUSPENDED:
      err_report(SYS_EVENT_PUBLISH(SYS_DEVICE_EV_SUSPENDED, source, 0));
      break;
    case SYS_DEVICE_EV_RESUMED:
      err_report(SYS_EVENT_PUBLISH(SYS_DEVICE_EV_RESUMED, source, 0));
      break;
    case SYS_DEVICE_EV_RESET:
      err_report(SYS_EVENT_PUBLISH(SYS_DEVICE_EV_RESET, source, 0));
      break;
    default:
      break;  // 0: nothing happened
  }
}

bool sys_device_has_op(uint8_t id, cmd_dir_e dir, uint16_t op) {
  err_h err = sys_device_slot_lock(id, op);
  if (err != NULL) {
    err_free(err);
    return false;
  }
  const sys_device_slot_view_t device = sys_device_slot_view(id);
  const bool has = sys_device_op_side(sys_device_type_op(&device, op), dir) != NULL;
  sys_device_slot_unlock(id);
  return has;
}

/**
 * @brief Whether a sweep of `op` passes a device by: removed since the sweep took its snapshot, or a RESET its type
 * has no side for. The slot's lock is held: the driver is asked about its op.
 * @param[in] device The device in the slot now
 * @param[in] op     The sweep's op
 * @return true when the sweep has nothing to do here
 */
static bool sweep_passes(const sys_device_slot_view_t* device, uint16_t op) {
  return device->type == NULL ||
         (op == CONTRACT_SYS_DEVICE_OP_RESET && sys_device_op_side(sys_device_type_op(device, op), CMD_DIR_WRITE) == NULL);
}

/**
 * @brief The device's stage of a call. A remote device's call goes to the hook after the lock: it waits for another
 * board, and that board's events come back on a task that may call this device. A NOLOCK op runs after the lock too,
 * counted in flight. What the op changed is published after the lock. A step takes the lock only when it is free and
 * runs only on the device it is for; else it is skipped, with no error.
 * @param[in]     id   Device ID
 * @param[in]     dir  cmd_dir_e
 * @param[in]     op   Op number, SYS_DEVICE_OP(contract, n)
 * @param[in]     in   The op's payload
 * @param[in,out] out  The answer
 * @param[in]     how  How the call is made (command, step, sweep, generation check)
 * @return NULL when done or skipped, else the error of the op or of the remote hook
 */
static err_h call_device(uint8_t id, cmd_dir_e dir, uint16_t op, cmd_in_t in, cmd_out_t* out, const how_t* how) {
  remote_call_t remote = {0};
  unlocked_t later = {0};
  if (how->step || how->try) {
    if (!sys_device_slot_try_lock(id, op)) {
      return NULL;  // busy: the next step, or try, comes in its own time
    }
  } else {
    if (how->gen != 0 && sys_device_slot_gen(id) == 0) {
      return NULL;  // a delivery to an ID that had no device yet, nor a lock: as to one that is gone
    }
    if (makes_device(op)) {
      ERR_TRY(sys_device_slot_open(id));
    }
    ERR_TRY(sys_device_slot_lock(id, op));
  }
  const sys_device_slot_view_t device = sys_device_slot_view(id);  // exact until this call's own op changes it
  const bool stale = how->gen != 0 && (device.type == NULL || sys_device_slot_gen(id) != how->gen);
  if (stale || (how->sweep && sweep_passes(&device, op)) || (how->step && (device.suspended || gated()))) {
    sys_device_slot_unlock(id);
    return NULL;  // gone, another device under this ID, not the sweep's, or a step on a suspended/gated slot
  }
  const err_h err = run_locked(id, &device, dir, op, in, out, how->routed, &remote, &later);
  const uint32_t change = change_of(id, op, &device, err);
  const uint8_t gen = sys_device_slot_gen(id);
  sys_device_slot_unlock(id);
  // A sweep tells of SUSPENDED / RESUMED / RESET once, for all its devices; CREATED and REMOVED are always a device's.
  if (!how->sweep || change == SYS_DEVICE_EV_CREATED || change == SYS_DEVICE_EV_REMOVED) {
    publish_change(id, change, gen);
  }
  if (later.fn != NULL) {
    const err_h op_err = later.fn(later.instance, in, out);
    sys_device_slot_leave(id);
    return op_err;
  }
  if (err != NULL || remote.where.flags == 0) {
    return err;  // done: a local device, a registry op, or refused
  }
  return sys_device_remote_send(id, &remote.where, dir, op, remote.op_flags, in, out);
}

/**
 * @brief One call, outermost or nested: ensures a non-NULL answer buffer, links this call's frame onto `s_frame`, runs
 * any contract interceptor around the device call, and wraps any error in ERR_DEV_OP + ERR_DEV_ID.
 * @param[in]     id   Device ID
 * @param[in]     dir  cmd_dir_e
 * @param[in]     op   Op number, SYS_DEVICE_OP(contract, n)
 * @param[in]     in   The op's payload
 * @param[in,out] out  The answer, NULL for none
 * @param[in]     how  How the call is made
 * @return NULL, or the error wrapped in ERR_DEV_OP and ERR_DEV_ID
 */
static err_h call_exec(uint8_t id, cmd_dir_e dir, uint16_t op, cmd_in_t in, cmd_out_t* out, const how_t* how) {
  cmd_out_t none = {0};  // no answer wanted: a handler still gets a buffer, one that holds nothing
  cmd_out_t* answer = out != NULL ? out : &none;

  const call_frame_t frame = {.up = s_frame, .id = id < SYS_DEVICE_COUNT ? id : SYS_DEVICE_ID_NONE};
  s_frame = &frame;

  /* Both interceptor stages run without any lock of the registry: the first may clamp/transform args into `buf` (or
   * refuse the call), the second is told how a call it let through ended so it can return any reserved budget. */
  const interceptor_t* interceptor = find_interceptor(op);
  uint8_t buf[INTERCEPT_MAX];
  err_h err = NULL;
  if (interceptor != NULL) {
    cmd_out_t passed = {.data = buf, .cap = sizeof(buf), .len = 0};
    err = interceptor->fn(id, dir, op, in, &passed);
    if (err == NULL && passed.len > 0) {
      in = (cmd_in_t){.data = buf, .len = passed.len};
    }
  }
  if (err == NULL) {
    err = call_device(id, dir, op, in, answer, how);
    if (interceptor != NULL && interceptor->done != NULL) {
      interceptor->done(id, dir, op, in, err);
    }
  }

  s_frame = frame.up;
  if (err != NULL) {
    err = ERR_WRAP(err, ERR_DEV_OP, .op = op, .dir = dir);
    err = ERR_WRAP(err, ERR_DEV_ID, .id = id);
  }
  return err;
}

/**
 * @brief The task's outermost call: it holds no lock of a slot before it and none after it. The events published by the
 * ops under it (and the registry's own) are held on this frame and delivered when the last lock is gone, so an inline
 * listener runs in this task and may take the lock of any device, the publisher's and the caller's included. Not
 * inlined: only this frame pays for the room.
 * @param[in]     id   Device ID
 * @param[in]     dir  cmd_dir_e
 * @param[in]     op   Op number, SYS_DEVICE_OP(contract, n)
 * @param[in]     in   The op's payload
 * @param[in,out] out  The answer, NULL for none
 * @param[in]     how  How the call is made
 * @return As call_exec
 */
static __attribute__((noinline)) err_h call_outermost(uint8_t id, cmd_dir_e dir, uint16_t op, cmd_in_t in,
                     cmd_out_t* out, const how_t* how) {
  uint32_t room[CONFIG_SYS_DEVICE_EVENT_HOLD_BYTES / 4];
  sys_event_hold_t hold;
  sys_event_hold(&hold, room, sizeof(room));
  const err_h err = call_exec(id, dir, op, in, out, how);
  sys_event_release(&hold);  // also when the op failed
  return err;
}

/**
 * @brief Runs a call as the outermost one of the task, or nested in the call already running on it.
 * @param[in]     id   Device ID
 * @param[in]     dir  cmd_dir_e
 * @param[in]     op   Op number, SYS_DEVICE_OP(contract, n)
 * @param[in]     in   The op's payload
 * @param[in,out] out  The answer, NULL for none
 * @param[in]     how  How the call is made
 * @return As call_exec
 */
static inline err_h call_dispatch(uint8_t id, cmd_dir_e dir, uint16_t op, cmd_in_t in, cmd_out_t* out,
                                  const how_t* how) {
  return s_frame == NULL ? call_outermost(id, dir, op, in, out, how) : call_exec(id, dir, op, in, out, how);
}

err_h sys_device_call_routed(uint8_t id, cmd_dir_e dir, uint16_t op, cmd_in_t in, cmd_out_t* out) {
  const how_t how = {.routed = true};
  return call_dispatch(id, dir, op, in, out, &how);
}

err_h sys_device_step(uint8_t id, uint8_t gen, uint16_t op) {
  ERR_CHECK(id < SYS_DEVICE_COUNT, ERR_DEV_BAD_ID, .id = id);
  ERR_CHECK(gen != 0 && (op >> 8) == SYS_DEVICE_CONTRACT_OWN, ERR_BAD_ARG);  // own ops: no interceptor sees them
  const how_t how = {.step = true, .gen = gen};
  return call_dispatch(id, CMD_DIR_WRITE, op, (cmd_in_t){.data = NULL, .len = 0}, NULL, &how);
}

err_h sys_device_deliver(uint8_t id, uint8_t gen, uint16_t op, const void* args, uint32_t args_len) {
  ERR_CHECK(id < SYS_DEVICE_COUNT, ERR_DEV_BAD_ID, .id = id);
  ERR_CHECK(gen != 0 && (op >> 8) != MODULE_ID_SYS_DEVICE, ERR_BAD_ARG);
  const how_t how = {.gen = gen};
  return call_dispatch(id, CMD_DIR_WRITE, op, (cmd_in_t){.data = args, .len = args_len}, NULL, &how);
}

/* ----------------------------------------------------------------------------
 * Public calls (sys_device.h)
 * ------------------------------------------------------------------------- */

err_h sys_device_call(uint8_t id, cmd_dir_e dir, uint16_t op, cmd_in_t in, cmd_out_t* out) {
  const how_t how = {0};
  return call_dispatch(id, dir, op, in, out, &how);
}

err_h sys_device_write(uint8_t id, uint16_t op, const void* args, uint32_t args_len) {
  return sys_device_call(id, CMD_DIR_WRITE, op, (cmd_in_t){.data = args, .len = args_len}, NULL);
}

err_h sys_device_create_system(uint8_t id, uint16_t type_id, const void* cfg, uint32_t cfg_len) {
  uint8_t frame[SYS_DEVICE_CREATE_HDR + SYS_DEVICE_CREATE_CFG_MAX];
  ERR_CHECK(cfg_len <= SYS_DEVICE_CREATE_CFG_MAX, ERR_CMD_BAD_LEN, .got = (uint16_t)cfg_len,
            .need = (uint16_t)SYS_DEVICE_CREATE_CFG_MAX);
  memcpy(frame, &type_id, sizeof(type_id));
  frame[sizeof(type_id)] = SYS_DEVICE_CREATE_SYSTEM;
  if (cfg_len > 0u) {
    memcpy(frame + SYS_DEVICE_CREATE_HDR, cfg, cfg_len);
  }
  return sys_device_write(id, CONTRACT_SYS_DEVICE_OP_CREATE, frame, SYS_DEVICE_CREATE_HDR + cfg_len);
}

err_h sys_device_read(uint8_t id, uint16_t op, const void* args, uint32_t args_len, void* out, uint32_t out_size) {
  cmd_out_t answer = {.data = out, .cap = out_size, .len = 0};
  ERR_TRY(sys_device_call(id, CMD_DIR_READ, op, (cmd_in_t){.data = args, .len = args_len}, &answer));
  ERR_CHECK(answer.len == out_size, ERR_CMD_BAD_LEN, .got = (uint16_t)answer.len, .need = (uint16_t)out_size);
  return NULL;
}

/* ----------------------------------------------------------------------------
 * A sweep: one op on every device
 * ------------------------------------------------------------------------- */

/**
 * @brief Orders the installed devices for a sweep: a device before the ones it uses. Every round takes the devices no
 * device left uses. A use can't close into a cycle (ERR_DEV_CYCLE), so a round always takes one; should the masks be
 * read while they change, the rest is taken as it is and the sweep still ends. A snapshot: a device created or removed
 * meanwhile is another call's.
 * @param[out] order Receives the device IDs in sweep order; room for SYS_DEVICE_COUNT entries
 * @return How many IDs were written
 */
static uint32_t sweep_order(uint8_t* order) {
  uint64_t left = sys_device_slot_installed();
  uint32_t n = 0;
  while (left != 0) {
    uint64_t round = 0;
    for (uint64_t m = left; m != 0; m &= m - 1) {
      const uint8_t id = (uint8_t)__builtin_ctzll(m);
      if ((sys_device_slot_used_by(id) & left) == 0) {
        round |= 1ULL << id;
      }
    }
    if (round == 0) {
      round = left;
    }
    for (uint64_t m = round; m != 0; m &= m - 1) {
      order[n++] = (uint8_t)__builtin_ctzll(m);
    }
    left &= ~round;
  }
  return n;
}

/**
 * @brief The change a sweep reports once for all its devices.
 * @param[in] op The sweep's op
 * @return SYS_DEVICE_EV_SUSPENDED, _RESUMED or _RESET; 0 for REMOVE (each device reports its own REMOVED)
 */
static uint32_t sweep_event(uint16_t op) {
  switch (op) {
    case CONTRACT_SYS_DEVICE_OP_SUSPEND:
      return SYS_DEVICE_EV_SUSPENDED;
    case CONTRACT_SYS_DEVICE_OP_RESUME:
      return SYS_DEVICE_EV_RESUMED;
    case CONTRACT_SYS_DEVICE_OP_RESET:
      return SYS_DEVICE_EV_RESET;
    default:
      return 0;  // REMOVE: each device's REMOVED
  }
}

/* The sweep holds its events on this frame (unless the task is in an op already, whose outermost call holds them) and
 * sends them out after the last device, the sweep's own event last. */
err_h sys_device_sweep(uint16_t op) {
  ERR_CHECK(op != CONTRACT_SYS_DEVICE_OP_RESUME || !sys_device_safe(), ERR_DEV_SAFE_STATE, .id = SYS_DEVICE_ID_NONE);
  ERR_CHECK(op == CONTRACT_SYS_DEVICE_OP_SUSPEND || op == CONTRACT_SYS_DEVICE_OP_RESUME || op == CONTRACT_SYS_DEVICE_OP_RESET ||
                op == CONTRACT_SYS_DEVICE_OP_REMOVE,
            ERR_DEV_UNKNOWN_OP, .op = op);
  uint8_t order[SYS_DEVICE_COUNT];
  uint32_t room[CONFIG_SYS_DEVICE_EVENT_HOLD_BYTES / 4];
  sys_event_hold_t hold;
  sys_event_hold(&hold, room, sizeof(room));
  const bool suspend = op == CONTRACT_SYS_DEVICE_OP_SUSPEND;
  if (suspend) {
    sweep_gate(true);  // before the first device: no write from outside starts an output the sweep has not reached
  }

  const how_t how = {.sweep = true};
  const uint32_t count = sweep_order(order);
  err_h first = NULL;
  for (uint32_t i = 0; i < count; i++) {
    if (op == CONTRACT_SYS_DEVICE_OP_RESUME && sys_device_safe()) {  // latched meanwhile: its own sweep waits for this one
      ERR_KEEP_FIRST(first, ERR_NEW(ERR_DEV_SAFE_STATE, .id = SYS_DEVICE_ID_NONE));
      break;
    }
    const uint8_t id = op == CONTRACT_SYS_DEVICE_OP_RESUME ? order[count - 1u - i] : order[i];  // RESUME: the used ones first
    if (op == CONTRACT_SYS_DEVICE_OP_REMOVE && sys_device_slot_is_kept(id)) {
      continue;
    }
    const err_h err = call_exec(id, CMD_DIR_WRITE, op, (cmd_in_t){0}, NULL, &how);
    if (first == NULL) {
      first = err;
    } else {
      err_report(err);
    }
  }

  if (suspend) {
    sweep_gate(false);
  }
  publish_change(SYS_DEVICE_ID_NONE, sweep_event(op), 0);
  sys_event_release(&hold);
  return first;
}

bool sys_device_all_suspended(void) {
  bool all = true;
  for (uint64_t m = sys_device_slot_installed(); m != 0 && all; m &= m - 1) {
    all = sys_device_slot_is_suspended((uint8_t)__builtin_ctzll(m));
  }
  return all;
}

void sys_device_safe_finish(void) {
  uint8_t order[SYS_DEVICE_COUNT];
  const how_t how = {.try = true};
  const uint32_t count = sweep_order(order);
  for (uint32_t i = 0; i < count && sys_device_safe(); i++) {
    if (!sys_device_slot_is_suspended(order[i])) {
      err_h err = call_dispatch(order[i], CMD_DIR_WRITE, CONTRACT_SYS_DEVICE_OP_SUSPEND, (cmd_in_t){0}, NULL, &how);
      (void)err_drop(&err, ERR_DEV_NOT_FOUND);  // removed since the snapshot
      err_report(err);
    }
  }
}
