/**
 * @file vm_loader.h
 * @brief Program loader: the load operations of the VM (OPEN, ADD_OBJECTS, DATA, ADD_ACCESSORS, ADD_BLOCK), fail closed.
 *
 * A load runs in order: open the storage, upload the objects, their data and links, the accessors, then the blocks.
 * Any failing step discards the whole program (vm_loader_abort); the app uploads it again from open.
 */
#pragma once
#include <sdkconfig.h>
#include "vm_errors.h"
#include "errors.h"
#include "vm_block_build.h"
#include "vm_obj_access.h"
#include "vm_obj_build.h"

/** @brief Lifecycle of the loaded program: no storage, or storage open for the upload. */
//#ref-enum @alias Program Load State
typedef enum vm_load_state_e : uint8_t {
  VM_LOAD_EMPTY = 0,  //@alias Empty @description No storage; all ID lookups resolve to NULL
  VM_LOAD_OPEN  = 1,  //@alias Open @description Storage reserved; objects, accessors, and blocks may be loaded
} vm_load_state_e;

/**
 * @brief Quiesce execution, reset registries and arena, and set state to EMPTY.
 * @return NULL on success, or an error chain containing
 *         ERR_VM_EXEC_SELF_BARRIER if called from inside the active VM pass
 *         (no storage is changed in that case).
 */
MUST_USE err_h vm_loader_reset(void);

/**
 * @brief Fail closed: after any failure while loading, discard the whole program.
 *
 * Does what vm_loader_reset() does (execution stopped, everything unloaded) and wraps
 * @p cause in ERR_VM_LOAD_ABORTED, so the app sees what failed and that it must upload
 * the complete program again from open. With nothing loaded (state EMPTY) @p cause is
 * returned unchanged. A NULL @p cause returns NULL.
 * @param cause  The failure (ownership passes to the returned chain).
 * @param packet The op that failed (VM_OP_*).
 * @return The cause wrapped in ERR_VM_LOAD_ABORTED, or the cause unchanged when nothing is loaded, or NULL.
 */
MUST_USE err_h vm_loader_abort(err_h cause, uint8_t packet);

/**
 * @brief Whether every object, accessor and block slot declared in open was uploaded.
 * @return NULL when complete or nothing is loaded, ERR_VM_LOAD_INCOMPLETE naming the first
 *         missing slot otherwise. The caller aborts the load (vm_loader_abort).
 */
MUST_USE err_h vm_loader_verify_complete(void);

/**
 * @brief Reserve arena storage and initialize registries for a new program.
 * Fails closed: the previous program is discarded first, so a failed open (bad sizes, no memory)
 * leaves the loader empty and stopped and returns the cause wrapped in ERR_VM_LOAD_ABORTED.
 * @param obj_cnt Total object registry slots.
 * @param acc_cnt Total accessor registry slots.
 * @param blk_cnt Total block registry slots.
 * @param total_size Total arena capacity in bytes.
 * @return NULL on success, or the cause wrapped in ERR_VM_LOAD_ABORTED (the loader is then empty).
 */
MUST_USE err_h vm_loader_open(uint16_t obj_cnt, uint16_t acc_cnt, uint16_t blk_cnt, uint32_t total_size);

/**
 * @brief Create an object and register it at @p id.
 * @param id Object registry index [0, obj_cnt).
 * @param head Object descriptor (type, payload size, flags, name size).
 * @param name Optional tag string (NULL if head->d.name_size is 0).
 * @return NULL on success, or the error of the bad ID, type or retention check, or of the object build.
 */
MUST_USE err_h vm_loader_add_obj(uint16_t id, const vm_obj_head_t* head, const char* name);

/**
 * @brief Load initial payload data or child pointer IDs into an object.
 * @param id Object registry ID.
 * @param start_idx Starting element offset (in elements, not bytes).
 * @param data Raw payload bytes or 2-byte little-endian child IDs (VM_OBJ_PTR).
 * @param len Data length in bytes.
 * @return NULL on success, or ERR_VM_ACC_UNKNOWN_ID for an unknown object or child, or the range error of the data.
 */
MUST_USE err_h vm_loader_set_data(uint16_t id, uint16_t start_idx, const uint8_t* data, uint16_t len);

/**
 * @brief Create an accessor and register it at @p acc_id.
 * @param acc_id Accessor registry index [0, acc_cnt).
 * @param root_obj_id Root object ID.
 * @param idx_count Number of path index steps.
 * @param idx_data Serialized index step payload.
 * @param idx_len Length of @p idx_data in bytes.
 * @return NULL on success, or the error of a malformed step, an unknown reference or a fixed path that does not resolve.
 */
MUST_USE err_h vm_loader_add_accessor(uint16_t acc_id, uint16_t root_obj_id, uint8_t idx_count, const uint8_t* idx_data,
                             uint16_t idx_len);

/**
 * @brief Create a block, resolve its wiring to pointers, and register at @p blk_id.
 * @param blk_id Block registry index [0, blk_cnt).
 * @param cfg Block configuration, pin wiring, and private state.
 * @return NULL on success, or the error of vm_block_create.
 */
MUST_USE err_h vm_loader_add_block(uint16_t blk_id, const vm_block_cfg_t* cfg);

/**
 * @brief Changes bits of a loaded block's custom data (its parameters) in any run mode, between two passes: the pass
 * that runs ends first, none is cut short. What the block keeps at run time in the same bytes stays, as the mask leaves
 * it out. In RAM only.
 * @param blk_id Block registry index.
 * @param offset First byte of the custom data.
 * @param data   The new bytes.
 * @param mask   A 1 for each bit that changes, @p len bytes.
 * @param len    Bytes of @p data and of @p mask, at least 1.
 * @return NULL on success; else nothing changed: ERR_VM_REG_OOB (no such block), ERR_RANGE (past the custom data),
 *         ERR_VM_BLK_BAD_SHAPE (the block's type refuses the result), ERR_NO_MEM or the error of vm_exec_hold.
 */
MUST_USE err_h vm_loader_patch_block(uint16_t blk_id, uint16_t offset, const uint8_t* data, const uint8_t* mask,
                                     uint16_t len);

/**
 * @brief Returns the current loader lifecycle state.
 * @return VM_LOAD_EMPTY or VM_LOAD_OPEN.
 */
vm_load_state_e vm_loader_state(void);

/**
 * @brief Returns the total bytes consumed in the program arena.
 * @return Bytes in use.
 */
uint32_t vm_loader_used(void);
