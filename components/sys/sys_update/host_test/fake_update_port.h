/**
 * @file fake_update_port.h
 * @brief The chip's side of an update (sys_update_port.h), as the tests set it and see it. A packed byte unpacks to two.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

extern struct fake_update_s {
  uint32_t room;
  bool confirmed, taken_back;
  bool fail_begin, fail_write, fail_end;
  uint32_t size;       /**< Unpacked so far */
  bool open;           /**< begin() with no end() or abort() yet */
  bool picked;         /**< end() picked the new firmware */
  bool gave_up;        /**< update_port_take_back() ran */
} fake_update;
