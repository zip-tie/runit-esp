/**
 * @file vm_block_device.h
 * @brief The engine behind the device blocks: one block type per device contract, all running one shared body.
 */
#pragma once
#include "sys_device.h"
#include "vm_blocks.h"

/*
 *            ---------------
 *  ->EN      |             | ->ENO
 *  (->ARG0)  |  <contract> | ->RESULT
 *  (->ARG1)  |             |
 *  (->ARG2)  ---------------
 *
 *  One block type per device contract (IO, HBRIDGE, POWER_MONITOR, POWER_SUPPLY, POWER_USB_PD, POWER_VREG), one
 *  engine for all of them. The block's state names the device and the operation of the contract; the operation's
 *  argument fields are the inputs, in the order of the argument struct (without the device and the op), and the
 *  result of a read operation is output 0.
 *
 *  - An input that is not wired uses its constant from the state (`k`). A wired input is converted to the field's type
 *    (rounded, saturated); the device range-checks. A field with a scale (HBRIDGE drive: percent, wire steps = x40.95)
 *    takes a float, in the block's unit, from the input and from the constant alike (the constant is stored as a float).
 *    A field with a limit (`lim`: HBRIDGE drive, ±4095 steps = ±100 %) is saturated to it instead, input and constant
 *    alike: a speed past full is full speed, not a failed call. The first held value is reported (ERR_VM_DEV_HELD, in
 *    the block's unit: 255 % for a drive), then not again until a pass sends every value in range.
 *  - Operations come in three kinds (vm_dev_act_e):
 *      CHANGE  a setting: sent on the first enabled pass and whenever an argument changed (write-on-change);
 *      EDGE    an action (toggle, brake, coast, reset): sent once per rising edge of the enable;
 *      READ    a reading: asked on every enabled pass, written to output 0 (gate it with PERIODIC to ask less often).
 *  - While the block is not enabled it can send one idle operation of the same contract (`idle_op`, 0 = hold what
 *    the device has): the address fields (pin / channel; none for a contract of a single thing) are the ones last
 *    sent, the other fields are `idle_k`.
 *  - A read result is output 0; a result of several values (USB_PD limits, a fault, the TPS55289 protection) fills
 *    outputs 0, 1, ... in the order the device answers. A result with an `rscale` is a float in the block's unit: the
 *    wire value divided by it (a voltage: mV on the wire, volts on the output). Voltages are volts in the blocks, inputs
 *    (scale 1000) and outputs alike; currents stay mA.
 *  - ENO: a CHANGE / READ block is true while its device accepts the calls this pass; an EDGE block pulses on the pass
 *    it fired. A failed call is reported and clears ENO. A read whose value is not there yet (a sensor before its first
 *    reading, a remote device's copy) clears ENO and is no error: the outputs stay.
 *
 *  What an operation takes is in the contract's table (vm_block_device.c); the shape is checked once at load.
 */

/** @brief The most argument fields (inputs) one operation takes; the size of the per-field arrays. */
#define VM_DEV_FIELDS_MAX  6u
/** @brief The most outputs a read operation fills. */
#define VM_DEV_RESULTS_MAX 4u
/** @brief The size of the packed argument buffer: the largest packed argument struct of the tables. */
#define VM_DEV_ARGS_BYTES  24u

/** @brief The wire type of an argument or of a value of an answer: its size and range. */
//#ref-enum @alias Value on the wire
typedef enum vm_dev_ftype_e : uint8_t {
  VM_DEV_F_NONE = 0,  //@alias None @description No value
  VM_DEV_F_U8 = 1,    //@alias u8
  VM_DEV_F_I16 = 2,   //@alias i16
  VM_DEV_F_U32 = 3,   //@alias u32
  VM_DEV_F_I32 = 4,   //@alias i32
  VM_DEV_F_B = 5,     //@alias Yes or no @description One byte, 0 or 1: a wired value under a half is 0
  VM_DEV_F_U16 = 6,   //@alias u16
  VM_DEV_F_I8 = 7,    //@alias i8
  VM_DEV_F_F32 = 8,   //@alias float @description An argument of it has a scale: 1 as it is
} vm_dev_ftype_e;
//#end-ref-enum

/** @brief What a read operation answers (rtype): none, one value, or two or four values filling outputs 0, 1, ... */
#define VM_DEV_R_NONE  {VM_DEV_F_NONE}
#define VM_DEV_R_U8    {VM_DEV_F_U8}
#define VM_DEV_R_I32   {VM_DEV_F_I32}
#define VM_DEV_R_I32X2 {VM_DEV_F_I32, VM_DEV_F_I32}
#define VM_DEV_R_U8X2  {VM_DEV_F_U8, VM_DEV_F_U8}
#define VM_DEV_R_U8X4  {VM_DEV_F_U8, VM_DEV_F_U8, VM_DEV_F_U8, VM_DEV_F_U8}

/** @brief How an operation is driven: a setting, an action, or a reading. */
//#ref-enum @alias How an operation runs
typedef enum vm_dev_act_e : uint8_t {
  VM_DEV_ACT_CHANGE = 0,  //@alias Setting @description Sent when a value changes
  VM_DEV_ACT_EDGE = 1,    //@alias Action @description Sent once per enable
  VM_DEV_ACT_READ = 2,    //@alias Reading @description Asked on every pass
} vm_dev_act_e;
//#end-ref-enum

/** @brief One operation of a contract: its op ID, how it is driven and its packed argument fields. */
typedef struct vm_dev_op_t {
  uint16_t op;                               /**< The contract's operation ID */
  vm_dev_act_e act;                          /**< How it is driven */
  uint8_t nfield;                            /**< Argument fields; the first is the address (pin / channel) */
  vm_dev_ftype_e rtype[VM_DEV_RESULTS_MAX];  /**< What a read answers, an output each, up to the first NONE */
  vm_dev_ftype_e ftype[VM_DEV_FIELDS_MAX];   /**< Type of each field */
  float scale[VM_DEV_FIELDS_MAX];            /**< 0: the field is in wire units; else the block's value is a float,
                                                  multiplied by it */
  int32_t lim[VM_DEV_FIELDS_MAX];            /**< 0: the device range-checks; else the wire value is saturated to
                                                  -lim..lim (0..lim unsigned) */
  float rscale[VM_DEV_RESULTS_MAX];          /**< Per result: 0: output i is the wire value; else a float, the wire
                                                  value / rscale (mV -> V: 1000) */
} vm_dev_op_t;
_Static_assert(sizeof(vm_dev_op_t) == 80, "vm_dev_op_t must be 80 bytes");

/**
 * @brief A table row: op ID, kind, result, field count and the field types (scale 0: wire units).
 * @param op_  The contract's operation ID
 * @param act_ The kind: vm_dev_act_e
 * @param res_ The result: VM_DEV_R_*
 * @param n_   The number of argument fields
 * @param ...  The field types: vm_dev_ftype_e values
 */
#define VM_DEV_OP(op_, act_, res_, n_, ...) \
  {.op = (op_), .act = (act_), .rtype = res_, .nfield = (n_), .ftype = {__VA_ARGS__}}

/** @brief A contract's table: its operations, and how many leading argument fields address a thing. */
typedef struct vm_dev_contract_t {
  const vm_dev_op_t* ops;             /**< The operations of the contract */
  uint8_t count;                      /**< Rows in `ops` */
  uint8_t naddr;                      /**< Leading argument fields that address a thing (a pin, a channel): 1 for
                                           IO / HBRIDGE / POWER_MONITOR, 0 for a device with one thing */
  vm_pass_t* idled;                   /**< NULL, or for each device ID the pass its idle operation was last sent in: the
                                           settings of its other blocks go out again (vm_dev_idled) */
} vm_dev_contract_t;

/**
 * @brief Whether a block just sent the idle operation of a device: in this pass, or in the last one after this block ran.
 * Several blocks may drive one thing (the LEDs of a strip); when one of them clears it as it is disabled, the enabled
 * ones set it again.
 * @param[in] idled  The contract's table, may be NULL
 * @param[in] device The device ID, below SYS_DEVICE_ID_NONE
 * @return true for such a device; false with no table
 */
static inline bool vm_dev_idled(const vm_pass_t* idled, uint8_t device) {
  return idled != NULL && idled[device] != 0u && g_vm_pass - idled[device] <= 1u;
}

/** @brief What a device block remembers between its passes, a bit each. */
typedef enum vm_dev_flag_e : uint8_t {
  /** @brief The enable was true last pass. */
  VM_DEV_FLAG_PREV_EN = 1u << 0,
  /** @brief `last` holds what the device was told. */
  VM_DEV_FLAG_SENT    = 1u << 1,
  /** @brief The idle operation was sent since the enable fell. */
  VM_DEV_FLAG_IDLE    = 1u << 2,
  /** @brief A value held to its limit was reported; cleared on a pass with none held. */
  VM_DEV_FLAG_HELD    = 1u << 3,
  /** @brief `last` was sent before the program was started: a setting goes out again. */
  VM_DEV_FLAG_RESEND  = 1u << 4,
} vm_dev_flag_e;

/** @brief The state of a device block (its custom data): the device, the operation and the values last sent. */
typedef struct __attribute__((aligned(4))) {
  uint16_t device_id;                 /**< The device the block works on (a u8 ID; SYS_DEVICE_ID_NONE and above are
                                           refused at load) */
  uint16_t op;                        /**< What the block does with the device; it decides the block's inputs and
                                           outputs */
  uint16_t idle_op;                   /**< What the block does once when its enable turns off (0: the device is left as
                                           it is) */
  vm_dev_flag_e flags;
  cmd_dir_e dir;                      /**< The side of `op`: a read fills the outputs, a write drives the device
                                           (idle_op is a write) */
  int32_t k[VM_DEV_FIELDS_MAX];       /**< The value of each input of the operation while that input is not wired
                                           (the bits of a float for a scaled input) */
  int32_t idle_k[VM_DEV_FIELDS_MAX];  /**< The inputs of the idle operation after its address inputs (same
                                           encoding) */
  int32_t last[VM_DEV_FIELDS_MAX];    /**< The values last sent, per field: the change check and the idle address */
} vm_block_device_data_t;

_Static_assert(sizeof(vm_block_device_data_t) == 80, "vm_block_device_data_t must be 80 bytes");

/**
 * @brief The state of the block for a device type's own operation (VM_BLK_DEVICE_OP): the operation's row is in it, written by
 * the app from the descriptors of the device and of the block. So a device type needs no code here for its blocks, also one
 * that comes in a package. The device checks the size and the range of what it gets, as from any caller.
 */
typedef struct __attribute__((aligned(4))) {
  vm_block_device_data_t device;
  vm_dev_op_t row;     /**< Its `op` is the device's `op` */
  uint8_t naddr;       /**< How many leading fields the idle operation takes, as last sent; it has no others */
  uint8_t _pad[3];     /**< Padding to 164 bytes */
} vm_block_device_op_data_t;

_Static_assert(sizeof(vm_block_device_op_data_t) == 164, "vm_block_device_op_data_t must be 164 bytes");

/**
 * @brief Runs one pass of a device block: sends its operation to the device when the operation's kind calls for it,
 * or its idle operation once when the block is disabled, and sets ENO.
 * @param[in] b        The block (its state is the device block's custom data)
 * @param[in] contract The contract's table the operation is looked up in
 */
void vm_device_run(vm_block_h b, const vm_dev_contract_t* contract);

/**
 * @brief Checks a device block against its contract at load: the device ID, the direction, the operation's row, the
 * input and output counts, and the idle operation's address fields.
 * @param[in] b        The block
 * @param[in] contract The contract's table
 * @return true when the block fits the contract, false otherwise
 */
bool vm_device_check(vm_block_h b, const vm_dev_contract_t* contract);

/**
 * @brief Defines a device block type from its table: the body and the check are the engine's. The check
 * (vm_device_check) tests each operation's input and output counts; the palette entry allows VM_DEV_FIELDS_MAX inputs
 * and VM_DEV_RESULTS_MAX outputs.
 * @param ID     The block type's name (a VM_BLK_* ID)
 * @param number The block's fixed number in the palette
 * @param ops_   The contract's table (an array of vm_dev_op_t)
 * @param naddr_ Leading argument fields that address a thing (vm_dev_contract_t.naddr)
 * @param ...    Further members of the vm_dev_contract_t (.idled = table)
 * @usage VM_DEVICE_BLOCK_DEFINE(VM_BLK_IO, 32, k_ops, 1);
 */
#define VM_DEVICE_BLOCK_DEFINE(ID, number, ops_, naddr_, ...)                                                                              \
  static const vm_dev_contract_t s_vm_contract_##ID = {.ops = (ops_), .count = sizeof(ops_) / sizeof((ops_)[0]), .naddr = (naddr_), __VA_ARGS__}; \
  static bool vm_verify_##ID(vm_block_h b) {                                                                        \
    return vm_device_check(b, &s_vm_contract_##ID);                                                                 \
  }                                                                                                                 \
  static VM_HOT void vm_blk_##ID(vm_block_h b) {                                                                    \
    vm_device_run(b, &s_vm_contract_##ID);                                                                          \
  }                                                                                                                 \
  VM_BLOCK_TYPE_DEFINE(ID, number, .run = vm_blk_##ID, .check = vm_verify_##ID, .max_in = VM_DEV_FIELDS_MAX,        \
                       .max_q = VM_DEV_RESULTS_MAX, .state_len = sizeof(vm_block_device_data_t))

