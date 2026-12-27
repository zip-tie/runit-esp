/**
 * @file sim_package.c
 * @brief The simulated hardware's interface for packages (sim_package.h).
 */
#include "sim_package.h"

/** @brief The models: a package's beside those of this firmware. */
static const package_set_t k_set = {.add = sim_models_add, .remove = sim_models_remove};

PACKAGE_INTERFACE_DEFINE(SIM_PACKAGE, MODULE_ID_SIMULATION, &k_set)
