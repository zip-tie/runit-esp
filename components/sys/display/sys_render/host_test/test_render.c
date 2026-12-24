/**
 * @file test_render.c
 * @brief Host tests of sys_render (sys_render.c, router/sys_render_router.c): install/reset validation and rollback,
 *        native geometry un-swapping, rotation, state transitions, flush/timeout/refusal handling, display events,
 *        pool_check, test_screen, and MODULE_ID_RENDER router ops; one draw buffer (the variant one_buffer).
 */
#include <stdlib.h>
#include <string.h>

#include "host_err.h"
#include "../../../sys_device/host_test/devtest.h"
#include "kconfig/sys_render.h"
#include "router.h"
#include "sys_display_contract/sys_display_contract.h"
#include "sys_render/internal/sys_render_internal.h"
#include "sys_render/router/sys_render_router.h"
#include "sys_render/sys_render.h"
#include "board_mem.h"
#include "sys_render/sys_render_interface.h"

#define DISP_TYPE 0x7F61u

extern display_geometry_t tdisp_geom;
extern uint8_t tdisp_orient;
extern uint32_t tdisp_orient_set_calls;
extern uint32_t tdisp_flush_calls;
extern bool tdisp_flush_fail;
extern bool tdisp_flush_complete_sync;
extern display_flush_done_f tdisp_last_done;
extern void* tdisp_last_done_ctx;

/* ---- fake board_mem_* ------------------------------------------------------------------------------------------ */

static int s_mem_alloc_live;
static int s_mem_fail_after = -1;
static uint32_t s_mem_fail_caps;

void* board_mem_alloc(uint32_t bytes, uint32_t caps) {
  if ((s_mem_fail_caps != 0u) && ((caps & s_mem_fail_caps) == s_mem_fail_caps)) {
    return NULL;
  }
  if (s_mem_fail_after == 0) {
    return NULL;
  }
  if (s_mem_fail_after > 0) {
    s_mem_fail_after--;
  }
  void* p = malloc(bytes);
  if (p != NULL) {
    s_mem_alloc_live++;
  }
  return p;
}

void board_mem_free(void* ptr) {
  if (ptr != NULL) {
    s_mem_alloc_live--;
    free(ptr);
  }
}

uint32_t board_mem_largest_free(uint32_t caps) {
  (void)caps;
  return 4096u;
}

/* ---- fake sys_render_driver ------------------------------------------------------------------------------------ */

static int s_drv_inits;
static int s_drv_deinits;
static int s_drv_disp_created;
static int s_drv_disp_deleted;
static int s_drv_invalidates;
static int s_drv_flush_ready;
static int s_drv_test_screens;
static int s_drv_timer_calls;
static uint8_t s_drv_rotation;
static sys_render_display_cfg_t s_drv_cfg;
static bool s_drv_init_fail;
static bool s_drv_disp_fail;
static uint32_t s_drv_pool_biggest = 65536u;
/** @brief What the fake's test screen takes of the pool. */
#define TEST_SCREEN_BYTES 5000u
static bool s_drv_trigger_flush;
static bool s_drv_trigger_wait;

static void drv_set_pool(void* pool, uint32_t bytes) {
  (void)pool, (void)bytes;
}

static bool drv_init(uint32_t (*tick_ms)(void)) {
  (void)tick_ms;
  if (s_drv_init_fail) {
    return false;
  }
  s_drv_inits++;
  return true;
}

static void drv_deinit(void) {
  s_drv_deinits++;
}

static uint32_t drv_timer_handler(void) {
  s_drv_timer_calls++;
  if (s_drv_trigger_flush && s_drv_cfg.flush != NULL) {
    s_drv_trigger_flush = false;
    const display_window_t w = {.x1 = 0, .y1 = 0, .x2 = 15, .y2 = 15};
    const uint8_t px[16] = {0};
    s_drv_cfg.flush(s_drv_cfg.ctx, &w, px, sizeof px);
    if (s_drv_trigger_wait && s_drv_cfg.wait != NULL) {
      s_drv_trigger_wait = false;
      s_drv_cfg.wait(s_drv_cfg.ctx);
    }
  }
  return 20u;
}

static void* drv_display_create(const sys_render_display_cfg_t* cfg) {
  if (s_drv_disp_fail) {
    return NULL;
  }
  s_drv_cfg = *cfg;
  s_drv_disp_created++;
  return &s_drv_cfg;
}

static void drv_display_delete(void* disp) {
  (void)disp;
  s_drv_disp_deleted++;
}

static void drv_display_set_rotation(void* disp, uint8_t rot) {
  (void)disp;
  s_drv_rotation = rot;
}

static void drv_display_flush_ready(void* disp) {
  (void)disp;
  s_drv_flush_ready++;
}

static void drv_invalidate_screen(void) {
  s_drv_invalidates++;
}

static uint32_t drv_pool_free_biggest(void) {
  return s_drv_pool_biggest;
}

static void drv_draw_test_screen(void) {
  s_drv_test_screens++;
}

const sys_render_driver_t sys_render_driver = {
    .set_pool = drv_set_pool,
    .init = drv_init,
    .deinit = drv_deinit,
    .timer_handler = drv_timer_handler,
    .display_create = drv_display_create,
    .display_delete = drv_display_delete,
    .display_set_rotation = drv_display_set_rotation,
    .display_flush_ready = drv_display_flush_ready,
    .invalidate_screen = drv_invalidate_screen,
    .pool_free_biggest = drv_pool_free_biggest,
    .draw_test_screen = drv_draw_test_screen,
    .test_screen_bytes = TEST_SCREEN_BYTES,
};

/* ---- helpers --------------------------------------------------------------------------------------------------- */

/** @brief The adapter's events since setUp. */
static host_events_t s_render_events;

static sys_render_install_t valid_install(uint8_t disp_id) {
  return (sys_render_install_t){
      .display = disp_id,
      .refresh_hz = 30u,
      .heap_bytes = CONFIG_SYS_RENDER_HEAP_BYTES_MIN,
  };
}

void setUp(void) {
  dev_setup();
  TEST_ASSERT_NULL(sys_render_reset());
  host_idle();

  tdisp_geom = (display_geometry_t){
      .width = 240,
      .height = 320,
      .flush_max = 240u * 2u * 20u,
      .format = SYS_DISPLAY_FORMAT_RGB565_SWAPPED,
  };
  tdisp_orient = SYS_DISPLAY_ORIENTATION_0;
  tdisp_orient_set_calls = 0;
  tdisp_flush_calls = 0;
  tdisp_flush_fail = false;
  tdisp_flush_complete_sync = true;
  tdisp_last_done = NULL;
  tdisp_last_done_ctx = NULL;

  s_mem_fail_after = -1;
  s_mem_fail_caps = 0;
  s_drv_inits = s_drv_deinits = 0;
  s_drv_disp_created = s_drv_disp_deleted = 0;
  s_drv_invalidates = s_drv_flush_ready = s_drv_test_screens = s_drv_timer_calls = 0;
  s_drv_rotation = 0xFF;
  s_drv_init_fail = s_drv_disp_fail = false;
  s_drv_pool_biggest = 65536u;
  s_drv_trigger_flush = s_drv_trigger_wait = false;

  host_events_listen(&s_render_events, SYS_EVENT_FILTER(EVT_TAG(MODULE_ID_RENDER, SYS_EVENT_ANY_CODE)));
}

void tearDown(void) {
  TEST_ASSERT_NULL(sys_render_reset());
  host_idle();
  host_events_stop(&s_render_events);
  TEST_ASSERT_EQUAL_INT(0, s_mem_alloc_live);
  host_reports_clear();
  dev_teardown();
}

void test_install_validation_and_rollback_on_alloc_or_engine_fail(void) {
  TEST_ASSERT_NULL(create_raw(1, DISP_TYPE, 0, NULL, 0));

  TEST_ASSERT_ERR_IS(ERR_NULL_PTR, sys_render_install(NULL));
  TEST_ASSERT_ERR_IS(ERR_NULL_PTR, sys_render_get_install(NULL));
  TEST_ASSERT_ERR_IS(ERR_NULL_PTR, sys_render_get_rotation(NULL));
  TEST_ASSERT_ERR_IS(ERR_NULL_PTR, sys_render_get_state(NULL));

  sys_render_install_t bad = valid_install(1);
  bad.refresh_hz = CONFIG_SYS_RENDER_REFRESH_HZ_MIN - 1u;
  TEST_ASSERT_ERR_IS(ERR_RENDER_REFRESH_HZ_OUT_OF_RANGE, sys_render_install(&bad));
  bad = valid_install(1);
  bad.heap_bytes = CONFIG_SYS_RENDER_HEAP_BYTES_MAX + 1u;
  TEST_ASSERT_ERR_IS(ERR_RENDER_HEAP_BYTES_OUT_OF_RANGE, sys_render_install(&bad));

  tdisp_geom.format = SYS_DISPLAY_FORMAT_RGB888;
  const sys_render_install_t ok = valid_install(1);
  TEST_ASSERT_ERR_IS(ERR_RENDER_PIXEL_FORMAT_UNSUPPORTED, sys_render_install(&ok));
  tdisp_geom.format = SYS_DISPLAY_FORMAT_RGB565_SWAPPED;

  tdisp_geom.flush_max = 100u;
  TEST_ASSERT_ERR_IS(ERR_RENDER_ROW_EXCEEDS_FLUSH_MAX, sys_render_install(&ok));
  tdisp_geom.flush_max = 240u * 2u * 20u;

  /* Engine init fail rolls back pool allocation cleanly. */
  s_drv_init_fail = true;
  TEST_ASSERT_ERR_IS(ERR_RENDER_ALLOC_FAILED, sys_render_install(&ok));
  TEST_ASSERT_EQUAL_INT(0, s_mem_alloc_live);
  s_drv_init_fail = false;

  /* Display create fail rolls back engine + buffers + pool. */
  s_drv_disp_fail = true;
  TEST_ASSERT_ERR_IS(ERR_RENDER_ALLOC_FAILED, sys_render_install(&ok));
  TEST_ASSERT_EQUAL_INT(0, s_mem_alloc_live);
  TEST_ASSERT_EQUAL_INT(1, s_drv_deinits);
  s_drv_disp_fail = false;

  /* Draw buffer alloc fail rolls back cleanly. */
  s_mem_fail_after = 1;  // pool succeeds, first draw buffer fails on both primary and fallback
  TEST_ASSERT_ERR_IS(ERR_RENDER_ALLOC_FAILED, sys_render_install(&ok));
  TEST_ASSERT_EQUAL_INT(0, s_mem_alloc_live);
  s_mem_fail_after = -1;

  /* Valid install succeeds; second install fails with ALREADY_INSTALLED. */
  TEST_ASSERT_NULL(sys_render_install(&ok));
  TEST_ASSERT_ERR_IS(ERR_RENDER_ALREADY_INSTALLED, sys_render_install(&ok));
  sys_render_install_t got = {0};
  TEST_ASSERT_NULL(sys_render_get_install(&got));
  TEST_ASSERT_EQUAL_UINT8(1, got.display);
  TEST_ASSERT_EQUAL_UINT8(30, got.refresh_hz);
}

void test_the_engine_gets_as_many_buffers_as_configured(void) {
  TEST_ASSERT_NULL(create_raw(1, DISP_TYPE, 0, NULL, 0));
  const sys_render_install_t ok = valid_install(1);
  TEST_ASSERT_NULL(sys_render_install(&ok));
  TEST_ASSERT_EQUAL_INT(1 + CONFIG_SYS_RENDER_BUF_COUNT, s_mem_alloc_live);  // the pool and the buffers
  TEST_ASSERT_NOT_NULL(s_drv_cfg.buf1);
  TEST_ASSERT_EQUAL(CONFIG_SYS_RENDER_BUF_COUNT == 2, s_drv_cfg.buf2 != NULL);
}

void test_the_test_screen_is_drawn_only_when_the_pool_has_room_for_all_of_it(void) {
  TEST_ASSERT_ERR_IS(ERR_RENDER_NOT_INSTALLED, sys_render_test_screen());
  TEST_ASSERT_NULL(create_raw(1, DISP_TYPE, 0, NULL, 0));
  const sys_render_install_t ok = valid_install(1);
  TEST_ASSERT_NULL(sys_render_install(&ok));

  s_drv_pool_biggest = TEST_SCREEN_BYTES + CONFIG_SYS_RENDER_POOL_RESERVE_BYTES - 1u;
  TEST_ASSERT_ERR_IS(ERR_RENDER_POOL_BELOW_RESERVE, sys_render_test_screen());
  TEST_ASSERT_EQUAL_INT(0, s_drv_test_screens);

  s_drv_pool_biggest++;
  TEST_ASSERT_NULL(sys_render_test_screen());
  TEST_ASSERT_EQUAL_INT(1, s_drv_test_screens);
}

void test_an_end_that_came_after_its_timeout_does_not_end_the_next_flush(void) {
  TEST_ASSERT_NULL(create_raw(1, DISP_TYPE, 0, NULL, 0));
  const sys_render_install_t ok = valid_install(1);
  TEST_ASSERT_NULL(sys_render_install(&ok));
  TEST_ASSERT_NULL(sys_render_start());
  host_idle();
  tdisp_flush_complete_sync = false;

  s_drv_trigger_flush = s_drv_trigger_wait = true;
  (void)sys_render_task_step();
  TEST_ASSERT_EQUAL_UINT32(1, host_reports_with(ERR_DISPLAY_FLUSH_TIMEOUT));
  tdisp_last_done(tdisp_last_done_ctx);

  s_drv_trigger_flush = s_drv_trigger_wait = true;  // this one's end does not come either
  (void)sys_render_task_step();
  TEST_ASSERT_EQUAL_UINT32(2, host_reports_with(ERR_DISPLAY_FLUSH_TIMEOUT));
}

void test_native_geometry_unswap_rotation_and_lifecycle_events(void) {
  /* Display currently at 90 deg reports 320x240; render must un-swap to native 240x320. */
  tdisp_geom.width = 320;
  tdisp_geom.height = 240;
  tdisp_orient = SYS_DISPLAY_ORIENTATION_90;
  TEST_ASSERT_NULL(create_raw(1, DISP_TYPE, 0, NULL, 0));

  const sys_render_install_t ok = valid_install(1);
  TEST_ASSERT_NULL(sys_render_install(&ok));
  TEST_ASSERT_EQUAL_UINT16(240, s_drv_cfg.w);
  TEST_ASSERT_EQUAL_UINT16(320, s_drv_cfg.h);
  TEST_ASSERT_EQUAL_UINT8(SYS_DISPLAY_ORIENTATION_90, s_drv_rotation);

  uint8_t state = 0xFF, rot = 0xFF;
  TEST_ASSERT_NULL(sys_render_get_state(&state));
  TEST_ASSERT_EQUAL_UINT8(SYS_RENDER_STATE_STOPPED, state);
  TEST_ASSERT_NULL(sys_render_get_rotation(&rot));
  TEST_ASSERT_EQUAL_UINT8(SYS_DISPLAY_ORIENTATION_90, rot);

  TEST_ASSERT_ERR_IS(ERR_RANGE, sys_render_set_rotation(SYS_DISPLAY_ORIENTATION_270 + 1u));
  TEST_ASSERT_NULL(sys_render_set_rotation(SYS_DISPLAY_ORIENTATION_180));
  host_idle();
  TEST_ASSERT_EQUAL_UINT8(SYS_DISPLAY_ORIENTATION_180, tdisp_orient);
  TEST_ASSERT_EQUAL_UINT8(SYS_DISPLAY_ORIENTATION_180, s_drv_rotation);
  TEST_ASSERT_EQUAL_UINT32(1, host_events_of(&s_render_events, SYS_EVENT_FILTER(RENDER_EV_ROTATION_CHANGED)));

  TEST_ASSERT_NULL(sys_render_start());
  host_idle();
  TEST_ASSERT_NULL(sys_render_get_state(&state));
  TEST_ASSERT_EQUAL_UINT8(SYS_RENDER_STATE_RUNNING, state);

  /* Suspend display -> PAUSED; resume -> turns panel + invalidates + RUNNING. */
  TEST_ASSERT_NULL(SYS_DEVICE_SET(1, CONTRACT_SYS_DEVICE, OP_SUSPEND));
  host_idle();
  TEST_ASSERT_NULL(sys_render_get_state(&state));
  TEST_ASSERT_EQUAL_UINT8(SYS_RENDER_STATE_PAUSED, state);

  const uint32_t inv_before = (uint32_t)s_drv_invalidates;
  TEST_ASSERT_NULL(SYS_DEVICE_SET(1, CONTRACT_SYS_DEVICE, OP_RESUME));
  host_idle();
  TEST_ASSERT_NULL(sys_render_get_state(&state));
  TEST_ASSERT_EQUAL_UINT8(SYS_RENDER_STATE_RUNNING, state);
  TEST_ASSERT_GREATER_THAN_UINT32(inv_before, (uint32_t)s_drv_invalidates);

  /* Removing display drops adapter and publishes RENDER_EV_RESET. */
  TEST_ASSERT_NULL(SYS_DEVICE_SET(1, CONTRACT_SYS_DEVICE, OP_REMOVE));
  host_idle();
  TEST_ASSERT_NULL(sys_render_get_state(&state));
  TEST_ASSERT_EQUAL_UINT8(SYS_RENDER_STATE_EMPTY, state);
  TEST_ASSERT_EQUAL_UINT32(1, host_events_of(&s_render_events, SYS_EVENT_FILTER(RENDER_EV_RESET)));
}

void test_flush_refusal_timeout_pool_check_and_router_ops(void) {
  TEST_ASSERT_NULL(create_raw(1, DISP_TYPE, 0, NULL, 0));

  /* Router INSTALL write + read + START + TEST_SCREEN + ROTATION + STOP + RESET. */
  uint8_t buf[64];
  cmd_out_t out = {.data = buf, .cap = sizeof buf};
  const sys_render_install_t inst = valid_install(1);
  uint8_t req[3 + sizeof inst] = {MODULE_ID_RENDER, CMD_DIR_WRITE, RENDER_OP_INSTALL};
  memcpy(req + 3, &inst, sizeof inst);
  TEST_ASSERT_NULL(router_route((cmd_in_t){req, sizeof req}, &out));

  const uint8_t rd_inst[] = {MODULE_ID_RENDER, CMD_DIR_READ, RENDER_OP_INSTALL};
  out.len = 0;
  TEST_ASSERT_NULL(router_route((cmd_in_t){rd_inst, sizeof rd_inst}, &out));
  TEST_ASSERT_EQUAL_UINT32(sizeof inst, out.len);

  const uint8_t start_cmd[] = {MODULE_ID_RENDER, CMD_DIR_WRITE, RENDER_OP_START};
  TEST_ASSERT_NULL(router_route((cmd_in_t){start_cmd, sizeof start_cmd}, &out));

  const uint8_t ts_cmd[] = {MODULE_ID_RENDER, CMD_DIR_WRITE, RENDER_OP_TEST_SCREEN};
  TEST_ASSERT_NULL(router_route((cmd_in_t){ts_cmd, sizeof ts_cmd}, &out));
  TEST_ASSERT_EQUAL_INT(1, s_drv_test_screens);

  /* pool_check passes above reserve and fails below reserve. */
  s_drv_pool_biggest = CONFIG_SYS_RENDER_POOL_RESERVE_BYTES + 100u;
  TEST_ASSERT_NULL(sys_render_pool_check(100u));
  TEST_ASSERT_ERR_IS(ERR_RENDER_POOL_BELOW_RESERVE, sys_render_pool_check(101u));

  /* Sync flush + wait succeeds and notifies flush_ready. */
  s_drv_trigger_flush = true;
  s_drv_trigger_wait = true;
  (void)sys_render_task_step();
  TEST_ASSERT_EQUAL_UINT32(1, tdisp_flush_calls);
  TEST_ASSERT_EQUAL_INT(1, s_drv_flush_ready);

  /* Refused flush reports once and schedules redraw. */
  host_reports_clear();
  tdisp_flush_fail = true;
  s_drv_trigger_flush = true;
  TEST_ASSERT_EQUAL_UINT32(0u, sys_render_task_step());  // redraw forces next_ms = 0
  TEST_ASSERT_EQUAL_UINT32(1, host_reports_count());
  s_drv_trigger_flush = true;
  (void)sys_render_task_step();
  TEST_ASSERT_EQUAL_UINT32(1, host_reports_count());  // deduplicated until one succeeds
  tdisp_flush_fail = false;

  const uint8_t stop_cmd[] = {MODULE_ID_RENDER, CMD_DIR_WRITE, RENDER_OP_STOP};
  TEST_ASSERT_NULL(router_route((cmd_in_t){stop_cmd, sizeof stop_cmd}, &out));
  const uint8_t reset_cmd[] = {MODULE_ID_RENDER, CMD_DIR_WRITE, RENDER_OP_RESET};
  TEST_ASSERT_NULL(router_route((cmd_in_t){reset_cmd, sizeof reset_cmd}, &out));
}
