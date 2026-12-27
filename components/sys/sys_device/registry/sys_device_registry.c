/**
 * @file sys_device_registry.c
 * @brief The device registry's own part: the registry's ops (SUSPEND, RESUME, REMOVE, INFO, OPS, LIST), the types of
 * the firmware (the linker set sys_device_types) and of packages, CREATE of a local device and the dependencies between devices.
 */

#include <assert.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "kconfig/sys_device.h"
#include "sys_device_driver.h"
#include "sys_device_hooks.h"
#include "sys_device_registry_internal.h"
#include "sys_device_slots_internal.h"
#include "utils.h"

ERR_MODULE_DEFINE(MODULE_ID_SYS_DEVICE, ERR_SYS_DEVICE_MAP)

/* Reserves contract ID 0xFF, a device's own ops, which no contract takes: a global symbol, like the type IDs. */
__attribute__((used)) const uint8_t sys_device__contract_0xFF = 0;

/* ----------------------------------------------------------------------------
 * Op tables
 * ------------------------------------------------------------------------- */

static const sys_device_op_t* find_row(const sys_device_op_t* ops, uint32_t count, uint16_t op) {
  for (uint32_t i = 0; i < count; i++) {
    if (ops[i].op == op) {
      return &ops[i];
    }
  }
  return NULL;
}

const sys_device_op_t* sys_device_type_op(const sys_device_slot_view_t* device, uint16_t op) {
  const sys_device_type_t* type = device->type;
  if (type == NULL) {
    return NULL;
  }
  const sys_device_op_t* row = find_row(type->ops, type->op_count, op);
  if (row == NULL || device->remote || type->has_op == NULL) {
    return row;  // a remote device's wiring is its board's
  }
  return type->has_op(device->instance, op) ? row : NULL;
}

/* ----------------------------------------------------------------------------
 * The registry's ops: written like a driver's (OP_DECLARE_READ / OP_DECLARE_WRITE, a sys_device_op_t table), but their ctx is the
 * device's ID, and the slot's lock is held.
 * ------------------------------------------------------------------------- */

#define SYS_DEVICE_CTX void  // not a struct: the ID as a number
#define CTX_ID         ((uint8_t)(uintptr_t)c)

#define SIDE_READ  0x01u  // OPS: the op has a read side
#define SIDE_WRITE 0x02u  // ... a write side

/* A remote device runs none of its type's hooks here: its hardware is its board's. SUSPEND / RESUME change only the
 * flag (this board stops writing to it), REMOVE frees only where it is. */

/**
 * @brief SUSPEND (write): the type's suspend() hook makes the hardware safe, then the registry sets the flag. The flag
 * is set even when the hook failed: a half-safe device refuses writes. A remote device runs no hook, only the flag.
 * @param[in] args The op's payload (none)
 * @param[out] out Unused
 * @return The hook's error
 */
OP_DECLARE_WRITE(CONTRACT_SYS_DEVICE, OP_SUSPEND) {
  const uint8_t id = CTX_ID;
  const sys_device_slot_view_t device = sys_device_slot_view(id);
  const err_h err = device.remote ? NULL : device.type->suspend(device.instance);
  sys_device_slot_set_suspended(id, true);
  return err;
}

/**
 * @brief RESUME (write): back to work. Does nothing unless the device is suspended; a failing resume() hook leaves the
 * device suspended, else the flag is cleared.
 * @param[in] args The op's payload (none)
 * @param[out] out Unused
 * @return The hook's error
 */
OP_DECLARE_WRITE(CONTRACT_SYS_DEVICE, OP_RESUME) {
  const uint8_t id = CTX_ID;
  const sys_device_slot_view_t device = sys_device_slot_view(id);
  if (!device.suspended) {
    return NULL;
  }
  if (!device.remote) {
    ERR_TRY(device.type->resume(device.instance));
  }
  sys_device_slot_set_suspended(id, false);
  return NULL;
}

/**
 * @brief Gives back what the device took (sys_device_res_add), the last added first. Every resource is released.
 * The slot's lock is held and the driver's struct is still there.
 * @param[in] id Device ID
 * @return The first error of the releases; the others are still released
 */
static err_h release_resources(uint8_t id) {
  err_h err = NULL;
  sys_device_res_t* res = sys_device_slot_res_pop(id);
  while (res != NULL) {
    const sys_device_res_f release = res->release;
    res->release = NULL;  // not added any more
    ERR_KEEP_FIRST(err, release(res->arg));
    res = sys_device_slot_res_pop(id);
  }
  return err;
}

err_h sys_device_res_add(uint8_t owner, sys_device_res_t* res, sys_device_res_f release, void* arg) {
  ERR_CHECK(res != NULL && release != NULL && res->release == NULL, ERR_BAD_ARG);
  res->release = release;
  res->arg = arg;
  const err_h err = sys_device_slot_res_push(owner, res);
  if (err != NULL) {
    res->release = NULL;
  }
  return err;
}

/**
 * @brief REMOVE (write): refused for a board device and while other devices use it (sys_device_use). Otherwise the
 * NOLOCK calls in flight are waited for (the lock held, no new one starts). A local device not suspended yet goes into
 * its safe state (the type's suspend(), its last state) and its resources are released; a remote device only leaves
 * the table. Then the slot is freed, even if a step failed, and the driver's struct is freed.
 * @param[in] args The op's payload (none)
 * @param[out] out Unused
 * @return The first error of the steps; the slot is freed in any case
 */
OP_DECLARE_WRITE(CONTRACT_SYS_DEVICE, OP_REMOVE) {
  const uint8_t id = CTX_ID;
  ERR_CHECK(!sys_device_slot_is_system(id), ERR_DEV_SYSTEM, .id = id);
  uint64_t users = 0;  // checked and marked as being removed in one step: no device declares a use of it afterwards
  ERR_CHECK(sys_device_slot_begin_remove(id, &users), ERR_DEV_IN_USE, .id = id, .users = users);
  sys_device_slot_drain(id);
  const sys_device_slot_view_t device = sys_device_slot_view(id);
  err_h err = NULL;
  if (!device.remote) {
    if (!device.suspended) {
      err = device.type->suspend(device.instance);
    }
    ERR_KEEP_FIRST(err, release_resources(id));
  }
  sys_device_slot_uninstall(id);
  free(device.instance);
  return err;
}

OP_DECLARE_READ(CONTRACT_SYS_DEVICE, OP_INFO) {
  const uint8_t id = CTX_ID;
  const sys_device_slot_view_t device = sys_device_slot_view(id);
  const sys_device_info_t info = {.type_id = sys_device_type_id(device.type), .suspended = device.suspended};
  return cmd_reply(out, &info, sizeof(info));
}

// LIST: a row per device that exists (a snapshot, slot by slot).
err_h sys_device_list(cmd_out_t* out) {
  for (uint32_t id = 0; id < SYS_DEVICE_COUNT; id++) {
    const sys_device_slot_view_t device = sys_device_slot_view((uint8_t)id);
    if (device.type != NULL) {
      const sys_device_list_row_t row = {.id = (uint8_t)id, .type_id = sys_device_type_id(device.type),
                                         .suspended = device.suspended, .remote = device.remote};
      ERR_TRY(cmd_append(out, &row, sizeof(row)));
    }
  }
  return NULL;
}

static err_h CONTRACT_SYS_DEVICE_r_OP_OPS(CMD_F_PARAMS);  // lists the table below, itself in it: defined after it

/** @brief The registry's own ops, the same on every device: SUSPEND, RESUME, REMOVE (writes), INFO, OPS (reads). */
static const sys_device_op_t k_registry_ops[] = {
    OP_ENTRY_W(CONTRACT_SYS_DEVICE, OP_SUSPEND), OP_ENTRY_W(CONTRACT_SYS_DEVICE, OP_RESUME), OP_ENTRY_W(CONTRACT_SYS_DEVICE, OP_REMOVE),
    OP_ENTRY_R(CONTRACT_SYS_DEVICE, OP_INFO),    OP_ENTRY_R(CONTRACT_SYS_DEVICE, OP_OPS),
};

/**
 * @brief Appends one OPS row, [op u16][sides u8], for an op the device answers as a command (a local op is left out).
 * @param[in]     row The op's row
 * @param[in,out] out The answer being built
 * @return NULL, or the error of the append
 */
static err_h append_op(const sys_device_op_t* row, cmd_out_t* out) {
  if ((row->flags & SYS_DEVICE_OP_LOCAL) != 0u) {
    return NULL;
  }
  const uint8_t sides = (row->read != NULL ? SIDE_READ : 0u) | (row->write != NULL ? SIDE_WRITE : 0u);
  ERR_TRY(cmd_append(out, &row->op, sizeof(row->op)));  // little-endian target
  return cmd_append(out, &sides, sizeof(sides));
}

/**
 * @brief OPS (read): the registry's ops, then the ones of the type this device runs (sys_device_type_op). The answer
 * is a list of OPS rows, built with cmd_append.
 * @param[in]  args No key (the device's ID is the handler's ctx)
 * @param[out] out  The list of rows
 * @return NULL, or the error of an append
 */
OP_DECLARE_READ(CONTRACT_SYS_DEVICE, OP_OPS) {
  const uint8_t id = CTX_ID;
  const sys_device_slot_view_t device = sys_device_slot_view(id);
  for (uint32_t i = 0; i < ARRAY_LEN(k_registry_ops); i++) {
    ERR_TRY(append_op(&k_registry_ops[i], out));
  }
  for (uint16_t i = 0; i < device.type->op_count; i++) {
    if (sys_device_type_op(&device, device.type->ops[i].op) != NULL) {
      ERR_TRY(append_op(&device.type->ops[i], out));
    }
  }
  return NULL;
}

const sys_device_op_t* sys_device_registry_op(uint16_t op) {
  return find_row(k_registry_ops, ARRAY_LEN(k_registry_ops), op);
}

/* ----------------------------------------------------------------------------
 * Types: the linker set sys_device_types (SYS_DEVICE_TYPE_DEFINE, linker_set.h), const, in flash, and the entries that
 * packages have for it (sys_device_types_add)
 *
 * The checks of a type that come at build time need no code here: a taken ID fails to link (SYS_DEVICE_TYPE_DECLARE),
 * a missing or mistyped hook fails to compile, an ID under SYS_DEVICE_TYPE_FIRST fails its _Static_assert. One check is
 * left, asserted where a type is found (CREATE): a registry op in a type's table.
 * ------------------------------------------------------------------------- */

LINKER_SET_DEFINE(sys_device_types, sys_device_type_entry_t);

/**
 * @brief Whether a type's op table has a registry op (SUSPEND, RESUME, REMOVE, INFO, OPS); a type may not.
 * @param[in] type The type to check
 * @return true when the table has one
 */
static bool has_registry_op(const sys_device_type_t* type) {
  for (uint32_t i = 0; i < ARRAY_LEN(k_registry_ops); i++) {
    if (find_row(type->ops, type->op_count, k_registry_ops[i].op) != NULL) {
      return true;
    }
  }
  return false;
}

/** @brief Types that a package brought: its entries of the set (sys_device_types_add). */
typedef struct {
  const sys_device_type_entry_t* entries;  /**< NULL: free */
  uint32_t count;
} type_set_t;

static type_set_t s_sets[CONFIG_SYS_DEVICE_TYPE_SETS];
static portMUX_TYPE s_sets_lock = portMUX_INITIALIZER_UNLOCKED;  // of s_sets; the entries are const

/** @brief A copy of set `i`: 0 the firmware's own, then the packages'. */
static type_set_t set_at(uint32_t i) {
  if (i == 0) {
    return (type_set_t){.entries = LINKER_SET_BEGIN(sys_device_types), .count = LINKER_SET_COUNT(sys_device_types)};
  }
  U_CRITICAL_GUARD(&s_sets_lock);
  return s_sets[i - 1u].entries != NULL ? s_sets[i - 1u] : (type_set_t){0};
}

#define SETS (1u + ARRAY_LEN(s_sets))

const sys_device_type_t* sys_device_type_find(uint16_t id) {
  for (uint32_t i = 0; i < SETS; i++) {
    const type_set_t set = set_at(i);
    for (uint32_t k = 0; k < set.count; k++) {
      if (set.entries[k].id == id) {
        assert(!has_registry_op(set.entries[k].type) &&
               "a registry op in a type's table (SUSPEND / RESUME are the type's hooks, the rest the registry's)");
        return set.entries[k].type;
      }
    }
  }
  return NULL;
}

uint16_t sys_device_type_id(const sys_device_type_t* type) {
  for (uint32_t i = 0; i < SETS; i++) {
    const type_set_t set = set_at(i);
    for (uint32_t k = 0; k < set.count; k++) {
      if (set.entries[k].type == type) {
        return set.entries[k].id;
      }
    }
  }
  return 0;
}

err_h sys_device_types_add(const void* entries, uint32_t size) {
  const sys_device_type_entry_t* added = entries;
  const uint32_t count = size / sizeof(*added);
  ERR_CHECK(count != 0 && size % sizeof(*added) == 0, ERR_BAD_ARG);
  for (uint32_t i = 0; i < count; i++) {
    ERR_CHECK(added[i].id >= SYS_DEVICE_TYPE_FIRST && !has_registry_op(added[i].type), ERR_BAD_ARG);
    bool taken = sys_device_type_find(added[i].id) != NULL;
    for (uint32_t k = 0; k < i; k++) {
      taken = taken || added[k].id == added[i].id;
    }
    ERR_CHECK(!taken, ERR_DEV_TYPE_TAKEN, .type = added[i].id);
  }
  bool room = false;
  {
    U_CRITICAL_GUARD(&s_sets_lock);
    for (uint32_t i = 0; i < ARRAY_LEN(s_sets) && !room; i++) {
      if (s_sets[i].entries == NULL) {
        s_sets[i] = (type_set_t){.entries = added, .count = count};
        room = true;
      }
    }
  }
  ERR_CHECK(room, ERR_FULL, .max = ARRAY_LEN(s_sets));
  return NULL;
}

/**
 * @brief That no device is of a type in `set`. A CREATE that found its type before the set was hidden still has the lock
 * of its slot: waiting for each lock waits for it.
 * @param[in] set The types
 * @return NULL, ERR_DEV_TYPE_IN_USE, the error of a lock
 */
static err_h check_unused(const type_set_t* set) {
  for (uint32_t id = 0; id < SYS_DEVICE_COUNT; id++) {
    err_h err = sys_device_slot_lock((uint8_t)id, CONTRACT_SYS_DEVICE_OP_REMOVE);
    if (err != NULL && err_tag(err) == ERR_DEV_NOT_FOUND) {  // the ID never had a device
      err_free(err);
      continue;
    }
    ERR_TRY(err);
    const sys_device_type_t* type = sys_device_slot_view((uint8_t)id).type;
    sys_device_slot_unlock((uint8_t)id);
    for (uint32_t k = 0; k < set->count; k++) {
      ERR_CHECK(set->entries[k].type != type, ERR_DEV_TYPE_IN_USE, .id = (uint8_t)id, .type = set->entries[k].id);
    }
  }
  return NULL;
}

err_h sys_device_types_remove(const void* entries) {
  uint32_t at = 0;
  while (at < ARRAY_LEN(s_sets) && set_at(at + 1u).entries != entries) {
    at++;
  }
  ERR_CHECK(entries != NULL && at < ARRAY_LEN(s_sets), ERR_BAD_ARG);
  const type_set_t set = set_at(at + 1u);
  ERR_TRY(check_unused(&set));  // before it is hidden: a device of it keeps its type's ID in LIST and INFO
  {
    U_CRITICAL_GUARD(&s_sets_lock);
    s_sets[at].count = 0;  // no CREATE finds it from here on, and the place stays taken
  }
  err_h err = check_unused(&set);
  U_CRITICAL_GUARD(&s_sets_lock);
  s_sets[at] = err == NULL ? (type_set_t){0} : set;
  return err;
}

/* ----------------------------------------------------------------------------
 * CREATE: not a row of the table above, it has no device yet (CREATE_REMOTE: sys_device_remote_slot.c)
 * ------------------------------------------------------------------------- */

err_h sys_device_registry_create(uint8_t id, cmd_in_t in) {
  ERR_CHECK(in.len >= SYS_DEVICE_CREATE_HDR, ERR_CMD_BAD_LEN, .got = (uint16_t)in.len, .need = SYS_DEVICE_CREATE_HDR);
  uint16_t type_id;
  memcpy(&type_id, in.data, sizeof(type_id));  // little-endian target
  const uint8_t flags = in.data[sizeof(type_id)];
  ERR_CHECK((flags & ~(SYS_DEVICE_CREATE_SYSTEM | SYS_DEVICE_CREATE_KEEP)) == 0, ERR_BAD_ARG);
  const sys_device_type_t* type = sys_device_type_find(type_id);
  ERR_CHECK(type != NULL, ERR_DEV_TYPE_UNKNOWN, .type = type_id);
  ERR_CHECK(in.len - SYS_DEVICE_CREATE_HDR == type->cfg_size, ERR_CMD_BAD_LEN,
            .got = (uint16_t)(in.len - SYS_DEVICE_CREATE_HDR), .need = type->cfg_size);
  ERR_TRY(sys_device_slot_begin_create(id));  // the new generation, before create() hands anything out by it

  void* instance = calloc(1, type->ctx_size);
  ERR_CHECK(instance != NULL || type->ctx_size == 0, ERR_NO_MEM, .size = type->ctx_size);
  err_h err = type->create(id, instance, in.data + SYS_DEVICE_CREATE_HDR);
  if (err != NULL) {
    ERR_KEEP_FIRST(err, release_resources(id));  // what create() took so far; the cause stays first
    sys_device_slot_uninstall(id);               // the devices create() declared it uses are free of it
    free(instance);
    return ERR_WRAP(err, ERR_DEV_INSTALL, .id = id, .type = type_id);
  }
  sys_device_slot_install(id, type, instance, flags, false);
  return NULL;
}

uint8_t sys_device_gen(uint8_t id) {
  return sys_device_slot_gen(id);
}

/* ----------------------------------------------------------------------------
 * Dependencies
 * ------------------------------------------------------------------------- */

err_h sys_device_require_op(uint8_t user, uint8_t dep, uint16_t op, uint8_t dir) {
  ERR_TRY(sys_device_slot_use(user, dep));  // the caller is in create(): it holds the lock of `user`
  const sys_device_slot_view_t device = sys_device_slot_view(dep);  // a snapshot: `dep` can't go while `user` uses it
  if (device.remote) {  // allowed, and told once: its calls go over the way
    err_report(ERR_NEW(ERR_DEV_REMOTE_DEP, .id = user, .dep = dep));
  }
  if (op == SYS_DEVICE_OP_NONE) {
    return NULL;
  }
  const sys_device_op_t* row = sys_device_type_op(&device, op);
  ERR_CHECK(sys_device_op_side(row, dir) != NULL, ERR_DEV_UNKNOWN_OP, .op = op);
  return NULL;
}
