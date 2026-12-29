/**
 * @file vm_router.c
 * @brief The VM's router ops: the handlers of VM_OPERATIONS (vm_router.h), the telemetry sink and the VM's start.
 */
#include "vm_router.h"
#include <string.h>
#include "vm_errors.h"

#include "kconfig/vm_core.h"
#include "vm_blocks.h"
#include "vm_clock.h"
#include "vm_cursor.h"
#include "vm_event.h"
#include "vm_exec.h"
#include "vm_loader.h"
#include "vm_override.h"
#include "vm_retain.h"
#include "vm_stats.h"
#include "vm_sub.h"
#include "vm_wire.h"
#include "router_queue.h"
#include "sys_device.h"
#include "sys_system.h"
#include "sys_system_events.h"

/* The ops of vm_core.md, from the table of vm_router.h. A frame of a fixed size, and the head of one with a
   tail, are checked by the table (ERR_CMD_BAD_LEN); the records of a tail are read here with the packed records of
   vm_wire.h through a cursor that bounds-checks every step (vm_cursor.h: everything from the wire is untrusted). The
   record layouts are shared with the telemetry encoder (vm_sub.c). */

/* Fail closed: a failing load op discards the whole program (vm_loader_abort), whatever the failure (a truncated
   record, a bad id, no memory, a rejected block). While the VM runs it is refused without touching the program (no
   discard): then ADD_OBJECTS / ADD_ACCESSORS / ADD_BLOCK are refused by the loader and DATA is a runtime write. A frame
   shorter than its head is refused by the table before it reaches the loader: the slot it would fill stays empty, so
   the first start discards the program (ERR_VM_LOAD_INCOMPLETE). */

/**
 * @brief Returns the result of a load op, discarding the program when the load failed while the VM is stopped.
 * @param err Result of the load op (ownership passes on).
 * @param op  The op, VM_OP_* (recorded in the error).
 * @return @p err unchanged while the VM runs or when there is no error, else vm_loader_abort's chain.
 */
static inline MUST_USE err_h load_result(err_h err, uint8_t op) {
  if (likely(!err) || vm_exec_mode() != VM_RUN_STOPPED) return err;
  return vm_loader_abort(err, op);
}

ROUTER_WRITE(VM, OP_RESET) {
  return vm_loader_reset();
}

// The old program is gone whatever happens; a failed open comes back wrapped in ERR_VM_LOAD_ABORTED (the store is empty).
ROUTER_WRITE(VM, OP_OPEN) {
  return vm_loader_open(args->obj_cnt, args->acc_cnt, args->blk_cnt, args->total_size);
}

/**
 * @brief Handles the records of ADD_OBJECTS: each an object head, then its name.
 * @param n    Record count from the batch head.
 * @param tail Records after the batch head.
 * @param len  Length of @p tail in bytes.
 * @return NULL on success, or the error of a truncated record or of the loader.
 */
static err_h add_objects(uint8_t n, const uint8_t* tail, size_t len) {
  vm_cursor_t c = {.data = tail, .len = len};
  for (uint8_t i = 0; i < n; i++) {
    vm_wire_obj_t rec;
    ERR_TRY(vm_cursor_read(&c, &rec, sizeof(rec)));
    vm_obj_head_t head = vm_wire_head_unpack(&rec.head);

    const uint8_t* name = NULL;
    ERR_TRY(vm_cursor_take(&c, &name, head.d.name_size));
    ERR_TRY(vm_loader_add_obj(rec.id, &head, head.d.name_size ? (const char*)name : NULL));
  }
  return NULL;
}

ROUTER_WRITE_TAIL(VM, OP_ADD_OBJECTS) {
  return load_result(add_objects(args->n, tail, tail_len), VM_OP_ADD_OBJECTS);
}

/**
 * @brief Handles the records of DATA: while the VM runs each becomes a runtime override, else a load write.
 * @param n    Record count from the batch head.
 * @param tail Records after the batch head.
 * @param len  Length of @p tail in bytes.
 * @return NULL on success, or the error of a truncated record, of the override or of the loader.
 */
static err_h set_data(uint8_t n, const uint8_t* tail, size_t len) {
  vm_cursor_t c = {.data = tail, .len = len};
  for (uint8_t i = 0; i < n; i++) {
    vm_wire_data_t rec;
    ERR_TRY(vm_cursor_read(&c, &rec, sizeof(rec)));

    const uint8_t* data = NULL;
    ERR_TRY(vm_cursor_take(&c, &data, rec.byte_len));
    if (vm_exec_mode() != VM_RUN_STOPPED) {
      ERR_TRY(vm_override_post(rec.id, rec.start_idx, data, rec.byte_len));  // applied at the next pass start
    } else {
      ERR_TRY(vm_loader_set_data(rec.id, rec.start_idx, data, rec.byte_len));
    }
  }
  return NULL;
}

ROUTER_WRITE_TAIL(VM, OP_DATA) {
  return load_result(set_data(args->n, tail, tail_len), VM_OP_DATA);
}

/**
 * @brief Handles the records of ADD_ACCESSORS: each an accessor head, then its index steps.
 * @param n    Record count from the batch head.
 * @param tail Records after the batch head.
 * @param len  Length of @p tail in bytes.
 * @return NULL on success, or the error of a truncated record or of the loader.
 */
static err_h add_accessors(uint8_t n, const uint8_t* tail, size_t len) {
  vm_cursor_t c = {.data = tail, .len = len};
  for (uint8_t i = 0; i < n; i++) {
    vm_wire_acc_t rec;
    ERR_TRY(vm_cursor_read(&c, &rec, sizeof(rec)));

    const uint8_t* steps = NULL;
    ERR_TRY(vm_cursor_take(&c, &steps, rec.idx_len));
    ERR_TRY(vm_loader_add_accessor(rec.acc_id, rec.root_obj_id, rec.idx_count, steps, rec.idx_len));
  }
  return NULL;
}

ROUTER_WRITE_TAIL(VM, OP_ADD_ACCESSORS) {
  return load_result(add_accessors(args->n, tail, tail_len), VM_OP_ADD_ACCESSORS);
}

/**
 * @brief Handles an ADD_BLOCK record: the fixed part, then the pin and enable IDs and the custom data.
 * @param rec  The fixed part of the record.
 * @param tail Bytes after the fixed part.
 * @param len  Length of @p tail in bytes.
 * @return NULL on success, or the error of a bad shape, a truncated record or the loader.
 */
static err_h add_block(const vm_wire_block_t* rec, const uint8_t* tail, size_t len) {
  vm_block_cfg_t cfg = {
      .block_idx = rec->block_idx,
      .block_type = rec->block_type,
      .in_cnt = rec->in_cnt,
      .q_cnt = rec->q_cnt,
      .en_cnt = rec->en_cnt,
      .en_mode = rec->en_mode,
      .on_error = rec->on_error,
      .custom_len = rec->custom_len,
      .eno_obj_id = rec->eno_obj_id,
  };

  if (cfg.in_cnt > CONFIG_VM_BLOCK_MAX_IN || cfg.q_cnt > CONFIG_VM_BLOCK_MAX_OUT || cfg.en_cnt > CONFIG_VM_BLOCK_MAX_EN) {
    return ERR_NEW(ERR_VM_BLK_BAD_SHAPE, .blk_id = cfg.block_idx, .in_cnt = cfg.in_cnt, .q_cnt = cfg.q_cnt);
  }

  // The pin id arrays, copied out (the frame is unaligned), then the block's own data
  vm_cursor_t c = {.data = tail, .len = len};
  uint16_t in_ids[CONFIG_VM_BLOCK_MAX_IN];
  ERR_TRY(vm_cursor_read(&c, in_ids, cfg.in_cnt * sizeof(*in_ids)));
  cfg.in_acc_ids = cfg.in_cnt ? in_ids : NULL;

  uint16_t out_ids[CONFIG_VM_BLOCK_MAX_OUT];
  ERR_TRY(vm_cursor_read(&c, out_ids, cfg.q_cnt * sizeof(*out_ids)));
  cfg.out_obj_ids = cfg.q_cnt ? out_ids : NULL;

  uint16_t en_ids[CONFIG_VM_BLOCK_MAX_EN];
  ERR_TRY(vm_cursor_read(&c, en_ids, cfg.en_cnt * sizeof(*en_ids)));
  cfg.en_acc_ids = cfg.en_cnt ? en_ids : NULL;

  const uint8_t* custom = NULL;
  ERR_TRY(vm_cursor_take(&c, &custom, cfg.custom_len));
  cfg.custom_data = cfg.custom_len ? custom : NULL;
  return vm_loader_add_block(rec->blk_id, &cfg);
}

ROUTER_WRITE_TAIL(VM, OP_ADD_BLOCK) {
  return load_result(add_block(args, tail, tail_len), VM_OP_ADD_BLOCK);
}

// No load op: a refused patch changes nothing, and the program stays.
ROUTER_WRITE_TAIL(VM, OP_PATCH_BLOCK) {
  vm_cursor_t cur = {.data = tail, .len = tail_len};
  const uint8_t *data = NULL, *mask = NULL;
  ERR_TRY(vm_cursor_take(&cur, &data, args->len));
  ERR_TRY(vm_cursor_take(&cur, &mask, args->len));
  return vm_loader_patch_block(args->blk_id, args->offset, data, mask, args->len);
}

// The list is the sender's: its session gets the telemetry. n = 0 clears its own list; more than
// CONFIG_VM_SUB_MAX_SUBSCRIBERS is ERR_RANGE and changes nothing.
ROUTER_WRITE_TAIL(VM, OP_SUBSCRIBE) {
  ERR_CHECK_RANGE(args->n, 0, CONFIG_VM_SUB_MAX_SUBSCRIBERS);
  vm_cursor_t cur = {.data = tail, .len = tail_len};
  const uint8_t* recs = NULL;
  ERR_TRY(vm_cursor_take(&cur, &recs, (size_t)args->n * sizeof(vm_wire_sub_t)));
  uint16_t ids[CONFIG_VM_SUB_MAX_SUBSCRIBERS];
  for (uint8_t i = 0; i < args->n; i++) {
    vm_wire_sub_t rec;
    memcpy(&rec, recs + (size_t)i * sizeof(rec), sizeof(rec));
    ids[i] = rec.id;
  }
  return vm_sub_subscribe(router_origin_or(CMD_SRC_NONE), ids, args->n);
}

ROUTER_WRITE(VM, OP_EXEC) {
  const uint8_t cmd = args->command;
  if (cmd == VM_EXEC_RESET) {
    return vm_loader_reset();
  }
  if (cmd == VM_EXEC_RETAIN_CLEAR) {
    return vm_retain_clear();
  }
  // In the safe state no program starts: it would drive the devices the moment they resume.
  // Back to the start is one too: a RESUME runs it.
  const bool starts = cmd == VM_EXEC_NORMAL_MODE || cmd == VM_EXEC_SCAN_MODE || cmd == VM_EXEC_BLOCK_MODE ||
                      cmd == VM_EXEC_RESET_TO_START;
  ERR_CHECK(!(starts || cmd == VM_EXEC_RESUME) || !sys_device_safe(), ERR_DEV_SAFE_STATE, .id = SYS_DEVICE_ID_NONE);
  // A program starts only when every slot OPEN declared was uploaded; otherwise it is discarded.
  if (starts) {
    err_h incomplete = vm_loader_verify_complete();
    if (incomplete) return vm_loader_abort(incomplete, VM_OP_EXEC);
  }
  return vm_exec_control((vm_exec_command_e)cmd);
}

// Nothing is changed unless the whole body is valid.
ROUTER_WRITE(VM, OP_SPEED) {
  ERR_CHECK_RANGE(args->step_ms, 0, VM_CLOCK_STEP_MS_MAX);
  ERR_TRY(vm_clock_set_slowdown(args->factor));
  return vm_clock_set_step_ms(args->step_ms);
}

// Reads only: never changes the program or the run, so it is safe at any time (also while a pass runs).
ROUTER_READ(VM, OP_STATUS) {
  const vm_exec_status_t run = vm_exec_status();
  const vm_exec_fault_status_t fault = vm_exec_fault_status();
  err_h incomplete = vm_loader_verify_complete();
  const bool loaded = vm_loader_state() == VM_LOAD_OPEN;
  const bool ready = loaded && incomplete == NULL;
  if (incomplete) err_free(incomplete);
  value->mode = (uint8_t)run.mode;
  value->load_state = (uint8_t)vm_loader_state();
  value->ready = ready;
  value->fault_latched = fault.latched;
  value->fault_device = fault.device_id;
  value->slowdown = vm_clock_slowdown();
  value->pass_count = vm_exec_pass_count();
  value->last_pass_us = vm_exec_last_pass_us();
  value->arena_used = vm_loader_used();
  // Parked before a block: that one. In block mode between two passes no pass has started: the next NEXT runs block 0.
  value->next_block = run.waiting ? run.next_block : (run.mode == VM_RUN_BLOCK && !run.scan_active) ? 0 : UINT16_MAX;
  return NULL;
}

/**
 * @brief Listener of the board's SAFE event: asks the VM to save its retained values and to stop.
 *
 * Runs inline, on the task that enters the safe state, before the devices are suspended: the program stops at the next
 * block boundary and the VM task then saves the retained values. Only asked for, never waited for: the pass may be
 * inside a device op that waits for this very task. A device fault also latches (the program stays loaded, EXEC
 * ACK_FAULT clears the latch).
 * @param event The SAFE event.
 * @param ctx   Unused.
 * @return NULL.
 */
static err_h on_safe(const sys_event_t* event, void* ctx) {
  (void)ctx;
  vm_exec_request_retain_save();  // before the stop: the VM task sees it once the pass let go
  if (event->key.channel == SYS_SAFE_FAULT) {
    vm_exec_fault_latch(event->key.source);  // requests the stop
  } else {
    vm_exec_note_cause(VM_EVENT_CAUSE_SAFE);
    vm_exec_request_stop();
  }
  return NULL;
}

/**
 * @brief Starts the VM before app_main (constructor): the palette, the event subscriptions (the program's events, the
 * board's SAFE), telemetry and the supervisor task (stopped until a program starts it).
 *
 * The retained values read the store later: vm_retain_init, at boot.
 */
__attribute__((constructor)) static void vm_start(void) {
  vm_block_types_init();
  vm_event_init();
  sys_event_listen_boot(SYS_EVENT_FILTER(SYS_EV_SAFE), on_safe, SYS_EVENT_RUN_INLINE);
  err_boot(vm_sub_init());
  err_boot(vm_exec_start());
}

static const router_op_t k_ops[] = {
    ROUTER_ENTRY_W(VM, OP_RESET),
    ROUTER_ENTRY_W(VM, OP_OPEN),
    ROUTER_ENTRY_W(VM, OP_ADD_OBJECTS),
    ROUTER_ENTRY_W(VM, OP_DATA),
    ROUTER_ENTRY_W(VM, OP_ADD_ACCESSORS),
    ROUTER_ENTRY_W(VM, OP_ADD_BLOCK),
    ROUTER_ENTRY_W(VM, OP_SUBSCRIBE),
    ROUTER_ENTRY_W(VM, OP_EXEC),
    ROUTER_ENTRY_W(VM, OP_SPEED),
    ROUTER_ENTRY_R(VM, OP_STATUS),
    ROUTER_ENTRY_W(VM, OP_PATCH_BLOCK),
};

ROUTER_MODULE(vm_router, k_ops)
ROUTER_MODULE_REGISTER(MODULE_ID_VM, vm_router)
