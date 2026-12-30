/**
 * @file vm_block.h
 * @brief Block execution model: the block descriptor and its memory layout, pin and enable access, execution spans,
 * ENO and block error reporting. The palette of block types is in vm_blocks.h.
 */
#pragma once
#include <sdkconfig.h>
#include "vm_errors.h"
#include "vm_obj_access.h"

/*
 * VM Block Execution Model & API
 *
 * Defines the execution block descriptor, memory layout, slice getters,
 * enable evaluation, execution span takeover, and block error reporting.
 *
 * Linear block memory layout in VM store:
 *   [cfg (16B)][in_cnt * const vm_accessor_t*][q_cnt * vm_obj_h][en_cnt * const vm_accessor_t*][custom_data bytes]
 *
 * Logic Flow:
 *   1. Constants & Bitflags (Pin limits, Enable modes, Error policies, Runtime flags)
 *   2. Types & Block Data Structure (vm_span_t, vm_block_data_t, vm_block_h, vm_block_fn)
 *   3. Sizing & Registry Lookups (vm_block_get_by_id, vm_block_calc_size, vm_block_get_total_size, vm_block_get_custom_len)
 *   4. Slice Accessors (vm_block_get_inputs, vm_block_get_outputs, vm_block_get_en_list, vm_block_get_custom_data)
 *   5. Pin Access & Validation (vm_block_get_in, vm_block_get_out)
 *   6. Runtime Evaluation, Spans & ENO (vm_block_is_enabled, vm_block_set_eno, vm_block_get_span, vm_block_claim_span)
 *   7. Error Reporting & Execution Macros (vm_block_report_error, BLOCK_CALL, IF_BLOCK_ENABLED)
 */

// ===========================================================================
// 1. Constants & Bitflags
// ===========================================================================

/** @brief Enable evaluation mode across en_cnt sources. */
//#ref-enum @alias Enable Mode
typedef enum vm_blk_en_mode_e : uint8_t {
  VM_BLK_EN_ANY = 0,  //@alias Any @description The block runs while at least one of its enable sources is on
  VM_BLK_EN_ALL = 1,  //@alias All @description The block runs only while every enable source is on
} vm_blk_en_mode_e;

/** @brief Error policy on body failure. */
//#ref-enum @alias On Error
typedef enum vm_blk_on_error_e : uint8_t {
  VM_BLK_ERR_STOP     = 0,  //@alias Stop @description A failing call drops ENO, so the blocks that depend on it skip
  VM_BLK_ERR_CONTINUE = 1,  //@alias Continue @description A failing call is reported and ENO is left as the block set it
} vm_blk_on_error_e;

/** @brief The status of a block at run time, a bit each: per call, or sticky across the load. */
typedef enum vm_blk_rt_flag_e : uint8_t {
  /** @brief Per call: the block claimed an execution range (vm_block_claim_span). */
  VM_BLK_RT_SPAN     = 1u << 1,
  /** @brief Per call: this call failed (vm_block_report_error or vm_block_mark_failed); read by the on_error policy. */
  VM_BLK_RT_FAULT    = 1u << 2,
  /** @brief Sticky: an error was reported (cfg.err_key) and no call has passed since. */
  VM_BLK_RT_REPORTED = 1u << 3,
  /** @brief Sticky: the block ran since the program was started; cleared by the next start from the beginning. */
  VM_BLK_RT_RAN      = 1u << 4,
  /** @brief Sticky: a malformed span was reported, once per load. */
  VM_BLK_RT_SPAN_BAD = 1u << 7,
} vm_blk_rt_flag_e;

/** @brief The bits cleared before every call of a block (the per-call ones). */
#define VM_BLK_RT_PER_CALL (VM_BLK_RT_SPAN | VM_BLK_RT_FAULT)

// ===========================================================================
// 2. Types & Block Data Structure
// ===========================================================================

/**
 * @brief Execution order span [start, end) for loop and span owner blocks.
 */
typedef struct vm_span_t {
  uint16_t start;  /**< First block index of the range (inclusive) */
  uint16_t end;    /**< End of the range (exclusive) */
} vm_span_t;
_Static_assert(sizeof(vm_span_t) == 4, "vm_span_t must be 4 bytes");
_Static_assert(_Alignof(vm_span_t) == 2, "vm_span_t must be 2-aligned");

/**
 * @brief Block descriptor header (16 bytes) followed by flexible trailing arrays.
 */
typedef struct vm_block_data_t {
  struct {
    uint16_t block_idx;          /**< [0..1]   Visual block identifier */
    uint8_t  block_type;         /**< [2]      Palette type index */
    uint8_t  in_cnt;             /**< [3]      Input count */
    uint8_t  q_cnt;              /**< [4]      Output count */
    uint8_t  en_cnt;             /**< [5]      Enable count (0 = root, always enabled) */
    vm_blk_en_mode_e en_mode;    /**< [6]      Any or all of the enable sources */
    vm_blk_on_error_e on_error;  /**< [7]      What a failing call does */
    uint16_t custom_len;         /**< [8..9]   Private custom_data byte length */
    vm_blk_rt_flag_e rt;         /**< [10]     Runtime status bits */
    uint8_t  err_key;            /**< [11]     Runtime: the root tag of the error last reported, folded to a byte */
    vm_obj_h eno;                /**< [12..15] Output ENO object (NULL if none); [16..23] on a 64-bit PC */
  } cfg;                         /**< Block descriptor header */
  uint8_t data[];                /**< Trailing arrays: input accessors, output objects, enable accessors, custom data */
} vm_block_data_t;

_Static_assert(offsetof(struct vm_block_data_t, cfg.eno) == (VM_PTR_32 ? 12 : 16),
               "custom_len, rt and err_key must stay inside alignment padding before eno");
#if VM_PTR_32
_Static_assert(sizeof(struct vm_block_data_t) == 16, "the block header feeds the arena size");
#endif

/** @brief Handle of a block: a pointer into the program arena. */
typedef vm_block_data_t* vm_block_h;

/**
 * @brief Block execution handler signature (the run member of a vm_block_type_t).
 */
typedef void (*vm_block_fn)(vm_block_h);

/**
 * @brief Extra load-time check of a block's private state (enum ranges,
 * cross-field rules). The shape itself is checked from vm_block_type_t.
 */
typedef bool (*vm_block_verify_fn)(vm_block_h);

/* The block type numbers: the `block_type` byte of VM_OP_ADD_BLOCK and the index into the palette. A block gives its
 * number where it defines its type (VM_BLOCK_TYPE_DEFINE, vm_blocks.h): no list of the numbers exists. They are part of
 * the program format: a number is never reused for another block and never changes. The logic blocks take numbers under
 * 32, the device blocks (one per contract, then one per device's own ops) from 32. tools/descriptors/sync.sh checks that no
 * two blocks share a number (crosscheck.py: a descriptor's wire_id against the block's definition), and the VM's
 * constructor asserts it. */
/** @brief Block type number 0: reserved. A block_type nobody set is zero and resolves to no block. */
#define VM_BLK_NONE        0
/** @brief Number of palette slots: block type numbers are below this. */
#define VM_BLOCK_TYPES_MAX 64

/**
 * @brief One palette entry: everything the VM knows about a block type.
 *
 * Each block file defines its own with VM_BLOCK_TYPE_DEFINE (vm_blocks.h): its number, the body and check, the pin
 * shape (counts, required inputs) and the size of its state struct. A built block is checked against it once at load
 * (vm_block_create), so bodies never re-check their own shape.
 */
typedef struct vm_block_type_t {
  uint8_t id;                /**< The type's number (VM_BLK_*) */
  bool events;               /**< Reads the board's events: a program with one has them queued (vm_event_listen) */
  uint8_t max_in;            /**< in_cnt <= max_in */
  uint8_t min_q;             /**< q_cnt >= min_q */
  uint8_t max_q;             /**< q_cnt <= max_q */
  uint8_t min_en;            /**< en_cnt >= min_en (1: at least one enable source) */
  uint16_t required_in;      /**< Bit n: input n must be wired (so in_cnt > n) */
  uint16_t state_len;        /**< custom_len >= state_len */
  vm_block_fn run;           /**< Body, called every pass */
  vm_block_verify_fn check;  /**< Extra private-state check at load; NULL = none */
} vm_block_type_t;

// ===========================================================================
// 3. Sizing & Registry Lookups
// ===========================================================================

/**
 * @brief Retrieves a block handle from the block registry by ID.
 * @param id Block registry ID.
 * @return The block, or NULL when @p id is out of range or no block is bound to it.
 */
static inline vm_block_h vm_block_get_by_id(uint16_t id) {
  return (vm_block_h)vm_store_get(VM_REG_BLK, id);
}

/**
 * @brief Computes the allocation size of one block of the given shape.
 * @param in_cnt     Number of input pins.
 * @param q_cnt      Number of output pins.
 * @param en_cnt     Number of enable sources.
 * @param custom_len Private custom data length in bytes.
 * @return Total bytes: the header, the pin and enable arrays and the custom data.
 */
static inline size_t vm_block_calc_size(uint8_t in_cnt, uint8_t q_cnt, uint8_t en_cnt, uint16_t custom_len) {
  return sizeof(vm_block_data_t) + (size_t)in_cnt * sizeof(const vm_accessor_t*) + (size_t)q_cnt * sizeof(vm_obj_h) + (size_t)en_cnt * sizeof(const vm_accessor_t*) + custom_len;
}

/**
 * @brief Returns the total allocated size of a block in bytes.
 * @param b Block handle.
 * @return Bytes allocated for @p b (see vm_block_calc_size).
 */
static inline size_t vm_block_get_total_size(vm_block_h b) {
  return vm_block_calc_size(b->cfg.in_cnt, b->cfg.q_cnt, b->cfg.en_cnt, b->cfg.custom_len);
}

/**
 * @brief Returns the custom data length of a block in bytes.
 * @param b Block handle.
 * @return The private custom data length.
 */
static inline uint16_t vm_block_get_custom_len(vm_block_h b) {
  return b->cfg.custom_len;
}

// ===========================================================================
// 4. Slice Accessors
// ===========================================================================

/**
 * @brief Returns the array of input accessors (in_cnt entries).
 * @param b Block handle.
 * @return Pointer to the first input accessor; NULL entries are unwired pins.
 */
static inline const vm_accessor_t** vm_block_get_inputs(vm_block_h b) {
  return (const vm_accessor_t**)b->data;
}

/**
 * @brief Returns the array of output object handles (q_cnt entries).
 * @param b Block handle.
 * @return Pointer to the first output object handle.
 */
static inline vm_obj_h* vm_block_get_outputs(vm_block_h b) {
  return (vm_obj_h*)(vm_block_get_inputs(b) + b->cfg.in_cnt);
}

/**
 * @brief Returns the array of enable accessors (en_cnt entries).
 * @param b Block handle.
 * @return Pointer to the first enable accessor.
 */
static inline const vm_accessor_t** vm_block_get_en_list(vm_block_h b) {
  return (const vm_accessor_t**)(vm_block_get_outputs(b) + b->cfg.q_cnt);
}

/**
 * @brief Returns the private custom data buffer, which directly follows the enable array.
 * @param b Block handle.
 * @return Pointer to the custom data (custom_len bytes).
 */
static inline void* vm_block_get_custom_data(vm_block_h b) {
  return (void*)(vm_block_get_en_list(b) + b->cfg.en_cnt);
}

// ===========================================================================
// 5. Pin Access & Validation
// Note: vm_block_get_in and vm_block_get_out perform runtime validation for
// diagnostics and bring-up code. Production block handlers access resolved
// pin arrays directly via vm_block_get_inputs / vm_block_get_outputs for speed.
// ===========================================================================

/**
 * @brief Fetch input pin accessor with bounds and linkage validation.
 * @param[out] target Receives accessor handle.
 * @param[in]  b      Block handle.
 * @param[in]  id     Input pin index (0 .. in_cnt-1).
 * @return err_h NULL on success, ERR_VM_BLK_PIN_MISSING or ERR_VM_BLK_PIN_UNLINKED.
 */
static inline MUST_USE err_h vm_block_get_in(const vm_accessor_t** target, vm_block_h b, uint8_t id) {
  if (unlikely(id >= b->cfg.in_cnt)) return vm_block_err_pin_missing(b->cfg.block_idx, id, false);
  const vm_accessor_t* acc = vm_block_get_inputs(b)[id];
  if (unlikely(!acc)) return vm_block_err_pin_unlinked(b->cfg.block_idx, id, false);
  *target = acc;
  return NULL;
}

/**
 * @brief Fetch output pin object with bounds and linkage validation.
 * @param[out] target Receives object handle.
 * @param[in]  b      Block handle.
 * @param[in]  id     Output pin index (0 .. q_cnt-1).
 * @return err_h NULL on success, ERR_VM_BLK_PIN_MISSING or ERR_VM_BLK_PIN_UNLINKED.
 */
static inline MUST_USE err_h vm_block_get_out(vm_obj_h* target, vm_block_h b, uint8_t id) {
  if (unlikely(id >= b->cfg.q_cnt)) return vm_block_err_pin_missing(b->cfg.block_idx, id, true);
  vm_obj_h obj = vm_block_get_outputs(b)[id];
  if (unlikely(!obj)) return vm_block_err_pin_unlinked(b->cfg.block_idx, id, true);
  *target = obj;
  return NULL;
}

// ===========================================================================
// 6. Runtime Evaluation, Spans & ENO
// ===========================================================================

/**
 * @brief Marks this call of @p b as failed without reporting (the error was
 * reported elsewhere, or is a latched standing condition).
 *
 * The fault is a per-call bit in the block's own cfg.rt, cleared before every
 * call, so a span owner and the blocks in its body each keep their own.
 * @param b Block whose current call failed.
 */
static inline void vm_block_mark_failed(vm_block_h b) {
  b->cfg.rt |= VM_BLK_RT_FAULT;
}

/**
 * @brief True when this call of @p b has failed so far (cfg.on_error acts on it).
 * @param b Block handle.
 * @return true if the current call has failed.
 */
static inline bool vm_block_failed(vm_block_h b) {
  return (b->cfg.rt & VM_BLK_RT_FAULT) != 0;
}

/**
 * @brief True in the first call of @p b since the program was started. What a block remembers of the pass before (its
 * enable, what it sent) is of the program before the stop: the devices may have been in the safe state since.
 * @param b Block handle.
 * @return true until the first call has returned.
 */
static inline bool vm_block_first_run(vm_block_h b) {
  return (b->cfg.rt & VM_BLK_RT_RAN) == 0;
}

/**
 * @brief Marks this call failed and reports @p cause wrapped with the block's identity, once per episode.
 *
 * An episode lasts while the block keeps failing with the same root cause: the first failure is reported, the
 * repeats are freed unreported (they still fail the call, so cfg.on_error acts). A call that passes, another root
 * cause or a new start of the program (vm_exec_control) ends it.
 * @param cause The failure; ownership passes to this function.
 * @param b     Block whose call failed.
 */
void vm_block_report_error(err_h cause, vm_block_h b);

/**
 * @brief Evaluates block enable status across en_cnt sources (0 = always enabled).
 *
 * VM_BLK_EN_ANY: enabled while one source is on. VM_BLK_EN_ALL: enabled while every source is on. A source that cannot
 * be read counts as off and is reported against @p b.
 * @param b Block handle.
 * @return true when the block runs on this pass.
 */
static inline bool vm_block_is_enabled(vm_block_h b) {
  // if no en inputs = active
  uint8_t n = b->cfg.en_cnt;
  if (n == 0) return true;

  const vm_accessor_t** en  = vm_block_get_en_list(b);
  const bool            all = (b->cfg.en_mode == VM_BLK_EN_ALL);
  for (uint8_t i = 0; i < n; i++) {
    bool  v = false;
    err_h e = VM_OBJ_SCALAR_GET(v, en[i]);
    if (unlikely(e)) {
      vm_block_report_error(e, b);
      v = false;  // fail closed
    }
    // check if one required or all
    if (all) {
      if (!v) return false;
    } else if (v) {
      return true;
    }
  }
  return all;
}

/**
 * @brief Writes the block's ENO object (when it has one). Only a change is written and touched.
 * @param b     Block handle.
 * @param state true: the block acted on this pass; false: it did not.
 */
static inline void vm_block_set_eno(vm_block_h b, bool state) {
  if (b->cfg.eno && b->cfg.eno->payload[0] != (uint8_t)state) {
    b->cfg.eno->payload[0] = (uint8_t)state;
    vm_obj_touch(b->cfg.eno);
  }
}

/**
 * @brief Returns the execution span stored in a block's custom data.
 * @param b Block handle.
 * @return The span, or NULL when the block has no room for one (custom_len < sizeof(vm_span_t)).
 */
static inline const vm_span_t* vm_block_get_span(vm_block_h b) {
  if (b->cfg.custom_len < sizeof(vm_span_t)) return NULL;
  return (const vm_span_t*)vm_block_get_custom_data(b);
}

/**
 * @brief Reports ERR_VM_EXEC_BAD_SPAN for @p b, once per load (a span is a standing condition).
 * @param b     Block that claimed or was given the bad range.
 * @param start First block index of the range.
 * @param end   End of the range (exclusive).
 */
void vm_block_report_bad_span(vm_block_h b, uint16_t start, uint16_t end);

/**
 * @brief Takes over the [start, end) range so the outer execution walk jumps over it.
 *
 * The range is stored in the block's own custom data. A block with no room for it, or an empty range, reports a bad
 * span and claims nothing: the walk then runs the following blocks inline.
 * @param b     Block claiming the range (its custom data holds vm_span_t).
 * @param start First block index of the range.
 * @param end   End of the range (exclusive).
 */
void vm_block_claim_span(vm_block_h b, uint16_t start, uint16_t end);

// ===========================================================================
// 7. Error Reporting & Execution Macros
// ===========================================================================

/** @brief Runs the body only while @p block is enabled: `IF_BLOCK_ENABLED(b) { ... }`. */
#define IF_BLOCK_ENABLED(block) if (vm_block_is_enabled(block))

/**
 * @brief Runs an err_h call, reporting failure with block context and marking the call failed.
 * @param call  Expression returning err_h (evaluated once).
 * @param block Block the call belongs to.
 */
#define BLOCK_CALL(call, block)               \
  do {                                        \
    err_h __bc_e = (call);                    \
    if (__bc_e) {                             \
      vm_block_report_error(__bc_e, (block)); \
    }                                         \
  } while (0)
