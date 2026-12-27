/**
 * @file sim_package.h
 * @brief What the simulation of a package may use (package.h, "An interface"): the models of its chips, sim_<device>.c, one
 * SIM_MODEL_DEFINE or SIM_PIN_MODEL_DEFINE each. It is an image of its own beside the driver's, installed on a simulated board only.
 *
 * A model is the chip as its driver sees it: the registers, and what a user sets on its inputs or sees on its outputs, which
 * are controls. attach() shows the controls when a device of the type is made; write() and read() are the bytes on the bus,
 * or pulse() what the board does on the part's wire (SIM_PIN_MODEL_DEFINE), which answers with sim_pin_edges(); step(), when there is one, is what the chip does by itself every 10 ms. The state is in sim_chip_s: a model has no
 * variables of its own.
 */
#pragma once

#include <string.h>

#include "errors.h"
#include "package.h"
#include "sim_i2c.h"
#include "sim_package_id.h"

/** @brief The version of this interface. */
#define SIM_PACKAGE_VERSION 1u
/** @brief A package's models are entries of this set. */
#define SIM_PACKAGE_SET sim_models

/** @brief The rows. */
#define SIM_PACKAGE_ROWS(X) \
  /* Controls */            \
  X(sim_ctl)                \
  X(sim_ctl_n)              \
  X(sim_ctl_hide)           \
  X(sim_ctl_show)           \
  X(sim_level_in)           \
  X(sim_level_in_high)      \
  X(sim_level_out)          \
  X(sim_switch)             \
  X(sim_duty)               \
  X(sim_frequency)          \
  /* Pins, devices */       \
  X(sim_cfg_pin)            \
  X(sim_pin)                \
  X(sim_pin_row)            \
  X(sim_pin_drive)          \
  X(sim_pin_release)        \
  X(sim_device_type)        \
  X(sim_device_cfg)          \
  X(sim_pin_edges)
