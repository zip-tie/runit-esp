/**
 * @file sim_devices.c
 * @brief Which devices the board has: the type and the create struct of each, kept as the registry gets its CREATE, so
 * that a model knows what attaches on a bus and which pins its lines go to. And the devices that are wired to pins only.
 */
#include <string.h>

#include "errors.h"
#include "sim.h"
#include "sys_device_driver.h"
#include "utils.h"

const sim_desc_t sim_level_in = {SIM_SWITCH, "", 1, 0, 1, 0};
const sim_desc_t sim_level_in_high = {SIM_SWITCH, "", 1, 0, 1, 1};
const sim_desc_t sim_level_out = {SIM_OUTPUT, "", 1, 0, 1, 0};
const sim_desc_t sim_switch = {SIM_SWITCH, "", 1, 0, 1, 0};
const sim_desc_t sim_duty = {SIM_OUTPUT, "%", 10, 0, 1000, 0};
const sim_desc_t sim_frequency = {SIM_OUTPUT, "Hz", 1, 0, INT32_MAX, 0};

/** @brief A device of the board; type 0: none. */
U_PSRAM_BSS static struct {
  uint16_t type;
  uint8_t cfg[SIM_CFG_MAX];
} s_device[SYS_DEVICE_COUNT];

uint16_t sim_device_type(uint8_t id) {
  return id < SYS_DEVICE_COUNT ? s_device[id].type : 0;
}

const uint8_t* sim_device_cfg(uint8_t id) {
  return s_device[id].cfg;
}

sys_io_pin_t sim_cfg_pin(const uint8_t* cfg, size_t at) {
  return (sys_io_pin_t){.device = cfg[at], .pin = cfg[at + 1]};
}

sim_ctl_t* sim_pin(sys_io_pin_t pin, bool analog, const char* name, const sim_desc_t* desc, sim_changed_f on_change,
                   void* ctx) {
  return sim_ctl_n(pin.device, analog ? "mV" : "level", name, pin.pin, desc, on_change, ctx);
}

/* ---- DRV8962: a motor's current is the voltage on its IPROPI pin, a fault pulls nFAULT low ---- */

#define DRV8962_TYPE     0x0049u
#define DRV8962_BRIDGES  4u
#define DRV8962_IPROPI_1 (1u + 2u * 8u)   // offsets in its create struct: topology, 15 pins, ...
#define DRV8962_NFAULT   (1u + 2u * 13u)
#define DRV8962_R_1      (1u + 2u * 15u + 4u)
#define DRV8962_R_OHMS   3090u  // the driver's default for 0
#define DRV8962_UA_PER_A 212u

/** @brief A new current of a half bridge: `ctx` is the device's ID and the bridge. */
static void drv_current(void* ctx, sim_ctl_t* ctl) {
  const uintptr_t which = (uintptr_t)ctx;
  const uint8_t* cfg = sim_device_cfg((uint8_t)which);
  const size_t bridge = which >> 8;
  uint32_t ohms;
  memcpy(&ohms, cfg + DRV8962_R_1 + 4u * bridge, sizeof(ohms));
  ohms = ohms != 0 ? ohms : DRV8962_R_OHMS;
  // Rounded up: the driver rounds down twice on the way back.
  const uint64_t uV = (uint64_t)ctl->value * DRV8962_UA_PER_A * ohms;
  sim_pin_drive(sim_cfg_pin(cfg, DRV8962_IPROPI_1 + 2u * bridge), true, (int32_t)((uV + 999999u) / 1000000u));
}

static void drv_fault(void* ctx, sim_ctl_t* ctl) {
  sim_pin_drive(sim_cfg_pin(sim_device_cfg((uint8_t)(uintptr_t)ctx), DRV8962_NFAULT), false, ctl->value == 0);
}

static void drv_create(uint8_t id) {
  static const sim_desc_t k_current = {SIM_INPUT, "A", 1000, 0, 10000, 0};
  const uint8_t* cfg = sim_device_cfg(id);
  for (size_t b = 0; b < DRV8962_BRIDGES; b++) {
    if (sys_io_pin_valid(sim_cfg_pin(cfg, DRV8962_IPROPI_1 + 2u * b))) {
      void* which = (void*)(uintptr_t)(id | b << 8);
      drv_current(which, sim_ctl_n(id, "current", "Current", (unsigned)b + 1u, &k_current, drv_current, which));
    }
  }
  if (sys_io_pin_valid(sim_cfg_pin(cfg, DRV8962_NFAULT))) {
    void* which = (void*)(uintptr_t)id;
    drv_fault(which, sim_ctl(id, "fault", "Fault", &sim_switch, drv_fault, which));
  }
}

static void drv_remove(uint8_t id) {
  const uint8_t* cfg = sim_device_cfg(id);
  for (size_t b = 0; b < DRV8962_BRIDGES; b++) {
    sim_pin_release(sim_cfg_pin(cfg, DRV8962_IPROPI_1 + 2u * b), true);
  }
  sim_pin_release(sim_cfg_pin(cfg, DRV8962_NFAULT), false);
}

/* ---- The registry ---- */

err_h __real_sys_device_registry_create(uint8_t id, cmd_in_t in);
void __real_sys_device_slot_uninstall(uint8_t id);

/** @brief A device goes: what the simulation has of it goes too, the values set for it stay. */
static void forget(uint8_t id) {
  sim_lock();
  if (sim_device_type(id) != 0) {
    if (s_device[id].type == DRV8962_TYPE) {
      drv_remove(id);
    }
    sim_i2c_device_gone(id);
    sim_ctl_hide_device(id);
    s_device[id].type = 0;
  }
  sim_unlock();
}

/** @brief CREATE of a device: its type and struct are known before its driver touches a bus or a pin. */
err_h __wrap_sys_device_registry_create(uint8_t id, cmd_in_t in) {
  const bool fresh = id < SYS_DEVICE_COUNT && s_device[id].type == 0 && in.len >= SYS_DEVICE_CREATE_HDR;
  if (fresh) {
    const size_t len = in.len - SYS_DEVICE_CREATE_HDR;
    sim_lock();
    memset(s_device[id].cfg, 0, SIM_CFG_MAX);
    memcpy(s_device[id].cfg, in.data + SYS_DEVICE_CREATE_HDR, len < SIM_CFG_MAX ? len : SIM_CFG_MAX);
    memcpy(&s_device[id].type, in.data, sizeof(s_device[id].type));
    if (s_device[id].type == DRV8962_TYPE) {
      drv_create(id);
    }
    sim_part_place(id);
    sim_unlock();
  }
  err_h err = __real_sys_device_registry_create(id, in);
  if (err != NULL && fresh) {
    forget(id);
  }
  return err;
}

/** @brief The end of a device's REMOVE. */
void __wrap_sys_device_slot_uninstall(uint8_t id) {
  forget(id);
  __real_sys_device_slot_uninstall(id);
}
