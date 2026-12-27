/**
 * @file package.c
 * @brief The interfaces of this firmware: the linker set package_interfaces.
 */
#include "package.h"

LINKER_SET_DEFINE(package_interfaces, package_interface_t);

const package_interface_t* package_interface_of(uint8_t module) {
  LINKER_SET_FOREACH(package_interfaces, package_interface_t, it) {
    if (it->rows != NULL && it->module == module) {  // the host's linker pads between two objects (linker_set.h)
      return it;
    }
  }
  return NULL;
}
