/**
 * @file vm_block_build.c
 * @brief Block construction at load: resolves a block's wiring IDs to pointers, allocates the block and checks its shape;
 * changes the parameters of a built one.
 */
#include "vm_block_build.h"
#include <string.h>
#include "kconfig/vm_core.h"
#include "vm_errors.h"
#include "vm_blocks.h"
#include "vm_exec.h"

/**
 * @brief Checks a built block against its type: pin counts, required pins, private state size, then the type's check.
 * @param b    Block built by vm_block_create.
 * @param type Palette entry of the block's type.
 * @return true when the shape is valid.
 */
static bool shape_valid(vm_block_h b, const vm_block_type_t* type) {
  if (b->cfg.in_cnt > type->max_in || b->cfg.q_cnt < type->min_q || b->cfg.q_cnt > type->max_q) return false;
  if (b->cfg.en_cnt < type->min_en || b->cfg.custom_len < type->state_len) return false;
  for (uint8_t pin = 0; pin < CONFIG_VM_BLOCK_MAX_IN; ++pin) {
    if (!(type->required_in & (1u << pin))) continue;
    if (pin >= b->cfg.in_cnt || !vm_block_get_inputs(b)[pin]) return false;
  }
  return type->check ? type->check(b) : true;
}

err_h vm_block_create(vm_block_h* out, uint16_t id, const vm_block_cfg_t* cfg) {
  ERR_CHECK(out != NULL, ERR_NULL_PTR);
  ERR_CHECK(cfg != NULL, ERR_NULL_PTR);
  *out = NULL;

  const vm_block_type_t* type = vm_block_type_of(cfg->block_type);
  if (!type) {
    return ERR_NEW(ERR_VM_BLK_UNKNOWN_TYPE, .blk_id = cfg->block_idx, .block_type = cfg->block_type);
  }

  if (cfg->in_cnt > CONFIG_VM_BLOCK_MAX_IN || cfg->q_cnt > CONFIG_VM_BLOCK_MAX_OUT || cfg->en_cnt > CONFIG_VM_BLOCK_MAX_EN) {
    return ERR_NEW(ERR_VM_BLK_BAD_SHAPE, .blk_id = cfg->block_idx, .in_cnt = cfg->in_cnt, .q_cnt = cfg->q_cnt);
  }
  if ((cfg->in_cnt && !cfg->in_acc_ids) || (cfg->q_cnt && !cfg->out_obj_ids) || (cfg->en_cnt && !cfg->en_acc_ids)) {
    return ERR_NEW(ERR_VM_BLK_BAD_SHAPE, .blk_id = cfg->block_idx, .in_cnt = cfg->in_cnt, .q_cnt = cfg->q_cnt);
  }

  /* Everything is resolved before anything is allocated, so a block that names a missing
     accessor never gets built. A failure here (or in the check below) is not rolled back: the loader
     aborts the whole load (vm_loader_abort) and the program is discarded. */
  /* VM_ID_NONE on an input means the pin is deliberately unwired -- the block uses
     its own constant. Any other id must resolve. */
  for (uint8_t i = 0; i < cfg->in_cnt; i++) {
    if (cfg->in_acc_ids[i] == VM_ID_NONE) continue;
    if (!vm_accessor_get_by_id(cfg->in_acc_ids[i])) {
      return ERR_NEW(ERR_VM_BLK_BAD_REF, .blk_id = cfg->block_idx, .ref_id = cfg->in_acc_ids[i], .slot = i, .kind = VM_REF_KIND_IN);
    }
  }
  for (uint8_t i = 0; i < cfg->q_cnt; i++) {
    if (!vm_obj_get_by_id(cfg->out_obj_ids[i])) {
      return ERR_NEW(ERR_VM_BLK_BAD_REF, .blk_id = cfg->block_idx, .ref_id = cfg->out_obj_ids[i], .slot = i, .kind = VM_REF_KIND_OUT);
    }
  }

  /* Every enable source must resolve. Absence is spelled by en_cnt == 0, not
     by a VM_ID_NONE entry: a listed source that does not resolve is a malformed
     program, exactly like an unwired numbered pin. */
  for (uint8_t i = 0; i < cfg->en_cnt; i++) {
    if (!vm_accessor_get_by_id(cfg->en_acc_ids[i])) {
      return ERR_NEW(ERR_VM_BLK_BAD_REF, .blk_id = cfg->block_idx, .ref_id = cfg->en_acc_ids[i], .slot = i, .kind = VM_REF_KIND_EN);
    }
  }

  if (cfg->en_mode > VM_BLK_EN_ALL || cfg->on_error > VM_BLK_ERR_CONTINUE) {
    return ERR_NEW(ERR_VM_BLK_BAD_SHAPE, .blk_id = cfg->block_idx, .in_cnt = cfg->in_cnt, .q_cnt = cfg->q_cnt);
  }

  /* ENO stays optional, and is the one place VM_ID_NONE is still meaningful. */
  vm_obj_h eno = NULL;
  if (cfg->eno_obj_id != VM_ID_NONE) {
    eno = vm_obj_get_by_id(cfg->eno_obj_id);
    if (!eno || !eno->head.f.mutable || (vm_obj_t_e)eno->head.d.obj_t != VM_OBJ_B || eno->head.payload_size < 1) {
      return ERR_NEW(ERR_VM_BLK_BAD_REF, .blk_id = cfg->block_idx, .ref_id = cfg->eno_obj_id, .slot = 0, .kind = VM_REF_KIND_ENO);
    }
  }

  /* Several blocks may write one object (the last in execution order wins). usr_protected on an output comes from
     the object upload (block-owned objects carry it, a user variable does not); the ENO object is claimed below,
     once the block is accepted. A block naming one object twice among its own outputs and ENO is refused: its two
     writes would be the same pass's, ordered by nothing. */
  for (uint8_t i = 0; i < cfg->q_cnt; i++) {
    bool taken = false;
    for (uint8_t j = 0; j < i && !taken; j++) taken = cfg->out_obj_ids[j] == cfg->out_obj_ids[i];
    if (taken) {
      return ERR_NEW(ERR_VM_BLK_OUTPUT_TAKEN, .blk_id = cfg->block_idx, .obj_id = cfg->out_obj_ids[i], .slot = i, .kind = VM_REF_KIND_OUT);
    }
  }
  if (eno) {
    bool taken = false;
    for (uint8_t i = 0; i < cfg->q_cnt && !taken; i++) taken = cfg->out_obj_ids[i] == cfg->eno_obj_id;
    if (taken) {
      return ERR_NEW(ERR_VM_BLK_OUTPUT_TAKEN, .blk_id = cfg->block_idx, .obj_id = cfg->eno_obj_id, .slot = 0, .kind = VM_REF_KIND_ENO);
    }
  }

  size_t total = vm_block_calc_size(cfg->in_cnt, cfg->q_cnt, cfg->en_cnt, cfg->custom_len);
  vm_block_h b = NULL;
  // allocates, zeroes and binds the id in one step -- see vm_store.h
  ERR_TRY(vm_store_alloc((void**)&b, VM_REG_BLK, id, (uint32_t)total));

  b->cfg.block_idx = cfg->block_idx;
  b->cfg.block_type = cfg->block_type;
  b->cfg.in_cnt = cfg->in_cnt;
  b->cfg.q_cnt = cfg->q_cnt;
  b->cfg.en_cnt = cfg->en_cnt;
  b->cfg.en_mode = cfg->en_mode;
  b->cfg.on_error = cfg->on_error;
  b->cfg.custom_len = cfg->custom_len;
  b->cfg.eno = eno;

  /* Pointers, not ids, from here on -- resolving once at load is what removes
     the invalid-id failure mode from every later access. */
  const vm_accessor_t** ins = vm_block_get_inputs(b);
  for (uint8_t i = 0; i < cfg->in_cnt; i++) {
    // VM_ID_NONE stays NULL: the pin exists, nothing is wired to it
    ins[i] = (cfg->in_acc_ids[i] == VM_ID_NONE) ? NULL : vm_accessor_get_by_id(cfg->in_acc_ids[i]);
  }

  vm_obj_h* outs = vm_block_get_outputs(b);
  for (uint8_t i = 0; i < cfg->q_cnt; i++) outs[i] = vm_obj_get_by_id(cfg->out_obj_ids[i]);

  const vm_accessor_t** ens = vm_block_get_en_list(b);
  for (uint8_t i = 0; i < cfg->en_cnt; i++) ens[i] = vm_accessor_get_by_id(cfg->en_acc_ids[i]);

  if (cfg->custom_len && cfg->custom_data) {
    memcpy(vm_block_get_custom_data(b), cfg->custom_data, cfg->custom_len);
  }

  /* The type's own check needs the built block. A rejected block stays bound but its ENO is not
     claimed below, and the load is aborted, so it never runs. */
  if (!shape_valid(b, type)) {
    return ERR_NEW(ERR_VM_BLK_BAD_SHAPE, .blk_id = cfg->block_idx, .in_cnt = cfg->in_cnt, .q_cnt = cfg->q_cnt);
  }

  /* Only an accepted block claims its ENO: user writes (SET, CLONE) must not fake a block's result. Other outputs
     keep the flag they were uploaded with. */
  if (eno) eno->head.f.usr_protected = 1;

  *out = b;
  return NULL;
}

err_h vm_block_patch(uint16_t id, uint16_t offset, const uint8_t* data, const uint8_t* mask, uint16_t len,
                     uint8_t* flips) {
  vm_block_h b = vm_block_get_by_id(id);
  if (!b) return ERR_NEW(ERR_VM_REG_OOB, .kind = VM_REG_BLK, .id = id, .count = g_vm_store.reg[VM_REG_BLK].count);
  ERR_CHECK_RANGE((uint32_t)offset + len, 1, b->cfg.custom_len);

  uint8_t* at = (uint8_t*)vm_block_get_custom_data(b) + offset;
  for (uint16_t i = 0; i < len; i++) {
    flips[i] = (uint8_t)((at[i] ^ data[i]) & mask[i]);
    at[i] ^= flips[i];
  }
  if (shape_valid(b, vm_block_type_of(b->cfg.block_type))) return NULL;
  for (uint16_t i = 0; i < len; i++) at[i] ^= flips[i];
  return ERR_NEW(ERR_VM_BLK_BAD_SHAPE, .blk_id = b->cfg.block_idx, .in_cnt = b->cfg.in_cnt, .q_cnt = b->cfg.q_cnt);
}

void vm_block_report_error(err_h cause, vm_block_h b) {
  /* Same mark BLOCK_CALL leaves -- every route a body reports a failure by has
     to set it, or cfg.on_error would be honoured for some failures and not
     others depending on which macro the block author reached for. */
  vm_block_mark_failed(b);
  /* A pass runs every few ms: a block that keeps failing would send the same record each time, flood the errors
     stream and the history, and rerun the device's error policy. Its first failure stands for the episode. */
  const uint32_t tag = err_root_tag(cause);
  const uint8_t key = (uint8_t)(tag ^ (tag >> 16));
  if ((b->cfg.rt & VM_BLK_RT_REPORTED) && b->cfg.err_key == key) {
    err_free(cause);
    return;
  }
  b->cfg.rt |= VM_BLK_RT_REPORTED;
  b->cfg.err_key = key;
  vm_exec_report(ERR_WRAP(cause, ERR_VM_BLK_FAILED, .block_idx = b->cfg.block_idx, .block_type = b->cfg.block_type));
}
