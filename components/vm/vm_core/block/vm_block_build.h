/**
 * @file vm_block_build.h
 * @brief Block construction at load: the staging descriptor of an ADD_BLOCK record and vm_block_create; and the change
 * of a built block's parameters, vm_block_patch.
 *
 * The descriptor holds the numeric wiring IDs of an ADD_BLOCK record. vm_block_create resolves them to direct RAM
 * pointers before the arena allocation.
 */
#pragma once
#include "errors.h"
#include "vm_block.h"

/** @brief The staging descriptor of one block: its shape, its state and the IDs its pins are wired to. */
typedef struct vm_block_cfg_t {
  uint16_t block_idx;   /**< Visual block identifier */
  uint8_t  block_type;  /**< Palette entry index */
  uint8_t  in_cnt;      /**< Input pin count, <= CONFIG_VM_BLOCK_MAX_IN */
  uint8_t  q_cnt;       /**< Output pin count, <= CONFIG_VM_BLOCK_MAX_OUT */
  uint8_t  en_cnt;      /**< Enable source count, <= CONFIG_VM_BLOCK_MAX_EN (0 = root, always enabled) */
  uint8_t  en_mode;     /**< VM_BLK_EN_ANY / _ALL */
  uint8_t  on_error;    /**< VM_BLK_ERR_STOP / _CONTINUE */
  uint16_t custom_len;  /**< Private state length (zeroed on creation) */

  const uint16_t* in_acc_ids;   /**< in_cnt accessor IDs (VM_ID_NONE for an unwired pin) */
  const uint16_t* out_obj_ids;  /**< q_cnt object IDs */
  const uint16_t* en_acc_ids;   /**< en_cnt accessor IDs */
  uint16_t        eno_obj_id;   /**< ENO object ID (VM_ID_NONE if none) */
  const void*     custom_data;  /**< Initial custom payload, copied when non-NULL and custom_len > 0 */
} vm_block_cfg_t;

/**
 * @brief The wiring point of a block a bad or taken reference is at: VM_REF_KIND_IN, _OUT, _EN or _ENO
 * (the `kind` of ERR_VM_BLK_BAD_REF and ERR_VM_BLK_OUTPUT_TAKEN).
 */
//#ref-defines vm_ref_kind @alias Block wiring point @prefix VM_REF_KIND_
#define VM_REF_KIND_IN  0  //@alias Input @description An input pin: an accessor
#define VM_REF_KIND_OUT 1  //@alias Output @description An output pin: an object
#define VM_REF_KIND_EN  2  //@alias Enable @description An enable source: an accessor
#define VM_REF_KIND_ENO 3  //@alias ENO @description The enable output: an object

/**
 * @brief Allocates one block in arena, resolves all ID references to pointers, and binds to registry.
 *
 * Checks the block's type, its shape and its wiring first. The type's check runs once the block is built.
 * @param[out] out Receives the allocated block handle (NULL on failure).
 * @param      id  Registry ID to bind (or VM_ID_NONE).
 * @param[in]  cfg Configuration and wiring ID descriptor.
 * @return NULL on success, or ERR_VM_BLK_UNKNOWN_TYPE, ERR_VM_BLK_BAD_SHAPE, ERR_VM_BLK_BAD_REF or
 *         ERR_VM_BLK_OUTPUT_TAKEN, or the error of the registry allocation.
 */
MUST_USE err_h vm_block_create(vm_block_h* out, uint16_t id, const vm_block_cfg_t* cfg);

/**
 * @brief Changes bits of a block's custom data and checks the block as at load; one that is refused is put back.
 * No block may run meanwhile (vm_exec_hold).
 * @param      id     Registry ID of the block.
 * @param      offset First byte of the custom data.
 * @param[in]  data   The new bytes.
 * @param[in]  mask   A 1 for each bit that changes.
 * @param      len    Bytes of @p data, @p mask and @p flips.
 * @param[out] flips  Room to work in: the bits that were turned.
 * @return NULL on success, or ERR_VM_REG_OOB, ERR_RANGE or ERR_VM_BLK_BAD_SHAPE with nothing changed.
 */
MUST_USE err_h vm_block_patch(uint16_t id, uint16_t offset, const uint8_t* data, const uint8_t* mask, uint16_t len,
                              uint8_t* flips);

