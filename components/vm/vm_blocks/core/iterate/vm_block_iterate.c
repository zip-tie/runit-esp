/**
 * @file vm_block_iterate.c
 * @brief The ITERATE block (VM_BLK_ITERATE): runs its span once per element of an array, linking each element in turn.
 */
#include "kconfig/vm_core.h"
#include "vm_blocks.h"
#include "vm_exec.h"

/*
 *           -------------
 *  ->EN     |           | ->ENO
 *  ->ARRAY  |  ITERATE  | ->INDEX
 *           | (SPAN RUN)| ->ITEM
 *           |           | ->POSITION
 *           -------------
 *
 *  VM_BLK_ITERATE -- runs the blocks of its span once per element of ARRAY, within one pass (FOR over the elements).
 *  Before each turn INDEX is the element's position and ITEM, a pointer cell, is linked to the element: the object
 *  that element of an array of objects holds, so the blocks below read and write the element itself through ITEM.
 *  An array of numbers has no object per element: ITEM is left as it is and the body takes INDEX. ARRAY is resolved
 *  again every turn (a block of the body may change it), and the loop ends at its end or at the turn budget.
 *
 *  With `flat` the elements are the base items of ARRAY and of every array inside it, at any depth and of any length,
 *  first to last: each number of an array of numbers is one, a text is one. ITEM is linked to the innermost array and
 *  POSITION is the place in it (ITEM[POSITION] is the item; a text is ITEM itself), INDEX counts them all.
 */

/** @brief The state of an ITERATE block: the span it runs, its turn budget, its flags and what it walks. */
typedef struct vm_iterate_code_t {
  vm_span_t span;  /**< The span of blocks run once per element */
  uint16_t  max_turns;  /**< Turn budget per pass */
  uint8_t   rt;  /**< Runtime flags: VM_ITER_RT_* */
  uint8_t   flat;  /**< 1: every base item of nested arrays, 0: the elements of ARRAY */
} vm_iterate_code_t;

/** @brief The inputs of the ITERATE block. */
typedef enum vm_in_iterate_e {
  VM_IN_ITER_ARRAY = 0,  /**< The array walked */
} vm_in_iterate_e;

/** @brief The outputs of the ITERATE block. */
typedef enum vm_out_iterate_e {
  VM_OUT_ITER_INDEX = 0,  /**< The element's position, published before each turn */
  VM_OUT_ITER_ITEM,  /**< A pointer cell linked to the element's object before each turn */
  VM_OUT_ITER_POSITION,  /**< The place of the item in the array ITEM points at (flat), else as INDEX */
} vm_out_iterate_e;

_Static_assert(offsetof(vm_iterate_code_t, span) == 0, "vm_block_span() reads the span off custom_data head");
_Static_assert(sizeof(vm_iterate_code_t) == 8, "wire format header size");

/** @brief Bit of `rt`: a bad loop was reported; cleared when a loop runs to its end. */
#define VM_ITER_RT_BAD     0x01u
/** @brief Reason of a bad loop: the turn budget was used up (the same reason as FOR's). */
#define VM_ITER_BAD_CAPPED 0u

/**
 * @brief Fails the block when the loop reaches its turn budget, and reports it once until a loop runs to its end.
 * @param[in]     b     The block
 * @param[in,out] c     The block's state (its RT_BAD flag)
 * @param[in]     turns The turns run so far
 */
static void vm_iter_capped(vm_block_h b, vm_iterate_code_t* c, uint32_t turns) {
  vm_block_mark_failed(b);
  if (c->rt & VM_ITER_RT_BAD) return;
  c->rt |= VM_ITER_RT_BAD;  // reported once, until a loop has run to its end again
  vm_block_report_error(ERR_NEW(ERR_VM_FOR_BAD_LOOP, .block_idx = b->cfg.block_idx, .turns = turns,
                                .cap = c->max_turns, .reason = VM_ITER_BAD_CAPPED), b);
}

/** @brief What one turn works on. */
typedef struct {
  bool     found;     /**< false: the loop is at its end */
  bool     links;     /**< ITEM is linked to `item` */
  vm_obj_h item;      /**< The object of the element; flat: the array the item is in, or the text */
  uint32_t position;  /**< The place in the array */
} vm_iter_turn_t;

/**
 * @brief Finds the base item `*left` items further in `o` and the arrays inside it.
 * @param[in]     o     The object walked; NULL holds none
 * @param[in]     acc   ARRAY, named by the error
 * @param[in]     depth How many arrays `o` is inside
 * @param[in,out] left  Items to pass over; what is left of them when `o` has fewer
 * @param[out]    turn  The item, when found
 * @return NULL, or ERR_VM_ACC_DEPTH_EXCEEDED for arrays nested deeper than a path can go
 */
static MUST_USE err_h vm_iter_base_item(vm_obj_h o, const vm_accessor_t* acc, uint8_t depth, uint32_t* left,
                                        vm_iter_turn_t* turn) {
  if (!o) return NULL;
  const vm_obj_payload_t p = vm_make_payload(o);
  if (p.type != VM_OBJ_PTR) {
    const uint32_t items = p.type == VM_OBJ_STR ? 1u : p.count;
    if (*left < items) {
      *turn = (vm_iter_turn_t){.found = true, .links = true, .item = o, .position = *left};
    } else {
      *left -= items;
    }
    return NULL;
  }
  ERR_CHECK(depth < CONFIG_VM_ACCESSOR_MAX_DEPTH, ERR_VM_ACC_DEPTH_EXCEEDED, .id = acc->id);
  for (uint16_t i = 0; i < p.count && !turn->found; i++) {
    ERR_TRY(vm_iter_base_item(((vm_obj_h*)p.ptr)[i], acc, (uint8_t)(depth + 1u), left, turn));
  }
  return NULL;
}

/**
 * @brief The element of turn `i` as the array is now: the whole object ARRAY names. A path that ends on a pointer
 * element names the object linked there, so an outer loop's ITEM can be walked too.
 * @param[in]  b    The block
 * @param[in]  i    The turn, from 0
 * @param[out] turn The element; not found past the end
 * @return The error of resolving the array, else NULL
 */
static MUST_USE err_h vm_iter_turn(vm_block_h b, uint32_t i, vm_iter_turn_t* turn) {
  *turn = (vm_iter_turn_t){0};
  const vm_accessor_t* acc = vm_block_get_inputs(b)[VM_IN_ITER_ARRAY];
  vm_obj_h arr = NULL;
  ERR_TRY(vm_obj_get_obj(&arr, acc));
  if (((const vm_iterate_code_t*)vm_block_get_custom_data(b))->flat) {
    uint32_t left = i;
    return vm_iter_base_item(arr, acc, 0, &left, turn);
  }
  const vm_obj_payload_t p = vm_make_payload(arr);
  if (i >= p.count) return NULL;
  const bool links = p.type == VM_OBJ_PTR;
  *turn = (vm_iter_turn_t){
      .found = true, .links = links, .item = links ? ((vm_obj_h*)p.ptr)[i] : NULL, .position = i};
  return NULL;
}

/**
 * @brief Publishes turn `i` on the outputs the block has.
 * @param[in] b    The block
 * @param[in] i    The turn
 * @param[in] turn Its element
 * @return NULL, or the error of the write that failed
 */
static MUST_USE err_h vm_iter_publish(vm_block_h b, uint32_t i, const vm_iter_turn_t* turn) {
  vm_obj_h* q = vm_block_get_outputs(b);
  if (b->cfg.q_cnt > VM_OUT_ITER_INDEX) ERR_TRY(VM_OBJ_SET_SCALAR(i, q[VM_OUT_ITER_INDEX]));
  if (b->cfg.q_cnt > VM_OUT_ITER_ITEM && turn->links) ERR_TRY(vm_obj_link_direct(q[VM_OUT_ITER_ITEM], 0, turn->item));
  if (b->cfg.q_cnt > VM_OUT_ITER_POSITION) ERR_TRY(VM_OBJ_SET_SCALAR(turn->position, q[VM_OUT_ITER_POSITION]));
  return NULL;
}

/**
 * @brief The ITERATE run function: runs the span once per element within one pass, up to the turn budget. ENO is on
 * while the loop runs; not enabled, or with no elements, it is off.
 * @param[in] b The block
 */
static VM_HOT void vm_blk_iterate(vm_block_h b) {
  const vm_span_t* sp = vm_block_get_span(b);
  const vm_span_t range = sp ? *sp : (vm_span_t){0, 0};
  vm_block_claim_span(b, range.start, range.end);

  vm_iterate_code_t* c = (vm_iterate_code_t*)vm_block_get_custom_data(b);
  vm_iter_turn_t turn = {0};
  const bool go = (b->cfg.rt & VM_BLK_RT_SPAN) && vm_block_is_enabled(b) && vm_block_check(b, vm_iter_turn(b, 0, &turn));
  vm_block_set_eno(b, go && turn.found);
  if (!go || !turn.found) return;

  for (uint32_t i = 0; turn.found;) {
    if (unlikely(i >= c->max_turns)) {
      vm_iter_capped(b, c, i);
      return;
    }
    if (!vm_block_check(b, vm_iter_publish(b, i, &turn))) return;

    vm_exec_run_range(range.start, range.end);
    if (vm_exec_cancelled()) return;
    if (!vm_block_check(b, vm_iter_turn(b, ++i, &turn))) return;
  }

  c->rt &= (uint8_t)~VM_ITER_RT_BAD;
}

// Iterate over
VM_BLOCK_TYPE_DEFINE(VM_BLK_ITERATE, 22, .run = vm_blk_iterate, .max_in = 1, .max_q = 3, .required_in = 0x1u,
                     .state_len = sizeof(vm_iterate_code_t));
