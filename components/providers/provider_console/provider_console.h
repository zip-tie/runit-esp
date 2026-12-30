/**
 * @file provider_console.h
 * @brief The CREATE config of provider_console (provider_console.md): the only thing the driver publishes. Whoever
 * makes the console provider (app/runit) fills it; the driver is reached through the registry, never called.
 */
#pragma once

#include <stdint.h>

#include "cmd_types.h"

/** @brief CREATE cfg, 1 B: the console's RX flags. */
typedef struct __attribute__((packed)) {
  cmd_send_flag_e rx_flags;  /**< The flags of each frame it hears, out of the port (CMD_SEND_NOWAIT: its RX never
                                  waits) */
} provider_console_cfg_t;
