/**
 * @file fake_update_port.c
 * @brief The chip's side of an update for the tests (fake_update_port.h).
 */
#include "fake_update_port.h"

#include "sys_update_errors.h"
#include "sys_update_port.h"

struct fake_update_s fake_update;

uint32_t board_build_id(void) {
  return 0x11223344;
}

uint32_t update_port_room(void) {
  return fake_update.room;
}

bool update_port_confirmed(void) {
  return fake_update.confirmed;
}

bool update_port_taken_back(void) {
  return fake_update.taken_back;
}

err_h update_port_begin(void) {
  ERR_CHECK(!fake_update.fail_begin, ERR_BAD_ARG);
  fake_update.open = true;
  fake_update.size = 0;
  return NULL;
}

err_h update_port_write(const void* data, uint32_t len, uint32_t* size) {
  (void)data;
  ERR_CHECK(!fake_update.fail_write, ERR_UPDATE_BAD_IMAGE);
  fake_update.size += 2u * len;
  *size = fake_update.size;
  return NULL;
}

err_h update_port_end(void) {
  fake_update.open = false;
  ERR_CHECK(!fake_update.fail_end, ERR_UPDATE_BAD_IMAGE);
  fake_update.picked = true;
  return NULL;
}

void update_port_abort(void) {
  fake_update.open = false;
}

err_h update_port_confirm(void) {
  fake_update.confirmed = true;
  return NULL;
}

void update_port_take_back(void) {
  fake_update.gave_up = true;
}
