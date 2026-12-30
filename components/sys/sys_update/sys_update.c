/**
 * @file sys_update.c
 * @brief The steps of an update (sys_update.h).
 */
#include "sys_update.h"

#include <stdatomic.h>

#include "board_id.h"
#include "board_time.h"
#include "kconfig/sys_update.h"
#include "sys_update_port.h"

ERR_MODULE_DEFINE(MODULE_ID_UPDATE, ERR_UPDATE_MAP)

static struct {
  atomic_bool busy;
  _Atomic sys_update_state_e state;
  _Atomic uint32_t taken;
  uint32_t packed;
  uint32_t size;
} s_update;

/** @brief Runs `call` unless another task works on the update: nobody waits for the flash of somebody else. */
#define ALONE(call)                                                  \
  do {                                                               \
    ERR_CHECK(!atomic_exchange(&s_update.busy, true), ERR_UPDATE_BUSY); \
    err_h alone_ = (call);                                           \
    atomic_store(&s_update.busy, false);                             \
    return alone_;                                                   \
  } while (0)

err_h sys_update_info(sys_update_info_t* info) {
  const sys_update_state_e state = s_update.state;
  *info = (sys_update_info_t){.state = state == SYS_UPDATE_IDLE && update_port_taken_back() ? SYS_UPDATE_TAKEN_BACK : state, .confirmed = update_port_confirmed(), .room = update_port_room(),
                              .taken = s_update.taken, .build = board_build_id()};
  return NULL;
}

static err_h drop(void) {
  if (s_update.state == SYS_UPDATE_WRITING) {
    update_port_abort();
    s_update.state = SYS_UPDATE_IDLE;
  }
  return NULL;
}

static err_h begin(uint32_t size, uint32_t packed) {
  ERR_CHECK(update_port_confirmed(), ERR_UPDATE_UNSURE);  // the other slot holds the way back
  const uint32_t room = update_port_room();
  ERR_CHECK(size != 0 && packed != 0, ERR_BAD_ARG);
  ERR_CHECK(size <= room, ERR_UPDATE_NO_ROOM, .size = size, .room = room);
  ERR_TRY(drop());
  ERR_TRY(update_port_begin());
  s_update.size = size;
  s_update.packed = packed;
  s_update.taken = 0;
  s_update.state = SYS_UPDATE_WRITING;
  return NULL;
}

err_h sys_update_begin(uint32_t size, uint32_t packed) {
  ALONE(begin(size, packed));
}

static err_h take(uint32_t at, const void* data, uint32_t len) {
  ERR_CHECK(s_update.state == SYS_UPDATE_WRITING, ERR_UPDATE_NONE);
  ERR_CHECK(at == s_update.taken, ERR_UPDATE_ORDER, .at = at, .need = s_update.taken);
  uint32_t size = 0;
  err_h err = len <= s_update.packed - at ? update_port_write(data, len, &size) : ERR_NEW(ERR_UPDATE_BAD_IMAGE);
  if (err == NULL && size > s_update.size) {
    err = ERR_NEW(ERR_UPDATE_BAD_IMAGE);  // it unpacks to more than was said
  }
  if (err != NULL) {
    ERR_KEEP_FIRST(err, drop());
    return err;
  }
  s_update.taken = at + len;
  return NULL;
}

err_h sys_update_write(uint32_t at, const void* data, uint32_t len) {
  ALONE(take(at, data, len));
}

static err_h end(void) {
  ERR_CHECK(s_update.state == SYS_UPDATE_WRITING, ERR_UPDATE_NONE);
  if (s_update.taken != s_update.packed) {
    ERR_TRY(drop());
    return ERR_NEW(ERR_UPDATE_BAD_IMAGE);
  }
  s_update.state = SYS_UPDATE_IDLE;
  ERR_TRY(update_port_end());
  s_update.state = SYS_UPDATE_READY;
  return NULL;
}

err_h sys_update_end(void) {
  ALONE(end());
}

err_h sys_update_abort(void) {
  ALONE(drop());
}

err_h sys_update_confirm(void) {
  if (update_port_confirmed()) {
    return NULL;
  }
  ALONE(update_port_confirm());
}

void sys_update_settle(bool reachable) {
  if (update_port_confirmed()) {
    return;
  }
  if (!reachable) {
    update_port_take_back();
    return;  // not on a chip: it has restarted
  }
  board_time_delay_ms(CONFIG_SYS_UPDATE_CONFIRM_S * 1000u);
  err_report(sys_update_confirm());
}
