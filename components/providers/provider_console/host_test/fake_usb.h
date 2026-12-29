/**
 * @file fake_usb.h
 * @brief A USB-Serial-JTAG for host tests: the bytes its host got, and whether one is there and reads.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "kconfig/provider_console.h"

typedef struct {
  bool installed;
  bool connected;
  bool stuck;          /**< The host does not read: a write waits its whole time and takes nothing */
  uint8_t got[2 * CONFIG_PROVIDER_CONSOLE_TX_QUEUE]; /**< What the host got, in order */
  uint32_t got_len;
} fake_usb_t;

extern fake_usb_t g_usb;
