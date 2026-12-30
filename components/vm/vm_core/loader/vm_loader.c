/**
 * @file vm_loader.c
 * @brief Program loader: the state machine of a load and the operations that build a program under the program barrier.
 */
#include "vm_loader.h"
#include <string.h>
#include "board_mem.h"
#include "vm_errors.h"
#include "vm_blocks.h"
#include "vm_cursor.h"
#include "vm_event.h"
#include "vm_exec.h"
#include "vm_sub.h"
#include "vm_wire.h"
#include "vm_retain.h"
#include "vm_router.h"


/** @brief Lifecycle state of the loaded program. */
static vm_load_state_e s_state = VM_LOAD_EMPTY;
/** @brief Number of loads (OPEN, RESET) since the start: the generation LOADED carries. */
static uint16_t s_gen;

/**
 * @brief Publishes VM_EV_LOADED: the program was replaced or reset.
 *
 * Deferred, so the event goes out after the program barrier is let go: a listener may call the VM.
 */
static void publish_loaded(void) {
  s_gen++;
  err_report(SYS_EVENT_PUBLISH_DEFER(VM_EV_LOADED, 0, 0, .gen = s_gen));
}

/**
 * @brief Checks that the loader is in state @p want and that the VM is stopped.
 * @param want Required state.
 * @return NULL when both hold, ERR_VM_LOAD_BAD_STATE for a wrong state, or ERR_VM_LOAD_RUNNING while the VM runs.
 */
static MUST_USE err_h require_state(vm_load_state_e want) {
  if (s_state != want) {
    return ERR_NEW(ERR_VM_LOAD_BAD_STATE, .state = (uint8_t)s_state, .expected = (uint8_t)want);
  }
  if (vm_exec_mode() != VM_RUN_STOPPED) {
    return ERR_NEW(ERR_VM_LOAD_RUNNING, .mode = (uint8_t)vm_exec_mode());
  }
  return NULL;
}

/**
 * @brief Starts a mutation of the stopped loader: takes the program barrier and rechecks the state.
 *
 * Every stopped-loader mutation takes the same exclusive barrier as reset and open. The first check avoids stopping a
 * running program for a packet that is invalid in that mode; the check of `previous` closes the race with a control
 * command arriving between the first check and barrier acquisition.
 * @param want Required loader state.
 * @return NULL with the barrier held (end_stopped_mutation releases it), else the error that refused the mutation.
 */
static MUST_USE err_h begin_stopped_mutation(vm_load_state_e want) {
  ERR_TRY(require_state(want));

  vm_run_mode_e previous;
  ERR_TRY(vm_exec_program_lock(&previous));
  if (previous != VM_RUN_STOPPED) {
    vm_exec_program_unlock(previous);
    return ERR_NEW(ERR_VM_LOAD_RUNNING, .mode = (uint8_t)previous);
  }
  if (s_state != want) {
    vm_load_state_e actual = s_state;
    vm_exec_program_unlock(VM_RUN_STOPPED);
    return ERR_NEW(ERR_VM_LOAD_BAD_STATE, .state = (uint8_t)actual, .expected = (uint8_t)want);
  }
  return NULL;
}

/**
 * @brief Ends a mutation started by begin_stopped_mutation: releases the program barrier, the VM stays stopped.
 */
static void end_stopped_mutation(void) {
  vm_exec_program_unlock(VM_RUN_STOPPED);
}

err_h vm_loader_reset(void) {
  vm_run_mode_e previous;
  vm_exec_note_cause(VM_EVENT_CAUSE_LOAD);
  ERR_TRY(vm_exec_program_lock(&previous));
  vm_retain_save_stopped();  // last values of the program going away
  vm_exec_reset();
  vm_sub_reset();
  vm_exec_hooks_reset();
  vm_store_reset();
  vm_retain_on_reset();
  s_state = VM_LOAD_EMPTY;
  vm_exec_program_unlock(VM_RUN_STOPPED);
  publish_loaded();
  return NULL;
}

/* Fail closed: any failure while a program is being loaded throws the whole program away
   (stopped, registries, arena, heap objects, subscriptions) instead of leaving a half-built
   one behind. Nothing is rolled back piecemeal and nothing can be started from the remains:
   the app has to upload the complete program again from open. */
err_h vm_loader_abort(err_h cause, uint8_t packet) {
  if (!cause) return NULL;
  if (s_state == VM_LOAD_EMPTY) return cause;  // nothing loaded, nothing to discard: the cause says it all
  err_report(vm_loader_reset());                // only fails from inside a pass (nothing was changed then)
  return ERR_WRAP(cause, ERR_VM_LOAD_ABORTED, .packet = packet);
}

/* The registries are dense: open declared how many of each, and the program runs only when
   every slot was uploaded. */
err_h vm_loader_verify_complete(void) {
  if (s_state != VM_LOAD_OPEN) return NULL;
  for (int r = 0; r < VM_REG_CNT; r++) {
    const vm_registry_t* g = &g_vm_store.reg[r];
    for (uint16_t i = 0; i < g->count; i++) {
      if (!g->items[i]) return ERR_NEW(ERR_VM_LOAD_INCOMPLETE, .kind = (uint8_t)r, .id = i);
    }
  }
  return NULL;
}

err_h vm_loader_open(uint16_t obj_cnt, uint16_t acc_cnt, uint16_t blk_cnt, uint32_t total_size) {
  vm_run_mode_e previous;
  vm_exec_note_cause(VM_EVENT_CAUSE_LOAD);
  ERR_TRY(vm_exec_program_lock(&previous));
  vm_retain_save_stopped();  // last values of the program being replaced

  /* Fail closed: the previous program is gone from here on, whether or not the new one fits.
     vm_store_open releases its pool before allocating the new one. */
  vm_exec_reset();
  vm_sub_reset();
  vm_exec_hooks_reset();
  const uint16_t counts[VM_REG_CNT] = {
      [VM_REG_OBJ] = obj_cnt,
      [VM_REG_ACC] = acc_cnt,
      [VM_REG_BLK] = blk_cnt,
  };
  err_h e = vm_store_open(total_size, counts);
  if (e) {
    vm_retain_on_reset();
    s_state = VM_LOAD_EMPTY;
    vm_exec_program_unlock(VM_RUN_STOPPED);
    publish_loaded();  // the old program is gone all the same
    return ERR_WRAP(e, ERR_VM_LOAD_ABORTED, .packet = VM_OP_OPEN);
  }

  vm_retain_on_open();
  s_state = VM_LOAD_OPEN;
  vm_exec_program_unlock(VM_RUN_STOPPED);
  publish_loaded();
  return NULL;
}

/**
 * @brief Refuses VM_ID_NONE as the ID of a wire record.
 *
 * An ID from the wire names a slot of a registry. VM_ID_NONE is not one: to the store it means "allocate without
 * binding", which would build an item nothing can find and the completeness check never sees.
 * @param kind Registry the ID is for.
 * @param id   ID from the wire.
 * @return NULL when @p id is a real ID, else ERR_VM_REG_OOB.
 */
static MUST_USE err_h wire_id_check(vm_reg_e kind, uint16_t id) {
  if (id == VM_ID_NONE) {
    return ERR_NEW(ERR_VM_REG_OOB, .kind = (uint8_t)kind, .id = id, .count = g_vm_store.reg[kind].count);
  }
  return NULL;
}

/**
 * @brief Creates an object at @p id (caller holds the barrier).
 * @param id   Object registry ID.
 * @param head Object descriptor from the wire.
 * @param name Tag string, used when the head names one.
 * @return NULL on success, or the error of the ID, type, retention or object build check.
 */
static MUST_USE err_h add_obj_unlocked(uint16_t id, const vm_obj_head_t* head, const char* name) {
  ERR_TRY(wire_id_check(VM_REG_OBJ, id));
  ERR_TRY(vm_retain_reserve(id, head));  // retentive: named, and fits the stored record

  vm_obj_h obj = NULL;
  ERR_TRY(vm_obj_create(&obj, id, head, head->d.name_size ? name : NULL));
  return NULL;
}

err_h vm_loader_add_obj(uint16_t id, const vm_obj_head_t* head, const char* name) {
  ERR_TRY(begin_stopped_mutation(VM_LOAD_OPEN));
  err_h err = add_obj_unlocked(id, head, name);
  end_stopped_mutation();
  return err;
}

/**
 * @brief Writes initial data or child links into an object (caller holds the barrier).
 * @param id        Object registry ID.
 * @param start_idx First element to write.
 * @param data      Payload bytes, or little-endian child IDs for a PTR object.
 * @param len       Length of @p data in bytes.
 * @return NULL on success, or ERR_VM_ACC_UNKNOWN_ID, or the range error of the write.
 */
static MUST_USE err_h set_data_unlocked(uint16_t id, uint16_t start_idx, const uint8_t* data, uint16_t len) {

  vm_obj_h obj = vm_obj_get_by_id(id);
  if (!obj) {
    return ERR_NEW(ERR_VM_ACC_UNKNOWN_ID, .id = id);
  }

  if ((vm_obj_t_e)obj->head.d.obj_t == VM_OBJ_PTR) {
    // Child IDs, VM_OBJ_PTR_WIRE_SIZE bytes each, little-endian
    ERR_TRY(vm_obj_data_range(obj, id, start_idx, len, VM_OBJ_PTR_WIRE_SIZE));
    for (uint16_t i = 0; i < len / VM_OBJ_PTR_WIRE_SIZE; i++) {
      uint16_t child_id;
      memcpy(&child_id, data + (size_t)i * VM_OBJ_PTR_WIRE_SIZE, sizeof(child_id));
      vm_obj_h child = vm_obj_get_by_id(child_id);
      if (!child) {
        return ERR_NEW(ERR_VM_ACC_UNKNOWN_ID, .id = child_id);
      }
      ERR_TRY(vm_obj_link_direct(obj, (uint16_t)(start_idx + i), child));
    }
    return NULL;
  }

  const uint8_t w = vm_obj_get_type_size(obj);
  ERR_TRY(vm_obj_data_range(obj, id, start_idx, len, w));
  memcpy(obj->payload + (size_t)start_idx * w, data, len);
  vm_obj_touch(obj);
  return NULL;
}

err_h vm_loader_set_data(uint16_t id, uint16_t start_idx, const uint8_t* data, uint16_t len) {
  ERR_TRY(begin_stopped_mutation(VM_LOAD_OPEN));
  err_h err = set_data_unlocked(id, start_idx, data, len);
  end_stopped_mutation();
  return err;
}

/**
 * @brief Creates an accessor and binds its index steps (caller holds the barrier).
 * @param acc_id       Accessor registry ID.
 * @param root_obj_id  Root object of the path.
 * @param idx_count    Number of index steps.
 * @param idx_data     Index steps, back to back as vm_wire_idx_*_t records.
 * @param idx_len      Length of @p idx_data in bytes; every byte must be consumed.
 * @return NULL on success, or the error of a malformed step, an unknown reference or a fixed path that does not resolve.
 */
static MUST_USE err_h add_accessor_unlocked(uint16_t acc_id, uint16_t root_obj_id, uint8_t idx_count,
                                   const uint8_t* idx_data, uint16_t idx_len) {
  ERR_TRY(wire_id_check(VM_REG_ACC, acc_id));
  vm_accessor_t* acc = NULL;
  ERR_TRY(vm_accessor_create(&acc, acc_id, root_obj_id, idx_count));

  // Index steps are vm_wire_idx_*_t records back to back; the first byte of each is its kind.
  vm_cursor_t c = {.data = idx_data, .len = idx_len};
  for (uint8_t i = 0; i < idx_count; i++) {
    ERR_TRY(vm_cursor_need(&c, 1));
    const vm_index_kind_e kind = idx_data[c.off];
    switch (kind) {
      case VM_IDX_LITERAL: {
        vm_wire_idx_literal_t step;
        ERR_TRY(vm_cursor_read(&c, &step, sizeof(step)));
        ERR_TRY(vm_accessor_set_literal(acc, i, step.value));
        break;
      }
      case VM_IDX_REF: {
        vm_wire_idx_ref_t step;
        ERR_TRY(vm_cursor_read(&c, &step, sizeof(step)));
        // Target accessor must already exist to prevent reference cycles. The accessor being built is bound already,
        // so it is left out by hand: a reference to itself would be a cycle.
        vm_accessor_t* ref = step.acc_id == acc_id ? NULL : vm_accessor_get_by_id(step.acc_id);
        if (!ref) {
          return ERR_NEW(ERR_VM_REG_OOB, .kind = VM_REG_ACC, .id = step.acc_id, .count = g_vm_store.reg[VM_REG_ACC].count);
        }
        ERR_TRY(vm_accessor_set_ref(acc, i, ref));
        break;
      }
      case VM_IDX_NAME: {
        vm_wire_idx_name_t step;
        ERR_TRY(vm_cursor_read(&c, &step, sizeof(step)));
        const uint8_t* name = NULL;
        ERR_TRY(vm_cursor_take(&c, &name, step.name_len));
        ERR_TRY(vm_accessor_set_name(acc, i, (const char*)name, step.name_len));
        break;
      }
      default:
        return ERR_NEW(ERR_VM_ACC_BAD_KIND, .acc_id = acc_id, .pos = i, .kind = kind);
    }
  }
  if (c.off != idx_len) {
    return ERR_NEW(ERR_CMD_BAD_LEN, .got = idx_len, .need = (uint16_t)c.off);
  }

  return vm_accessor_bind(acc);  // the root exists; a fixed path is resolved now or refused
}

err_h vm_loader_add_accessor(uint16_t acc_id, uint16_t root_obj_id, uint8_t idx_count, const uint8_t* idx_data,
                             uint16_t idx_len) {
  ERR_TRY(begin_stopped_mutation(VM_LOAD_OPEN));
  err_h err = add_accessor_unlocked(acc_id, root_obj_id, idx_count, idx_data, idx_len);
  end_stopped_mutation();
  return err;
}

/**
 * @brief Creates a block at @p blk_id and queues the events for a block that reads them (caller holds the barrier).
 * @param blk_id Block registry ID.
 * @param cfg    Block configuration from the wire.
 * @return NULL on success, or the error of vm_block_create.
 */
static MUST_USE err_h add_block_unlocked(uint16_t blk_id, const vm_block_cfg_t* cfg) {
  ERR_TRY(wire_id_check(VM_REG_BLK, blk_id));

  vm_block_h blk = NULL;
  ERR_TRY(vm_block_create(&blk, blk_id, cfg));
  if (vm_block_type_of(cfg->block_type)->events) vm_event_listen(true);  // the program reads events: queue them
  return NULL;
}

err_h vm_loader_add_block(uint16_t blk_id, const vm_block_cfg_t* cfg) {
  ERR_TRY(begin_stopped_mutation(VM_LOAD_OPEN));
  err_h err = add_block_unlocked(blk_id, cfg);
  end_stopped_mutation();
  return err;
}

err_h vm_loader_patch_block(uint16_t blk_id, uint16_t offset, const uint8_t* data, const uint8_t* mask, uint16_t len) {
  ERR_CHECK_RANGE(len, 1, UINT16_MAX);
  uint8_t* flips = board_mem_alloc(len, BOARD_MEM_INTERNAL);
  ERR_CHECK(flips != NULL, ERR_NO_MEM, .size = len);
  err_h err = vm_exec_hold();
  if (err == NULL) {
    err = vm_block_patch(blk_id, offset, data, mask, len, flips);
    vm_exec_release();
  }
  board_mem_free(flips);
  return err;
}


vm_load_state_e vm_loader_state(void) {
  return s_state;
}

uint32_t vm_loader_used(void) {
  return vm_store_used();
}
