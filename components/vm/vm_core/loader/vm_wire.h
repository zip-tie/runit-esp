/**
 * @file vm_wire.h
 * @brief Wire records of the VM router (MODULE_ID_VM, vm_router.h) and of VM telemetry.
 *
 * Every record the app sends to build, run and watch a program, as packed
 * little-endian structs. The router (vm_router.c), the loader and vm_sub
 * read and write records through these.
 *
 * A struct is the fixed part of a record; any variable arrays follow it, in order. A batch
 * packet body is its head, vm_wire_count_t, followed by that many records.
 */
#pragma once

#include "vm_obj.h"

// ===========================================================================
// OPEN, the head of a batch
// ===========================================================================

/** @brief The head of a batch (ADD_OBJECTS, DATA, ADD_ACCESSORS, SUBSCRIBE): the number of records after it. */
typedef struct __packed {
  uint8_t n;  /**< Number of records that follow */
} vm_wire_count_t;
_Static_assert(sizeof(vm_wire_count_t) == 1, "batch head");

/** @brief The OPEN body: the slot counts of the three registries and the arena size of the program. */
typedef struct __packed {
  uint16_t obj_cnt;     /**< Object slots */
  uint16_t acc_cnt;     /**< Accessor slots */
  uint16_t blk_cnt;     /**< Block slots */
  uint32_t total_size;  /**< Arena size in bytes reserved for the program */
} vm_wire_open_t;
_Static_assert(sizeof(vm_wire_open_t) == 10, "OPEN body is 10 bytes");

// ===========================================================================
// ADD_OBJECTS (also the telemetry describe record)
// ===========================================================================

/* The object head on the wire: four bytes, explicit layout, not the compiler's bitfield layout.
 *   [0..1] u16 payload_size (LE)
 *   [2]    bits 0..3 element type (vm_obj_t_e), bits 4..7 name length (0..15)
 *   [3]    flags, the object's VM_OBJ_F_* (vm_obj.h)
 * Built and read only with vm_wire_head_pack / _unpack. */
/** @brief Mask of the element type (vm_obj_t_e) in the type and name byte of the wire head. */
#define VM_WIRE_HEAD_TYPE_MASK  0x0Fu
/** @brief Shift of the name length in the type and name byte of the wire head. */
#define VM_WIRE_HEAD_NAME_SHIFT 4u

/** @brief The object head as it is on the wire (VM_OBJ_HEAD_WIRE_SIZE bytes). */
typedef struct __packed {
  uint16_t payload_size;  /**< Payload size in bytes */
  uint8_t  type_name;     /**< Element type | name length << 4 */
  uint8_t  flags;         /**< The object's VM_OBJ_F_* flags */
} vm_wire_head_t;
_Static_assert(sizeof(vm_wire_head_t) == VM_OBJ_HEAD_WIRE_SIZE, "the object head is 4 bytes on the wire");

/** @brief An ADD_OBJECTS record head: the object's ID and its head. The name bytes follow it. */
typedef struct __packed {
  uint16_t       id;    /**< Object registry ID */
  vm_wire_head_t head;  /**< The object head */
} vm_wire_obj_t;
_Static_assert(sizeof(vm_wire_obj_t) == 2 + VM_OBJ_HEAD_WIRE_SIZE, "ADD_OBJECTS record head");

/**
 * @brief Converts a wire head to an object head.
 *
 * Only the shape and the flags the app may set come over: mutable, retentive, usr_protected (tagged and dynamic are
 * the board's).
 * @param w Wire head.
 * @return The object head.
 */
static inline vm_obj_head_t vm_wire_head_unpack(const vm_wire_head_t* w) {
  vm_obj_head_t h = {0};
  h.payload_size = w->payload_size;
  h.d.obj_t = w->type_name & VM_WIRE_HEAD_TYPE_MASK;
  h.d.name_size = (uint8_t)(w->type_name >> VM_WIRE_HEAD_NAME_SHIFT);
  h.f.mutable = (w->flags & VM_OBJ_F_MUTABLE) != 0;
  h.f.retentive = (w->flags & VM_OBJ_F_RETENTIVE) != 0;
  h.f.usr_protected = (w->flags & VM_OBJ_F_USR_PROTECTED) != 0;
  return h;
}

/**
 * @brief Converts an object head to a wire head (telemetry).
 * @param h        Object head.
 * @param name_len Length of the name the record carries (0 when it has none; sets the TAGGED flag when set).
 * @return The wire head.
 */
static inline vm_wire_head_t vm_wire_head_pack(const vm_obj_head_t* h, uint8_t name_len) {
  vm_wire_head_t w = {.payload_size = h->payload_size,
                      .type_name = (uint8_t)((h->d.obj_t & VM_WIRE_HEAD_TYPE_MASK) | (name_len << VM_WIRE_HEAD_NAME_SHIFT))};
  w.flags = (uint8_t)((h->f.mutable ? VM_OBJ_F_MUTABLE : 0) |
                      (name_len ? VM_OBJ_F_TAGGED : 0) | (h->f.retentive ? VM_OBJ_F_RETENTIVE : 0) |
                      (h->f.dynamic ? VM_OBJ_F_DYNAMIC : 0) | (h->f.usr_protected ? VM_OBJ_F_USR_PROTECTED : 0));
  return w;
}

// ===========================================================================
// DATA (also the telemetry value record)
// ===========================================================================

/** @brief A DATA record head: the object's ID, the first element and the byte length of the data that follows. */
typedef struct __packed {
  uint16_t id;         /**< Object registry ID */
  uint16_t start_idx;  /**< First element the data writes (in elements, not bytes) */
  uint16_t byte_len;   /**< Length of the data that follows, in bytes */
} vm_wire_data_t;
_Static_assert(sizeof(vm_wire_data_t) == 6, "DATA record head");

// ===========================================================================
// ADD_ACCESSORS and their index steps
// ===========================================================================

/** @brief An ADD_ACCESSORS record head: the accessor's ID, its root object and the index steps that follow. */
typedef struct __packed {
  uint16_t acc_id;       /**< Accessor registry ID */
  uint16_t root_obj_id;  /**< Root object of the path */
  uint8_t  idx_count;    /**< Number of index steps */
  uint8_t  idx_len;      /**< Length of the index steps that follow, in bytes */
} vm_wire_acc_t;
_Static_assert(sizeof(vm_wire_acc_t) == 6, "ADD_ACCESSORS record head");

/** @brief An index step that is a fixed literal value. */
typedef struct __packed {
  uint8_t  kind;   /**< VM_IDX_LITERAL */
  uint32_t value;  /**< The literal index */
} vm_wire_idx_literal_t;
_Static_assert(sizeof(vm_wire_idx_literal_t) == 5, "literal step");

/** @brief An index step that reads another accessor. */
typedef struct __packed {
  uint8_t  kind;    /**< VM_IDX_REF */
  uint16_t acc_id;  /**< The accessor whose value is the index */
} vm_wire_idx_ref_t;
_Static_assert(sizeof(vm_wire_idx_ref_t) == 3, "reference step");

/** @brief An index step that selects a child object by name. The name bytes follow the step. */
typedef struct __packed {
  uint8_t kind;      /**< VM_IDX_NAME */
  uint8_t name_len;  /**< Length of the name that follows, in bytes */
} vm_wire_idx_name_t;
_Static_assert(sizeof(vm_wire_idx_name_t) == 2, "name step");

// ===========================================================================
// ADD_BLOCK
// ===========================================================================

/**
 * @brief The fixed part of an ADD_BLOCK record: the block's ID, its shape and its ENO object.
 *
 * Then follow the input accessor IDs, the output object IDs, the enable accessor IDs (uint16 each) and the custom data.
 */
typedef struct __packed {
  uint16_t blk_id;       /**< Block registry ID */
  uint16_t block_idx;    /**< Visual block identifier */
  uint8_t  block_type;   /**< Palette entry index */
  uint8_t  in_cnt;       /**< Input pin count */
  uint8_t  q_cnt;        /**< Output pin count */
  uint8_t  en_cnt;       /**< Enable source count */
  uint8_t  en_mode;      /**< VM_BLK_EN_ANY / _ALL */
  uint8_t  on_error;     /**< VM_BLK_ERR_STOP / _CONTINUE */
  uint16_t custom_len;   /**< Private custom data length in bytes */
  uint16_t eno_obj_id;   /**< ENO object ID (VM_ID_NONE if none) */
} vm_wire_block_t;
_Static_assert(sizeof(vm_wire_block_t) == 14, "ADD_BLOCK fixed part");

/**
 * @brief The fixed part of a PATCH_BLOCK record: which bytes of a loaded block's custom data change.
 * Then follow the new bytes and a mask of as many bytes: a bit of the custom data changes where the mask has a 1.
 */
typedef struct __packed {
  uint16_t blk_id;  /**< Block registry ID */
  uint16_t offset;  /**< First byte of the custom data that changes */
  uint16_t len;     /**< Bytes of the new data, and of the mask after it */
} vm_wire_patch_t;
_Static_assert(sizeof(vm_wire_patch_t) == 6, "PATCH_BLOCK fixed part");

// ===========================================================================
// SUBSCRIBE, EXEC, SPEED, STATUS
// ===========================================================================

/** @brief One SUBSCRIBE record: the ID of an object to telemeter. */
typedef struct __packed {
  uint16_t id;  /**< Object registry ID (VM_OBJ_ID_DYN_BIT set for heap objects) */
} vm_wire_sub_t;
_Static_assert(sizeof(vm_wire_sub_t) == 2, "SUBSCRIBE record");

/** @brief The EXEC body: the run command. */
typedef struct __packed {
  uint8_t command;  /**< vm_exec_command_e */
} vm_wire_exec_t;
_Static_assert(sizeof(vm_wire_exec_t) == 1, "EXEC body");

/** @brief The SPEED body: the slow-motion factor and the program time a stepped pass adds. */
typedef struct __packed {
  uint16_t factor;   /**< Slow-motion factor (1 is normal speed) */
  uint16_t step_ms;  /**< Program time a stepped pass adds, ms (0: time stands still while stepping) */
} vm_wire_speed_t;
_Static_assert(sizeof(vm_wire_speed_t) == 4, "SPEED body");

/** @brief The answer of STATUS: what the VM is doing and what it holds. */
typedef struct __packed {
  uint8_t mode;             /**< vm_run_mode_e */
  uint8_t load_state;       /**< vm_load_state_e */
  uint8_t ready;            /**< 1: a program is loaded and every slot OPEN declared was uploaded (EXEC can start it) */
  uint8_t fault_latched;    /**< 1: a critical device fault latched; every start is refused until EXEC ACK_FAULT */
  uint16_t fault_device;    /**< The device of the latched fault; meaningful only while fault_latched */
  uint16_t slowdown;        /**< Slow-motion factor (1 is normal speed) */
  uint32_t pass_count;      /**< Passes completed since the statistics were last reset */
  uint32_t last_pass_us;    /**< Duration of the last pass */
  uint32_t arena_used;      /**< Bytes of the program arena in use */
  uint16_t next_block;      /**< Block the next NEXT runs: the one parked before, in block mode; 0 between two passes
                             *   in block mode; 0xFFFF otherwise */
} vm_wire_status_t;
_Static_assert(sizeof(vm_wire_status_t) == 22, "STATUS answer");
