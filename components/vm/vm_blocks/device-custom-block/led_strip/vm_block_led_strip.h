/**
 * @file vm_block_led_strip.h
 * @brief What the blocks of an LED strip share: when one of them last turned the strip off as it was disabled.
 */
#pragma once

#include "sys_device.h"
#include "vm_blocks.h"

/** @brief For each device ID the pass a block sent OFF to it as it was disabled (vm_dev_contract_t.idled). */
extern vm_pass_t g_vm_led_strip_idled[SYS_DEVICE_ID_NONE];
