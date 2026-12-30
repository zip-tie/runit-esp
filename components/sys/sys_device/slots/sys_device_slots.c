/**
 * @file sys_device_slots.c
 * @brief The device slots of the registry: a static table indexed by the device ID, each slot with its own lock, its
 * flags, its generation, its resources and its dependency masks; the getters, setters and locks the registry uses.
 */

#include "sys_device_slots_internal.h"

#include <stddef.h>
#include <string.h>

#include "board_mem.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "kconfig/sys_device.h"
#include "utils.h"

_Static_assert(SYS_DEVICE_COUNT <= 64, "a dependency mask has one bit per slot");

/** @brief What the table knows of a device besides its type and struct. */
typedef enum sys_device_slot_flag_e : uint8_t {
  SLOT_INSTALLED = 0x01u,  /**< The device exists: set when create() worked, cleared by REMOVE */
  SLOT_SUSPENDED = 0x02u,  /**< The safe state: writes are refused until RESUME (an op's ALWAYS aside) */
  SLOT_SYSTEM    = 0x04u,  /**< SYS_DEVICE_CREATE_SYSTEM: the board's own device, never removed */
  SLOT_REMOTE    = 0x08u,  /**< On another board: `instance` is where, its calls go through the remote hook */
  SLOT_REMOVING  = 0x10u,  /**< REMOVE found no user and goes on: no device can declare it uses this one */
  SLOT_KEPT      = 0x20u,  /**< SYS_DEVICE_CREATE_KEEP: left by the REMOVE sweep */
} sys_device_slot_flag_e;

/**
 * @brief One device of the registry. The slots are a static array indexed by the device ID, so a slot never moves. Its
 * lock is made on the heap by the first CREATE of the ID (a board has a few devices, not all the IDs) and never goes
 * away: a call that waits for the lock of a slot whose device was removed finds it not installed. CREATE holds `lock`
 * while create() runs and sets `SLOT_INSTALLED` last, so a reader without `lock` (sys_device_use, a sweep) never sees a
 * half-made device. A device that takes calls is installed and not suspended.
 * `flags` and `gen` are written by the holder of `lock` only, with atomic stores (release), and read without a lock
 * (acquire): what a reader sees installed has its `type` and `instance`. `SLOT_REMOVING` in `flags` is set under the
 * table lock as well, in one critical section with the check of `used_by`. The fields from `type` on are a device's and are
 * cleared when it is removed; the ones before it are the slot's and stay.
 */
typedef struct {
  SemaphoreHandle_t lock;         /**< The device's own lock: not recursive, a second take by its holder is an error.
                                       NULL: the ID had no device yet. Set once (sys_device_slot_open), atomics only */
  uint16_t op;                    /**< The op `lock` was taken for; read without it for ERR_DEV_BUSY (a snapshot) */
  uint8_t gen;                    /**< Counts the devices the slot has had, a new one at the start of each CREATE
                                       (sys_device_slot_begin_create); atomics only */
  const sys_device_type_t* type;  /**< The device's type; valid while SLOT_INSTALLED */
  void* instance;                 /**< The driver's struct; a remote device's sys_device_remote_t. Allocated by CREATE */
  sys_device_res_t* res;          /**< What the device took, the last added first (sys_device_res_add); under `lock` */
  uint64_t uses;                  /**< Bit i: this device uses the device in slot i (sys_device_use) */
  uint64_t used_by;               /**< Bit i: the device in slot i uses this one; REMOVE is refused while any */
  uint32_t in_flight;             /**< NOLOCK calls running without `lock`, at most UINT8_MAX: counted up under `lock`,
                                       down by any task; atomics only */
  sys_device_slot_flag_e flags;   /**< Atomics only */
} sys_device_slot_t;

/** @brief The device table: one slot per device ID; zero at the start (.bss). */
static sys_device_slot_t s_slots[SYS_DEVICE_COUNT];

/* Guards `uses`, `used_by`, the setting of SLOT_REMOVING and what uninstall clears. A critical section: a few bit
 * operations or a short copy, nothing that waits, allocates or builds an error inside; taken after the lock of a slot. */
static portMUX_TYPE s_table_lock = portMUX_INITIALIZER_UNLOCKED;

/**
 * @brief The lock of a slot.
 * @param[in] s The slot
 * @return The lock, NULL when the ID had no device yet; once there it stays the same
 */
static SemaphoreHandle_t lock_of(const sys_device_slot_t* s) {
  return __atomic_load_n(&s->lock, __ATOMIC_ACQUIRE);
}

/**
 * @brief Whether the calling task holds the lock of a slot.
 * @param[in] s The slot
 * @return true when the lock's holder is this task; false also when the slot has no lock
 */
static bool held_by_me(const sys_device_slot_t* s) {
  const SemaphoreHandle_t lock = lock_of(s);
  return lock != NULL && xSemaphoreGetMutexHolder(lock) == xTaskGetCurrentTaskHandle();
}

/**
 * @brief The slot of `id`, for a read of its atomics.
 * @param[in] id Device ID
 * @return The slot, NULL past SYS_DEVICE_COUNT
 */
static const sys_device_slot_t* slot_or_null(uint8_t id) {
  return id < SYS_DEVICE_COUNT ? &s_slots[id] : NULL;
}

/**
 * @brief The flags of slot `id`, read with acquire ordering: a slot seen installed has its type and instance.
 * @param[in] id Device ID
 * @return The F_* bits, 0 past the table
 */
static sys_device_slot_flag_e flags_of(uint8_t id) {
  return id < SYS_DEVICE_COUNT ? __atomic_load_n(&s_slots[id].flags, __ATOMIC_ACQUIRE) : 0u;
}

/**
 * @brief Sets and clears F_* bits of a slot, with release ordering. Only the holder of the slot's lock changes its
 * flags, so its own read of them and the store make no race.
 * @param[in,out] s     The slot
 * @param[in]     set   Bits to set
 * @param[in]     clear Bits to clear (applied before `set`)
 */
static void flags_set(sys_device_slot_t* s, uint8_t set, uint8_t clear) {
  __atomic_store_n(&s->flags, (uint8_t)((s->flags & ~clear) | set), __ATOMIC_RELEASE);
}

err_h sys_device_slot_open(uint8_t id) {
  ERR_CHECK(id < SYS_DEVICE_COUNT, ERR_DEV_BAD_ID, .id = id);
  sys_device_slot_t* s = &s_slots[id];
  if (lock_of(s) != NULL) {
    return NULL;
  }
  StaticSemaphore_t* made = board_mem_calloc(sizeof(*made), BOARD_MEM_INTERNAL);
  ERR_CHECK(made != NULL, ERR_NO_MEM, .size = sizeof(*made));
  const SemaphoreHandle_t lock = xSemaphoreCreateMutexStatic(made);
  SemaphoreHandle_t none = NULL;
  if (!__atomic_compare_exchange_n(&s->lock, &none, lock, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
    vSemaphoreDelete(lock);  // another task's CREATE was first: its lock is the slot's
    board_mem_free(made);
  }
  return NULL;
}

err_h sys_device_slot_lock(uint8_t id, uint16_t op) {
  ERR_CHECK(id < SYS_DEVICE_COUNT, ERR_DEV_BAD_ID, .id = id);
  sys_device_slot_t* s = &s_slots[id];
  const SemaphoreHandle_t lock = lock_of(s);
  ERR_CHECK(lock != NULL, ERR_DEV_NOT_FOUND, .id = id);
  ERR_CHECK(!held_by_me(s), ERR_DEV_REENTRY, .id = id);
  const bool taken = xSemaphoreTake(lock, MSEC(CONFIG_SYS_DEVICE_LOCK_TIMEOUT_MS)) == pdTRUE;
  ERR_CHECK(taken, ERR_DEV_BUSY, .id = id, .op = s->op);  // the op of whoever holds it: a snapshot
  s->op = op;
  return NULL;
}

bool sys_device_slot_try_lock(uint8_t id, uint16_t op) {
  const SemaphoreHandle_t lock = id < SYS_DEVICE_COUNT ? lock_of(&s_slots[id]) : NULL;
  if (lock == NULL || xSemaphoreTake(lock, 0) != pdTRUE) {
    return false;  // no device yet, held by another task, or by this one (not recursive: its own take fails at once)
  }
  s_slots[id].op = op;
  return true;
}

void sys_device_slot_unlock(uint8_t id) {
  (void)xSemaphoreGive(lock_of(&s_slots[id]));
}

bool sys_device_slot_is_installed(uint8_t id) {
  return (flags_of(id) & SLOT_INSTALLED) != 0u;
}

bool sys_device_slot_is_suspended(uint8_t id) {
  return (flags_of(id) & (SLOT_INSTALLED | SLOT_SUSPENDED)) == (SLOT_INSTALLED | SLOT_SUSPENDED);
}

bool sys_device_slot_is_system(uint8_t id) {
  return (flags_of(id) & (SLOT_INSTALLED | SLOT_SYSTEM)) == (SLOT_INSTALLED | SLOT_SYSTEM);
}

bool sys_device_slot_is_kept(uint8_t id) {
  return (flags_of(id) & SLOT_INSTALLED) != 0u && (flags_of(id) & (SLOT_SYSTEM | SLOT_KEPT)) != 0u;
}

sys_device_slot_view_t sys_device_slot_view(uint8_t id) {
  const sys_device_slot_flag_e flags = flags_of(id);
  if ((flags & SLOT_INSTALLED) == 0u) {
    return (sys_device_slot_view_t){0};
  }
  return (sys_device_slot_view_t){
      .type = s_slots[id].type,
      .instance = s_slots[id].instance,
      .suspended = (flags & SLOT_SUSPENDED) != 0u,
      .remote = (flags & SLOT_REMOTE) != 0u,
  };
}

bool sys_device_slot_remote(uint8_t id, sys_device_remote_t* where) {
  U_CRITICAL_GUARD(&s_table_lock);
  const sys_device_slot_view_t device = sys_device_slot_view(id);
  if (device.remote) {
    *where = *(const sys_device_remote_t*)device.instance;
  }
  return device.remote;
}

uint8_t sys_device_slot_gen(uint8_t id) {
  const sys_device_slot_t* s = slot_or_null(id);
  return s != NULL ? __atomic_load_n(&s->gen, __ATOMIC_ACQUIRE) : 0;
}

uint64_t sys_device_slot_installed(void) {
  uint64_t mask = 0;
  for (uint32_t i = 0; i < SYS_DEVICE_COUNT; i++) {  // a snapshot, slot by slot
    if ((flags_of((uint8_t)i) & SLOT_INSTALLED) != 0u) {
      mask |= 1ULL << i;
    }
  }
  return mask;
}

err_h sys_device_slot_begin_create(uint8_t id) {
  sys_device_slot_t* s = &s_slots[id];
  ERR_CHECK((s->flags & SLOT_INSTALLED) == 0u, ERR_DEV_ID_TAKEN, .id = id);
  // Only the lock's holder writes it: its own read and the store make no race. Never 0 for a device.
  __atomic_store_n(&s->gen, s->gen == UINT8_MAX ? 1u : (uint8_t)(s->gen + 1u), __ATOMIC_RELEASE);
  return NULL;
}

void sys_device_slot_install(uint8_t id, const sys_device_type_t* type, void* instance, sys_device_create_flag_e flags,
                             bool remote) {
  sys_device_slot_t* s = &s_slots[id];
  s->type = type;
  s->instance = instance;
  // Last, with release: a reader without the lock takes the slot only now.
  flags_set(s,
            (uint8_t)(SLOT_INSTALLED | ((flags & SYS_DEVICE_CREATE_SYSTEM) != 0u ? SLOT_SYSTEM : 0u) |
                      ((flags & SYS_DEVICE_CREATE_KEEP) != 0u ? SLOT_KEPT : 0u) | (remote ? SLOT_REMOTE : 0u)),
            UINT8_MAX);
}

bool sys_device_slot_begin_remove(uint8_t id, uint64_t* users) {
  sys_device_slot_t* s = &s_slots[id];
  U_CRITICAL_GUARD(&s_table_lock);
  *users = s->used_by;
  const bool free_of_users = s->used_by == 0;
  if (free_of_users) {
    flags_set(s, SLOT_REMOVING, 0u);  // with the check, in one critical section with sys_device_slot_use
  }
  return free_of_users;
}

void sys_device_slot_uninstall(uint8_t id) {
  sys_device_slot_t* s = &s_slots[id];
  U_CRITICAL_GUARD(&s_table_lock);
  for (uint64_t m = s->uses; m != 0; m &= m - 1) {  // the devices this one used are free of it
    s_slots[__builtin_ctzll(m)].used_by &= ~(1ULL << id);
  }
  flags_set(s, 0u, UINT8_MAX);  // first: a reader without the lock stops taking the slot
  // The device's fields; the slot's stay. `in_flight` is 0 (drained) and `flags` cleared just now: not in the memset.
  memset(&s->type, 0, offsetof(sys_device_slot_t, in_flight) - offsetof(sys_device_slot_t, type));
}

void sys_device_slot_set_suspended(uint8_t id, bool suspended) {
  flags_set(&s_slots[id], suspended ? SLOT_SUSPENDED : 0u, suspended ? 0u : SLOT_SUSPENDED);
}

err_h sys_device_slot_enter(uint8_t id) {
  sys_device_slot_t* s = &s_slots[id];
  // Only the lock's holder counts up (this one), so the count cannot pass the limit between the check and the add.
  const bool full = __atomic_load_n(&s->in_flight, __ATOMIC_RELAXED) >= UINT8_MAX;
  if (!full) {
    (void)__atomic_add_fetch(&s->in_flight, 1u, __ATOMIC_RELAXED);
  }
  ERR_CHECK(!full, ERR_FULL, .max = UINT8_MAX);  // 255 calls of one device at once: a leak of leave()
  return NULL;
}

void sys_device_slot_leave(uint8_t id) {
  (void)__atomic_sub_fetch(&s_slots[id].in_flight, 1u, __ATOMIC_RELEASE);  // what the call did, before drain sees it
}

void sys_device_slot_drain(uint8_t id) {
  while (__atomic_load_n(&s_slots[id].in_flight, __ATOMIC_ACQUIRE) != 0u) {
    vTaskDelay(1);  // a NOLOCK call bounds its own time (SYS_DEVICE_OP_NOLOCK)
  }
}

err_h sys_device_slot_res_push(uint8_t id, sys_device_res_t* res) {
  ERR_CHECK(id < SYS_DEVICE_COUNT, ERR_DEV_BAD_ID, .id = id);
  sys_device_slot_t* s = &s_slots[id];
  ERR_CHECK(held_by_me(s), ERR_DEV_NOT_LOCKED, .id = id);
  res->next = s->res;
  s->res = res;
  return NULL;
}

sys_device_res_t* sys_device_slot_res_pop(uint8_t id) {
  sys_device_res_t* res = s_slots[id].res;
  if (res != NULL) {
    s_slots[id].res = res->next;
    res->next = NULL;
  }
  return res;
}

/**
 * @brief Whether device `from` uses device `to`, itself or through the devices it uses. The table lock is held: at
 * most one step per slot, a few bit operations each.
 * @param[in] from The device that may use `to`
 * @param[in] to   The device it may reach
 * @return true when `from` reaches `to` through the uses
 */
static bool uses_reach(uint8_t from, uint8_t to) {
  uint64_t seen = 0;
  uint64_t todo = 1ULL << from;
  bool reached = false;
  while (todo != 0 && !reached) {
    const uint32_t i = (uint32_t)__builtin_ctzll(todo);
    todo &= todo - 1;
    seen |= 1ULL << i;
    reached = i == to;
    todo |= s_slots[i].uses & ~seen;
  }
  return reached;
}

err_h sys_device_slot_use(uint8_t user, uint8_t dep) {
  ERR_CHECK(user < SYS_DEVICE_COUNT, ERR_DEV_BAD_ID, .id = user);
  ERR_CHECK(held_by_me(&s_slots[user]), ERR_DEV_NOT_LOCKED, .id = user);
  ERR_CHECK(dep < SYS_DEVICE_COUNT && dep != user, ERR_DEV_NOT_FOUND, .id = dep);
  bool exists = false;
  bool cycle = false;
  {
    U_CRITICAL_GUARD(&s_table_lock);
    exists = (flags_of(dep) & (SLOT_INSTALLED | SLOT_REMOVING)) == SLOT_INSTALLED;
    cycle = exists && uses_reach(dep, user);
    if (exists && !cycle) {
      s_slots[user].uses |= 1ULL << dep;
      s_slots[dep].used_by |= 1ULL << user;
    }
  }
  ERR_CHECK(exists, ERR_DEV_NOT_FOUND, .id = dep);
  ERR_CHECK(!cycle, ERR_DEV_CYCLE, .id = user, .dep = dep);
  return NULL;
}

uint64_t sys_device_slot_used_by(uint8_t id) {
  if (id >= SYS_DEVICE_COUNT) {
    return 0;
  }
  U_CRITICAL_GUARD(&s_table_lock);
  return s_slots[id].used_by;
}
