/**
 * @file vm_value.h
 * @brief The value an input of a block names, whole: whether it may have changed, and its checksum. For the blocks that act on
 * a change of any value (ON_CHANGE, the sends of vm_message.h): a number, a text, an array, or a folder with all under it.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "vm_block.h"

/**
 * @brief Whether a value may differ from what it was at `from`: something under it changed (vm_obj_changed_since). True also
 * for a write that left it as it was: another element of the array, a value there and back.
 * @param acc  The accessor that names it.
 * @param p    What the accessor resolves to now; the caller keeps `p->ptr` too, as an index may pick another place.
 * @param from The window it was last looked at.
 * @return false when it is surely the same.
 */
bool vm_value_changed(const vm_accessor_t* acc, const vm_obj_payload_t* p, vm_pass_t from);

/**
 * @brief The checksum of a value: its bytes, and for a folder the types, names and bytes of all under it.
 * @param acc The accessor that names it.
 * @param p   What the accessor resolves to now.
 * @return The checksum.
 */
uint32_t vm_value_sum(const vm_accessor_t* acc, const vm_obj_payload_t* p);
