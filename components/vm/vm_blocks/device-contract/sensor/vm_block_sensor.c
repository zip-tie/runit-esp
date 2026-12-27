/**
 * @file vm_block_sensor.c
 * @brief The SENSOR device block (VM_BLK_SENSOR): a value a sensor measures.
 */
#include "vm_block_device.h"

/*
 *            -----------
 *  ->EN      |         | ->ENO
 *  (->CH)    | SENSOR  | ->VALUE
 *            -----------
 *
 *  VM_BLK_SENSOR -- the SENSOR contract (sys_sensor_contract.md): the last reading of a channel, a float in the channel's unit
 *  (thousandths of it on the wire). The operation is in the state (`op`, CONTRACT_SENSOR_OP_VALUE); its argument, the channel, is the
 *  input. The engine, the kinds of operation and ENO are in vm_block_device.h.
 */

#include "sys_sensor_contract.h"

_Static_assert(sizeof(CONTRACT_SENSOR_key_OP_VALUE_t) == 1, "the SENSOR VALUE key changed: update the table");

/** @brief The SENSOR operation the block runs: the VALUE read. */
static const vm_dev_op_t k_ops[] = {
    {.op = CONTRACT_SENSOR_OP_VALUE,
     .act = VM_DEV_ACT_READ,
     .rtype = VM_DEV_R_I32,
     .nfield = 1,
     .ftype = {VM_DEV_F_U8},
     .rscale = {(float)SYS_SENSOR_SCALE}},
};

VM_DEVICE_BLOCK_DEFINE(VM_BLK_SENSOR, 45, k_ops, 0);  // SENSOR contract: a measured value
