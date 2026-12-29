/**
 * @file vm_obj.h
 * @brief VM Object Model & Header Definitions
 *
 * VM object: a head plus a flexible-array payload holding one value or an array
 * of them, plus an optional 15-char tag. No parent pointer -- objects form a
 * tree only through other objects' PTR elements, resolved via accessor + id.
 *
 * Logic Flow:
 *   1. Types & Core Data Structures (Enums, Bitflags, Head & Object structs, assertions)
 *   2. Helpers (Type table lookups, element shifts, width determination, validation)
 *   3. Target APIs (geometry, payload & tag accessors)
 */
#pragma once

#include "vm_errors.h"

#ifndef likely
#define likely(x) __builtin_expect(!!(x), 1)
#endif
#ifndef unlikely
#define unlikely(x) __builtin_expect(!!(x), 0)
#endif

// ===========================================================================
// 1. Types & Core Data Structures
// ===========================================================================

/** @brief No ID, in every ID space of the VM: an unwired pin, no ENO, no object, an object not in a register. Never a
 * registry slot (the store allocates without binding under it). A heap object's ID is VM_OBJ_ID_DYN_BIT | its slot. */
#define VM_ID_NONE        0xFFFFu
/** @brief Bit of an object ID that marks a heap object: its ID is this bit | its slot in the heap register. */
#define VM_OBJ_ID_DYN_BIT 0x8000u

/** @brief Longest tag a 4-bit name_size can describe (4-bit size in obj head). */
#define VM_OBJ_NAME_MAX 15

/**
 * @brief Possible types of object items stored
 */
//#ref-enum @alias VM Data Type
typedef enum vm_obj_t_e {
  VM_OBJ_NONE = 0,  //@alias Empty @description Empty: no payload type
  VM_OBJ_PTR  = 1,  //@alias Object Reference @description Object reference: reference to another VM object (wire: 2B, mem: 4B)
  VM_OBJ_U8   = 2,  //@alias Unsigned 8-bit Integer @description Unsigned 8-bit integer (wire: 1B, mem: 1B)
  VM_OBJ_U32  = 3,  //@alias Unsigned 32-bit Integer @description Unsigned 32-bit integer (wire: 4B, mem: 4B)
  VM_OBJ_I32  = 4,  //@alias Signed 32-bit Integer @description Signed 32-bit integer (wire: 4B, mem: 4B)
  VM_OBJ_F    = 5,  //@alias Float @description 32-bit float (wire: 4B, mem: 4B)
  VM_OBJ_B    = 6,  //@alias Boolean @description Boolean (wire: 1B, mem: 1B)
  VM_OBJ_STR  = 7,  //@alias Text @description Text string (wire: 1B, mem: 1B)
} vm_obj_t_e;

/** @brief The object's flags: the bits of vm_obj_head_t.f in their order, and the flag byte of the wire head
 * (vm_wire.h). The app sets mutable, retentive and usr_protected; tagged and dynamic are the board's. */
//#ref-defines vm_obj_flag @alias Object Flags @prefix VM_OBJ_F_
#define VM_OBJ_F_MUTABLE       (1u << 0)  //@alias Writable @description Writable at run time
#define VM_OBJ_F_TAGGED        (1u << 3)  //@alias Named by the board @description Named by the board
#define VM_OBJ_F_RETENTIVE     (1u << 4)  //@alias Retained @description Retained after restart
#define VM_OBJ_F_DYNAMIC       (1u << 5)  //@alias Heap object @description Heap object
#define VM_OBJ_F_USR_PROTECTED (1u << 6)  //@alias User-protected @description User runtime writes refused
// Bits 1, 2 and 7 are not used: sent as 0, ignored when read (bits 1 and 7 of the head are the board's own: list, every_write).

/** @brief Bytes of the object head on the wire: the head is four bytes there too, but in an explicit layout
 * (vm_wire_head_t, vm_wire.h), not as the compiler lays out vm_obj_head_t. */
#define VM_OBJ_HEAD_WIRE_SIZE 4u

/** @brief Bytes of a PTR element on the wire: its child's u16 object ID (SET_DATA records, both directions).
 * In memory a PTR is a pointer, 4 bytes on the board. */
#define VM_OBJ_PTR_WIRE_SIZE 2u

/**
 * @brief Object head describing every existing object.
 */
typedef struct __attribute__((aligned(4))) vm_obj_head_t {
  uint16_t payload_size;  /**< Bytes of the payload: its items, not the tag */
  struct {
    uint8_t obj_t     : 4;  /**< Type of the items (vm_obj_t_e) */
    uint8_t name_size : 4;  /**< Bytes of the tag, 0 for none (VM_OBJ_NAME_MAX at most) */
  } d;
  struct {
    uint8_t mutable       : 1;  /**< VM_OBJ_F_MUTABLE */
    uint8_t list          : 1;  /**< The board's, never on the wire: made of a JSON list, so it goes out as one, also with
                                     one item or none (vm_obj_json.h) */
    uint8_t _unused       : 1;  /**< Bit 2: not used, sent as 0 */
    uint8_t tagged        : 1;  /**< VM_OBJ_F_TAGGED: named by the board */
    uint8_t retentive     : 1;  /**< VM_OBJ_F_RETENTIVE */
    uint8_t dynamic       : 1;  /**< VM_OBJ_F_DYNAMIC: a heap object */
    uint8_t usr_protected : 1;  /**< VM_OBJ_F_USR_PROTECTED */
    uint8_t every_write   : 1;  /**< The board's, never on the wire: every write is a change (vm_obj_write_counts) */
  } f;
} vm_obj_head_t;

_Static_assert(sizeof(vm_obj_head_t) == 4, "vm_obj_head_t must stay 4 bytes");

/**
 * @brief A window of the program's writes: the number every write gets until the VM closes it, before each sample (a
 * pass's end, a stop of block mode). It starts at 1 and only grows; 0 is never written.
 */
typedef uint32_t vm_pass_t;

/**
 * @brief VM object: the head, the window of its last change, then the payload (and the tag after it).
 */
typedef struct vm_obj_t {
  vm_obj_head_t head;       /**< The object's head */
  vm_pass_t     changed;    /**< The window its value last changed in (vm_obj_touch), a heap object's first the one
                                 it was made in; 0: not since the program was loaded */
  uint8_t       payload[];  /**< The payload items, then the tag if any */
} vm_obj_t;

/**
 * @brief Object handle used across all files
 */
typedef vm_obj_t* vm_obj_h;

/**
 * @brief Bytes of an object's head in memory: the header and the window, before the payload. Only in memory: the wire
 * has its own head (vm_wire_head_t), and the app's arena size counts these 8 bytes.
 */
#define VM_OBJ_MEM_HEAD_SIZE 8u
_Static_assert(offsetof(vm_obj_t, payload) == VM_OBJ_MEM_HEAD_SIZE, "payload follows the head and the window");

/** @brief The window open now: what a write gets. Written by the VM task only (vm_obj_pass_close). */
extern vm_pass_t g_vm_pass;

/**
 * @brief Marks `o` as changed in the open window: a write changed its value, so it gets the window. Not a block's
 * concern: the stores call it.
 * @param o Object written.
 */
static __always_inline void vm_obj_touch(vm_obj_h o) {
  o->changed = g_vm_pass;
}

/**
 * @brief Whether a write of `o` changes it: its bytes differ (`differs`), or every write of it counts (every_write: a
 * value a screen's chart takes at every write, vm_screen_adapter's EVERY), the same value again too. A block's ENO
 * counts its changes only.
 * @param o Object written.
 * @param differs Whether the written bytes differ from the stored ones.
 * @return true when the write counts as a change.
 */
static __always_inline bool vm_obj_write_counts(vm_obj_h o, bool differs) {
  return differs || o->head.f.every_write;
}

/**
 * @brief Closes the open window: what is written from now on is newer than anything a reader has seen.
 */
static __always_inline void vm_obj_pass_close(void) {
  g_vm_pass++;
}

/**
 * @brief Whether `o` changed since a reader's window. A reader of changes keeps `from`, the open window when it last
 * looked (g_vm_pass, after vm_obj_pass_close), and asks whether the object changed since. A reader that never looked
 * keeps 0: everything is new to it.
 * @param o Object asked about.
 * @param from Window the reader last looked at.
 * @return true when a write changed it in `from` or later.
 */
static __always_inline bool vm_obj_changed_since(vm_obj_h o, vm_pass_t from) {
  return o->changed >= from;
}

// ===========================================================================
// 2. Helpers (Type Shifts, Widths & Validation)
// ===========================================================================

/**
 * @brief Whether a pointer is 4 bytes: the board (VM_PTR_32). The asserts under it pin the sizes the app's arena size
 * counts on. A pointer is 8 bytes on a 64-bit PC, where the host tests run the VM.
 */
#define VM_PTR_32    (UINTPTR_MAX == UINT32_MAX)
/** @brief log2 of a pointer's width in bytes. */
#define VM_PTR_SHIFT (VM_PTR_32 ? 2u : 3u)
_Static_assert(sizeof(void*) == (1u << VM_PTR_SHIFT), "a pointer is 4 or 8 bytes");

/** @brief log2 of an element's width in memory, two bits for each value of the 4-bit obj_t field (NONE and unused
 * encodings: 0). A constant, not a table: a table is read from flash on every access of a value. */
#define VM_OBJ_TYPE_SHIFTS \
  ((VM_PTR_SHIFT << (2 * VM_OBJ_PTR)) | (2u << (2 * VM_OBJ_U32)) | (2u << (2 * VM_OBJ_I32)) | (2u << (2 * VM_OBJ_F)))

/**
 * @brief Whether `t` is a real type: PTR to STR.
 * @param t Type value (vm_obj_t_e).
 * @return true for a real type.
 */
static inline bool vm_type_ok(uint8_t t) {
  return t >= VM_OBJ_PTR && t <= VM_OBJ_STR;
}

/**
 * @brief Whether `t` is a stored scalar: U8 to STR, not PTR.
 * @param t Type value (vm_obj_t_e).
 * @return true for a stored scalar.
 */
static inline bool vm_type_is_scalar(uint8_t t) {
  return t >= VM_OBJ_U8 && t <= VM_OBJ_STR;
}

/**
 * @brief log2 of the width of one element of type `t` in memory.
 * @param t Type value (vm_obj_t_e); its 4-bit field is used.
 * @return The shift; 0 for an unused encoding.
 */
static inline uint32_t vm_type_shift(uint8_t t) {
  return (VM_OBJ_TYPE_SHIFTS >> (2u * (t & 0x0Fu))) & 3u;
}

/**
 * @brief Bytes of one element of type `t` in memory.
 * @param t Type (vm_obj_t_e).
 * @return The width; 0 for a type that is not real.
 */
static inline uint8_t vm_type_width(vm_obj_t_e t) {
  return vm_type_ok(t) ? (uint8_t)(1u << vm_type_shift(t)) : 0;
}

// ===========================================================================
// 3. Target APIs (Object Inspection)
// ===========================================================================

/**
 * @brief The payload's size in bytes.
 * @param obj Object.
 * @return The size.
 */
static inline uint16_t vm_obj_get_payload_size(vm_obj_h obj) {
  return obj->head.payload_size;
}

/**
 * @brief Bytes of one element of the object.
 * @param obj Object.
 * @return The width; 0 for a type that is not real.
 */
static inline uint8_t vm_obj_get_type_size(vm_obj_h obj) {
  return vm_type_width(obj->head.d.obj_t);
}

/**
 * @brief Elements in the payload.
 * @param obj Object.
 * @return The count; 0 for a type that is not real.
 */
static inline uint16_t vm_obj_get_items_cnt(vm_obj_h obj) {
  return vm_type_ok(obj->head.d.obj_t) ? (uint16_t)(obj->head.payload_size >> vm_type_shift(obj->head.d.obj_t)) : 0;
}

/**
 * @brief Bytes of the whole object in memory: head, window, payload and tag.
 * @param obj Object.
 * @return The total size.
 */
static inline uint32_t vm_obj_get_total_size(vm_obj_h obj) {
  return VM_OBJ_MEM_HEAD_SIZE + obj->head.payload_size + obj->head.d.name_size;
}

/**
 * @brief The payload's address.
 * @param obj Object.
 * @return The address; NULL when the payload is empty.
 */
static inline uint8_t* vm_obj_get_payload_ptr(vm_obj_h obj) {
  return obj->head.payload_size != 0 ? obj->payload : NULL;
}

/**
 * @brief Address of element `i`.
 * @param obj Object.
 * @param i Element index.
 * @return The address; NULL past the end or for a type that is not real.
 */
static inline uint8_t* vm_obj_get_elem_ptr(vm_obj_h obj, uint32_t i) {
  const uint8_t t = obj->head.d.obj_t;
  if (unlikely(!vm_type_ok(t) || i > UINT16_MAX)) return NULL;
  const uint32_t off = i << vm_type_shift(t);
  return likely(off < obj->head.payload_size) ? obj->payload + off : NULL;
}

/**
 * @brief The object's tag: its name, `name_size` bytes, not NUL-terminated.
 * @param obj Object.
 * @param[out] out_len Receives the tag's length.
 * @return The tag's bytes; NULL for an object without a name.
 */
static inline const char* vm_obj_get_tag(vm_obj_h obj, uint8_t* out_len) {
  if (!obj->head.f.tagged) return NULL;
  *out_len = obj->head.d.name_size;
  return (const char*)(obj->payload + obj->head.payload_size);
}
