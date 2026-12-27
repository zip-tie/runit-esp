/**
 * @file sys_device_package.c
 * @brief The devices' interface for packages (sys_device_package.h).
 */
#include "sys_device_package.h"

#include "sys_device_hooks.h"

/** @brief The registry's set: a package's device types beside the firmware's. */
static const package_set_t k_set = {.add = sys_device_types_add, .remove = sys_device_types_remove};

PACKAGE_INTERFACE_DEFINE(DEVICE_PACKAGE, MODULE_ID_SYS_DEVICE, &k_set)
