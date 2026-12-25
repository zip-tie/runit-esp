/**
 * @file vm_block_helpers.h
 * @brief Shared block plumbing: error reporting for a call, optional pin reads, gate outputs and the user mutation
 * boundary for block objects (vm_block_obj_*).
 */
#pragma once
#include "vm_block.h"

/* Shared block plumbing. Helpers never choose ENO. A block's shape (pin counts,
 * required pins, state size) is checked once at load (vm_block_create), so
 * bodies don't re-check it. */

/**
 * @brief Reports a call's error against the block and tells whether the call passed.
 * @param b Block whose call produced @p e.
 * @param e Error chain from the call, or NULL; a non-NULL chain is reported (ownership passes on).
 * @return true when @p e is NULL, false when it was reported.
 */
static inline bool vm_block_check(vm_block_h b, err_h e) {
  if (!e) return true;
  vm_block_report_error(e, b);
  return false;
}

/* Absence is a valid fallback, never an error-producing required-pin lookup. */
/**
 * @brief Returns the accessor wired to an input pin, if any.
 * @param b   Block handle.
 * @param pin Input pin index.
 * @return The accessor, or NULL when the pin is out of range or unwired.
 */
static inline const vm_accessor_t* vm_block_optional_in(vm_block_h b, uint8_t pin) {
  return pin < b->cfg.in_cnt ? vm_block_get_inputs(b)[pin] : NULL;
}

/**
 * @brief Optional pin read. Unwired/out-of-range pins store fallback and
 * return NULL; connected failures preserve output and return err_h.
 * Call vm_block_check at the execution boundary to report the error.
 * @param output   Variable that receives the value (written only from the fallback or a successful read).
 * @param b        Block handle.
 * @param pin      Input pin index.
 * @param fallback Value used when the pin is unwired or out of range.
 * @return NULL, or the error of the scalar read of a wired pin.
 */
#define VM_BLOCK_GET_PARAM(output, b, pin, fallback)                  \
  ({                                                                  \
    const vm_accessor_t* __bp_acc = vm_block_optional_in((b), (pin)); \
    err_h                __bp_err = NULL;                             \
    if (__bp_acc)                                                     \
      __bp_err = VM_OBJ_SCALAR_GET((output), __bp_acc);               \
    else                                                              \
      (output) = (fallback);                                          \
    __bp_err;                                                         \
  })

/**
 * @brief Drives output pin @p pin as a gate for the blocks that route flow (IF, SWITCH): open or closed.
 * An out-of-range pin is ignored.
 * @param b     Block handle.
 * @param pin   Output pin index.
 * @param state true: the gate is open (1); false: closed (0).
 */
static inline void vm_block_drive_gate(vm_block_h b, uint8_t pin, bool state) {
  if (pin >= b->cfg.q_cnt) return;
  BLOCK_CALL(VM_OBJ_SET_SCALAR(state, vm_block_get_outputs(b)[pin]), b);
}


/**
 * @brief A block's write of a text to a STR object it produces: the bytes that fit, the rest zeroed; a change only when
 * something differs.
 * @param out  The STR object (an output).
 * @param text The bytes of the text; no NUL needed.
 * @param len  Its length in bytes.
 * @return NULL on success, or the error of a missing or not mutable object.
 */
MUST_USE err_h vm_block_text_write(vm_obj_h out, const char* text, size_t len);


/**
 * @brief The STR object an accessor names.
 * @param[out] text The object; NULL on error.
 * @param[in]  acc  Accessor of the object, or of the cell that holds it.
 * @return NULL on success, the resolution error, or ERR_VM_ACC_TYPE_MISMATCH when it is no text.
 */
MUST_USE err_h vm_block_obj_text(vm_obj_h* text, const vm_accessor_t* acc);


// User Mutation Boundary (vm_block_obj_*)
/* User mutation boundary. Protected objects remain readable, and the block that
   produces one still writes it (VM_OBJ_SET_SCALAR). A protection check applies to each object
   actually written, not to containers merely traversed by an accessor. */

/**
 * @brief User write: copies the values of the @p source accessor into the @p target accessor.
 * @param source Accessor to read from.
 * @param target Accessor to write to; refused when it is not writable by the user.
 * @return NULL on success, or the error of the refused or mismatched copy (the target is left as it was).
 */
MUST_USE err_h vm_block_obj_copy_content(const vm_accessor_t* source, const vm_accessor_t* target);

/**
 * @brief User write: replaces the tree behind pointer accessor @p target with a copy of the object @p source.
 * A copy is built only when the shape differs; otherwise the values are copied into the existing tree.
 * @param source Accessor of the object to copy.
 * @param target Accessor of a PTR slot to replace; refused when it is not writable by the user.
 * @return NULL on success, or the error of the refused or mismatched copy.
 */
MUST_USE err_h vm_block_obj_clone_into(const vm_accessor_t* source, const vm_accessor_t* target);

/**
 * @brief User write: a text into the STR object the @p target accessor names, as vm_block_text_write does.
 * @param target Accessor of the object; refused when it is no text or not writable by the user.
 * @param text   The bytes of the text; no NUL needed.
 * @param len    Its length in bytes.
 * @return NULL on success, or the error of the refused write (the target is left as it was).
 */
MUST_USE err_h vm_block_obj_set_text(const vm_accessor_t* target, const char* text, size_t len);
