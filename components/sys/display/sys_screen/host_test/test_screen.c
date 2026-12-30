/**
 * @file test_screen.c
 * @brief Host tests of sys_screen (sys_screen.c, sys_screen_props.c): object tree add/remove/engine-deleted/reset,
 *        property type/size/range/pool validation, resettable properties, show and shown tracking, and render lock.
 */
#include <stdbool.h>
#include <string.h>

#include "kconfig/sys_screen.h"
#include "sys_event.h"
#include "sys_render.h"
#include "sys_screen.h"
#include "sys_screen_interface.h"

#include "host_freertos.h"
#include "host_err.h"
#include "host_test.h"

ERR_MODULE_DEFINE(MODULE_ID_RENDER, ERR_SYS_RENDER_MAP)

#define MAX CONFIG_SYS_SCREEN_OBJECTS_MAX

/* ---- fake render adapter: lock and pool check ------------------------------------------------------------------ */

static int s_lock_depth;
static int s_unlocked_calls;
static bool s_pool_full;
static uint32_t s_pool_need;

void sys_render_lock(void) {
  s_lock_depth++;
}

void sys_render_unlock(void) {
  s_lock_depth--;
}

err_h sys_render_pool_check(uint32_t need) {
  if (s_lock_depth == 0) {
    s_unlocked_calls++;
  }
  s_pool_need = need;
  ERR_CHECK(!s_pool_full, ERR_RENDER_POOL_BELOW_RESERVE, .free = 0, .need = need, .reserve = 0);
  return NULL;
}

/* ---- fake engine: tree of objects ------------------------------------------------------------------------------ */

#define FAKE_MAX 512

typedef struct {
  bool alive;
  sys_screen_type_e type;
  uint8_t id;
  int parent;
} fake_obj_t;

static fake_obj_t s_objs[FAKE_MAX];
static int s_obj_n;
static bool s_create_fails;

static void* fake_make(sys_screen_type_e type, int parent, uint8_t id) {
  if (s_lock_depth == 0) {
    s_unlocked_calls++;
  }
  if (s_create_fails || s_obj_n == FAKE_MAX) {
    return NULL;
  }
  fake_obj_t* o = &s_objs[s_obj_n++];
  *o = (fake_obj_t){.alive = true, .type = type, .id = id, .parent = parent};
  return o;
}

static void* fake_create(sys_screen_type_e type, void* parent, uint8_t id) {
  return fake_make(type, parent == NULL ? -1 : (int)((fake_obj_t*)parent - s_objs), id);
}

static void fake_destroy(void* obj) {
  if (s_lock_depth == 0) {
    s_unlocked_calls++;
  }
  fake_obj_t* o = obj;
  o->alive = false;
  sys_screen_engine_deleted(o->id);
  for (int i = 0; i < s_obj_n; i++) {
    if (s_objs[i].alive && s_objs[i].parent == (int)(o - s_objs)) {
      fake_destroy(&s_objs[i]);
    }
  }
}

static int s_set_n;
static int s_set_obj;
static uint8_t s_set_type;
static uint8_t s_set_prop;
static uint32_t s_set_len;
static uint8_t s_set_data[CONFIG_SYS_SCREEN_TEXT_MAX + 1];
static int s_shown = -1;

static void fake_set(void* obj, sys_screen_type_e type, sys_screen_prop_e prop, const void* data, uint32_t len) {
  if (s_lock_depth == 0) {
    s_unlocked_calls++;
  }
  s_set_n++;
  s_set_obj = (int)((fake_obj_t*)obj - s_objs);
  s_set_type = type;
  s_set_prop = prop;
  s_set_len = len;
  if (len > 0) {
    memcpy(s_set_data, data, len);
  }
}

static void fake_show(void* obj) {
  if (s_lock_depth == 0) {
    s_unlocked_calls++;
  }
  s_shown = (int)((fake_obj_t*)obj - s_objs);
}

const sys_screen_driver_t sys_screen_driver = {
    .create = fake_create,
    .destroy = fake_destroy,
    .set = fake_set,
    .show = fake_show,
};

static int alive_objects(void) {
  int n = 0;
  for (int i = 0; i < s_obj_n; i++) {
    n += s_objs[i].alive ? 1 : 0;
  }
  return n;
}

static err_h new_screen(uint8_t id) {
  return sys_screen_add(id, SYS_SCREEN_TYPE_SCREEN, SYS_SCREEN_ID_NONE);
}

static void render_reset(void) {
  sys_render_lock();
  TEST_ASSERT_NULL(SYS_EVENT_PUBLISH(RENDER_EV_RESET, 0, 0));
  sys_render_unlock();
}

static void make_tree(void) {
  TEST_ASSERT_NULL(new_screen(1));
  TEST_ASSERT_NULL(sys_screen_add(2, SYS_SCREEN_TYPE_CONTAINER, 1));
  TEST_ASSERT_NULL(sys_screen_add(3, SYS_SCREEN_TYPE_CONTAINER, 2));
  TEST_ASSERT_NULL(sys_screen_add(4, SYS_SCREEN_TYPE_LABEL, 3));
}

static void make_widgets(void) {
  TEST_ASSERT_NULL(new_screen(1));
  TEST_ASSERT_NULL(sys_screen_add(2, SYS_SCREEN_TYPE_CONTAINER, 1));
  TEST_ASSERT_NULL(sys_screen_add(3, SYS_SCREEN_TYPE_LABEL, 1));
  TEST_ASSERT_NULL(sys_screen_add(4, SYS_SCREEN_TYPE_BAR, 1));
}

static void make_gauges(void) {
  TEST_ASSERT_NULL(new_screen(1));
  TEST_ASSERT_NULL(sys_screen_add(2, SYS_SCREEN_TYPE_ARC, 1));
  TEST_ASSERT_NULL(sys_screen_add(3, SYS_SCREEN_TYPE_LED, 1));
  TEST_ASSERT_NULL(sys_screen_add(4, SYS_SCREEN_TYPE_CHART, 1));
}

void setUp(void) {
  s_lock_depth = 0;
  render_reset();
  memset(s_objs, 0, sizeof s_objs);
  s_obj_n = 0;
  s_create_fails = false;
  s_pool_full = false;
  s_unlocked_calls = 0;
  s_set_n = 0;
  s_shown = -1;
}

void tearDown(void) {
  host_idle();
  TEST_ASSERT_EQUAL_INT(0, s_lock_depth);
  TEST_ASSERT_EQUAL_INT(0, s_unlocked_calls);
}

/* ---- new and add ----------------------------------------------------------------------------------------------- */

void test_add_makes_a_tree_in_the_engine(void) {
  make_tree();
  TEST_ASSERT_EQUAL_INT(4, alive_objects());
  TEST_ASSERT_EQUAL_INT(-1, s_objs[0].parent);
  TEST_ASSERT_EQUAL_INT(2, s_objs[3].parent);
  TEST_ASSERT_EQUAL_UINT8(SYS_SCREEN_TYPE_LABEL, s_objs[3].type);
  TEST_ASSERT_EQUAL_UINT8(4, s_objs[3].id);
}

void test_ids_are_1_to_max(void) {
  err_h e = new_screen(0);
  TEST_ASSERT_EQUAL_HEX32(ERR_SCREEN_ID_OUT_OF_RANGE, err_tag(e));
  TEST_ASSERT_EQUAL_UINT8(0, ERR_DATA(e, ERR_SCREEN_ID_OUT_OF_RANGE)->id);
  TEST_ASSERT_EQUAL_UINT8(MAX, ERR_DATA(e, ERR_SCREEN_ID_OUT_OF_RANGE)->max);
  err_free(e);
  TEST_ASSERT_ERR_IS(ERR_SCREEN_ID_OUT_OF_RANGE, new_screen(MAX + 1));
  TEST_ASSERT_NULL(new_screen(MAX));
  TEST_ASSERT_ERR_IS(ERR_SCREEN_ID_OUT_OF_RANGE, sys_screen_add(0, SYS_SCREEN_TYPE_LABEL, MAX));
  TEST_ASSERT_ERR_IS(ERR_SCREEN_ID_OUT_OF_RANGE, sys_screen_remove(MAX + 1));
  TEST_ASSERT_EQUAL_INT(1, alive_objects());
}

void test_add_takes_only_a_type(void) {
  TEST_ASSERT_NULL(new_screen(1));
  const uint8_t bad[] = {SYS_SCREEN_TYPE_LAST + 1, 0xFF};
  for (unsigned i = 0; i < ARRAY_LEN(bad); i++) {
    err_h e = sys_screen_add(2, bad[i], 1);
    TEST_ASSERT_EQUAL_HEX32(ERR_SCREEN_TYPE_UNKNOWN, err_tag(e));
    TEST_ASSERT_EQUAL_UINT8(bad[i], ERR_DATA(e, ERR_SCREEN_TYPE_UNKNOWN)->type);
    err_free(e);
  }
  TEST_ASSERT_EQUAL_INT(1, s_obj_n);
}

void test_a_taken_id_is_refused(void) {
  TEST_ASSERT_NULL(new_screen(1));
  TEST_ASSERT_NULL(sys_screen_add(2, SYS_SCREEN_TYPE_LABEL, 1));
  err_h e = new_screen(2);
  TEST_ASSERT_EQUAL_HEX32(ERR_SCREEN_ID_TAKEN, err_tag(e));
  TEST_ASSERT_EQUAL_UINT8(2, ERR_DATA(e, ERR_SCREEN_ID_TAKEN)->id);
  err_free(e);
  TEST_ASSERT_ERR_IS(ERR_SCREEN_ID_TAKEN, sys_screen_add(1, SYS_SCREEN_TYPE_LABEL, 1));
  TEST_ASSERT_EQUAL_INT(2, s_obj_n);
}

void test_a_widgets_parent_exists_first_so_no_object_is_its_own(void) {
  TEST_ASSERT_NULL(new_screen(1));
  const uint8_t bad[] = {9, 2, SYS_SCREEN_ID_NONE, MAX + 1};
  for (unsigned i = 0; i < ARRAY_LEN(bad); i++) {
    err_h e = sys_screen_add(2, SYS_SCREEN_TYPE_LABEL, bad[i]);
    TEST_ASSERT_EQUAL_HEX32(ERR_SCREEN_PARENT, err_tag(e));
    TEST_ASSERT_EQUAL_UINT8(bad[i], ERR_DATA(e, ERR_SCREEN_PARENT)->parent);
    err_free(e);
  }
  TEST_ASSERT_EQUAL_INT(1, s_obj_n);
}

void test_a_screen_has_no_parent(void) {
  TEST_ASSERT_NULL(new_screen(1));
  err_h e = sys_screen_add(2, SYS_SCREEN_TYPE_SCREEN, 1);
  TEST_ASSERT_EQUAL_HEX32(ERR_SCREEN_PARENT, err_tag(e));
  TEST_ASSERT_EQUAL_UINT8(1, ERR_DATA(e, ERR_SCREEN_PARENT)->parent);
  err_free(e);
  TEST_ASSERT_EQUAL_INT(1, s_obj_n);
}

void test_a_pool_below_its_reserve_makes_nothing(void) {
  s_pool_full = true;
  TEST_ASSERT_ERR_IS(ERR_RENDER_POOL_BELOW_RESERVE, new_screen(1));
  s_pool_full = false;
  TEST_ASSERT_NULL(new_screen(1));
  s_pool_full = true;
  TEST_ASSERT_ERR_IS(ERR_RENDER_POOL_BELOW_RESERVE, sys_screen_add(2, SYS_SCREEN_TYPE_LABEL, 1));
  TEST_ASSERT_EQUAL_INT(1, s_obj_n);
}

void test_an_engine_that_makes_nothing_leaves_the_table_as_it_was(void) {
  s_create_fails = true;
  for (unsigned id = 1; id <= 3; id++) {
    err_h e = new_screen((uint8_t)id);
    TEST_ASSERT_EQUAL_HEX32(ERR_SCREEN_CREATE_FAILED, err_tag(e));
    TEST_ASSERT_EQUAL_UINT8(id, ERR_DATA(e, ERR_SCREEN_CREATE_FAILED)->id);
    err_free(e);
  }
  s_create_fails = false;
  for (unsigned id = 1; id <= 3; id++) {
    TEST_ASSERT_NULL(new_screen((uint8_t)id));
  }
  s_create_fails = true;
  TEST_ASSERT_ERR_IS(ERR_SCREEN_CREATE_FAILED, sys_screen_add(10, SYS_SCREEN_TYPE_LABEL, 1));
  s_create_fails = false;
  TEST_ASSERT_NULL(sys_screen_add(10, SYS_SCREEN_TYPE_LABEL, 1));
}

void test_every_id_from_1_to_max_holds_an_object(void) {
  TEST_ASSERT_NULL(new_screen(1));
  for (unsigned id = 2; id <= MAX; id++) {
    TEST_ASSERT_NULL(sys_screen_add((uint8_t)id, SYS_SCREEN_TYPE_LABEL, 1));
  }
  TEST_ASSERT_EQUAL_INT(MAX, alive_objects());
}

/* ---- remove ---------------------------------------------------------------------------------------------------- */

void test_remove_of_a_widget_takes_everything_inside_it(void) {
  make_tree();
  TEST_ASSERT_NULL(sys_screen_remove(2));
  TEST_ASSERT_EQUAL_INT(1, alive_objects());
  TEST_ASSERT_NULL(sys_screen_add(4, SYS_SCREEN_TYPE_LABEL, 1));
  TEST_ASSERT_ERR_IS(ERR_SCREEN_PARENT, sys_screen_add(5, SYS_SCREEN_TYPE_LABEL, 3));
}

void test_remove_of_a_screen_takes_all_of_it(void) {
  make_tree();
  TEST_ASSERT_NULL(new_screen(10));
  TEST_ASSERT_NULL(sys_screen_remove(1));
  TEST_ASSERT_EQUAL_INT(1, alive_objects());
  for (uint8_t id = 1; id <= 4; id++) {
    err_h e = sys_screen_remove(id);
    TEST_ASSERT_EQUAL_HEX32(ERR_SCREEN_NO_OBJECT, err_tag(e));
    TEST_ASSERT_EQUAL_UINT8(id, ERR_DATA(e, ERR_SCREEN_NO_OBJECT)->id);
    err_free(e);
  }
}

void test_an_object_the_engine_deletes_by_itself_frees_its_id(void) {
  make_tree();
  s_objs[3].alive = false;
  sys_screen_engine_deleted(4);
  sys_screen_engine_deleted(4);
  sys_screen_engine_deleted(0);
  sys_screen_engine_deleted(MAX + 1);
  TEST_ASSERT_NULL(sys_screen_add(4, SYS_SCREEN_TYPE_LABEL, 1));
  TEST_ASSERT_EQUAL_INT(4, alive_objects());
}

void test_the_reset_of_the_render_adapter_removes_every_object(void) {
  make_tree();
  for (unsigned id = 2; id <= 3; id++) {
    TEST_ASSERT_NULL(new_screen((uint8_t)(id + 10)));
  }
  render_reset();
  TEST_ASSERT_EQUAL_INT(0, alive_objects());
  for (unsigned id = 1; id <= 4; id++) {
    TEST_ASSERT_NULL(new_screen((uint8_t)id));
  }
}

/* ---- set and show ---------------------------------------------------------------------------------------------- */

void test_set_gives_the_engine_the_value(void) {
  make_widgets();
  const uint8_t x[] = {0x0A, 0x00};
  const uint8_t y[] = {0xFE, 0xFF};
  TEST_ASSERT_NULL(sys_screen_set(2, SYS_SCREEN_PROP_X, x, sizeof x));
  TEST_ASSERT_EQUAL_INT(1, s_set_obj);
  TEST_ASSERT_EQUAL_UINT8(SYS_SCREEN_TYPE_CONTAINER, s_set_type);
  TEST_ASSERT_EQUAL_UINT8(SYS_SCREEN_PROP_X, s_set_prop);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(x, s_set_data, sizeof x);
  TEST_ASSERT_EQUAL_UINT32(0, s_pool_need);
  TEST_ASSERT_NULL(sys_screen_set(2, SYS_SCREEN_PROP_Y, y, sizeof y));
  const uint8_t value[] = {42, 0, 0, 0};
  TEST_ASSERT_NULL(sys_screen_set(4, SYS_SCREEN_PROP_VALUE, value, sizeof value));
  TEST_ASSERT_EQUAL_INT(3, s_set_obj);
  TEST_ASSERT_EQUAL_UINT8(SYS_SCREEN_TYPE_BAR, s_set_type);
  TEST_ASSERT_NULL(sys_screen_set(3, SYS_SCREEN_PROP_WIDTH, x, sizeof x));
  TEST_ASSERT_NULL(sys_screen_set(3, SYS_SCREEN_PROP_HEIGHT, x, sizeof x));
  TEST_ASSERT_EQUAL_INT(5, s_set_n);
}

void test_a_text_up_to_text_max_and_the_pool_asked_for_its_copy(void) {
  make_widgets();
  TEST_ASSERT_NULL(sys_screen_set(3, SYS_SCREEN_PROP_TEXT, "21.5 C", 6));
  TEST_ASSERT_EQUAL_UINT32(6, s_set_len);
  TEST_ASSERT_EQUAL_MEMORY("21.5 C", s_set_data, 6);
  TEST_ASSERT_EQUAL_UINT32(7, s_pool_need);
  TEST_ASSERT_NULL(sys_screen_set(3, SYS_SCREEN_PROP_TEXT, NULL, 0));
  static uint8_t text[CONFIG_SYS_SCREEN_TEXT_MAX + 1];
  memset(text, 'x', sizeof text);
  TEST_ASSERT_NULL(sys_screen_set(3, SYS_SCREEN_PROP_TEXT, text, CONFIG_SYS_SCREEN_TEXT_MAX));
  err_h e = sys_screen_set(3, SYS_SCREEN_PROP_TEXT, text, sizeof text);
  TEST_ASSERT_EQUAL_HEX32(ERR_SCREEN_PROP_LEN, err_tag(e));
  TEST_ASSERT_EQUAL_UINT16(CONFIG_SYS_SCREEN_TEXT_MAX + 1, ERR_DATA(e, ERR_SCREEN_PROP_LEN)->len);
  TEST_ASSERT_EQUAL_UINT16(CONFIG_SYS_SCREEN_TEXT_MAX, ERR_DATA(e, ERR_SCREEN_PROP_LEN)->need);
  err_free(e);
  TEST_ASSERT_EQUAL_INT(3, s_set_n);
}

void test_a_fixed_value_takes_its_size_exactly(void) {
  make_widgets();
  const uint8_t five[5] = {0};
  const uint32_t lens[] = {0, 3, 5};
  for (unsigned i = 0; i < ARRAY_LEN(lens); i++) {
    err_h e = sys_screen_set(4, SYS_SCREEN_PROP_VALUE, five, lens[i]);
    TEST_ASSERT_EQUAL_HEX32(ERR_SCREEN_PROP_LEN, err_tag(e));
    TEST_ASSERT_EQUAL_UINT16(lens[i], ERR_DATA(e, ERR_SCREEN_PROP_LEN)->len);
    TEST_ASSERT_EQUAL_UINT16(4, ERR_DATA(e, ERR_SCREEN_PROP_LEN)->need);
    err_free(e);
  }
  TEST_ASSERT_EQUAL_INT(0, s_set_n);
}

void test_only_a_property_of_the_widgets_type(void) {
  make_widgets();
  const uint8_t four[4] = {0};
  const struct {
    uint8_t id;
    sys_screen_prop_e prop;
  } bad[] = {
      {2, SYS_SCREEN_PROP_TEXT},
      {3, SYS_SCREEN_PROP_VALUE},
      {4, SYS_SCREEN_PROP_TEXT},
      {1, SYS_SCREEN_PROP_X},
      {1, SYS_SCREEN_PROP_WIDTH},
      {3, 0},
      {3, SYS_SCREEN_PROP_LAST + 1},
  };
  for (unsigned i = 0; i < ARRAY_LEN(bad); i++) {
    err_h e = sys_screen_set(bad[i].id, bad[i].prop, four, sizeof four);
    TEST_ASSERT_EQUAL_HEX32(ERR_SCREEN_PROP_UNKNOWN, err_tag(e));
    TEST_ASSERT_EQUAL_UINT8(bad[i].prop, ERR_DATA(e, ERR_SCREEN_PROP_UNKNOWN)->prop);
    err_free(e);
  }
  TEST_ASSERT_EQUAL_INT(0, s_set_n);
}

void test_colours_and_the_font_on_the_types_that_have_them(void) {
  make_widgets();
  const uint8_t red[] = {0x00, 0x00, 0xFF, 0x00};
  const uint8_t font = SYS_SCREEN_FONT_24;
  const struct {
    uint8_t id;
    sys_screen_prop_e prop;
  } good[] = {
      {1, SYS_SCREEN_PROP_BG_COLOR},
      {1, SYS_SCREEN_PROP_TEXT_COLOR},
      {2, SYS_SCREEN_PROP_BORDER_COLOR},
      {3, SYS_SCREEN_PROP_TEXT_COLOR},
      {3, SYS_SCREEN_PROP_BG_COLOR},
      {4, SYS_SCREEN_PROP_INDICATOR_COLOR},
      {4, SYS_SCREEN_PROP_BG_COLOR},
  };
  for (unsigned i = 0; i < ARRAY_LEN(good); i++) {
    TEST_ASSERT_NULL(sys_screen_set(good[i].id, good[i].prop, red, sizeof red));
    TEST_ASSERT_EQUAL_UINT8(good[i].prop, s_set_prop);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(red, s_set_data, sizeof red);
  }
  TEST_ASSERT_NULL(sys_screen_set(2, SYS_SCREEN_PROP_FONT, &font, 1));
  TEST_ASSERT_EQUAL_UINT8(SYS_SCREEN_FONT_24, s_set_data[0]);
  const struct {
    uint8_t id;
    sys_screen_prop_e prop;
  } bad[] = {
      {3, SYS_SCREEN_PROP_BORDER_COLOR},
      {2, SYS_SCREEN_PROP_INDICATOR_COLOR},
      {4, SYS_SCREEN_PROP_TEXT_COLOR},
      {4, SYS_SCREEN_PROP_FONT},
  };
  for (unsigned i = 0; i < ARRAY_LEN(bad); i++) {
    const uint32_t sz = bad[i].prop == SYS_SCREEN_PROP_FONT ? 1u : sizeof red;
    TEST_ASSERT_ERR_IS(ERR_SCREEN_PROP_UNKNOWN, sys_screen_set(bad[i].id, bad[i].prop, red, sz));
  }
  TEST_ASSERT_EQUAL_INT(ARRAY_LEN(good) + 1, s_set_n);
}

void test_every_widget_is_shown_or_hidden_but_not_a_screen(void) {
  make_widgets();
  const uint8_t off = 0, on = 1, two = 2;
  for (uint8_t id = 2; id <= 4; id++) {
    TEST_ASSERT_NULL(sys_screen_set(id, SYS_SCREEN_PROP_VISIBLE, &off, 1));
    TEST_ASSERT_EQUAL_UINT8(SYS_SCREEN_PROP_VISIBLE, s_set_prop);
    TEST_ASSERT_EQUAL_UINT8(0, s_set_data[0]);
    TEST_ASSERT_NULL(sys_screen_set(id, SYS_SCREEN_PROP_VISIBLE, &on, 1));
  }
  TEST_ASSERT_ERR_IS(ERR_SCREEN_PROP_UNKNOWN, sys_screen_set(1, SYS_SCREEN_PROP_VISIBLE, &off, 1));
  TEST_ASSERT_ERR_IS(ERR_SCREEN_PROP_VALUE, sys_screen_set(2, SYS_SCREEN_PROP_VISIBLE, &two, 1));
  TEST_ASSERT_ERR_IS(ERR_SCREEN_PROP_LEN, sys_screen_set(2, SYS_SCREEN_PROP_VISIBLE, NULL, 0));
  TEST_ASSERT_EQUAL_INT(6, s_set_n);
}

void test_the_arc_and_the_led_take_a_value_the_chart_a_sample_all_a_colour(void) {
  make_gauges();
  TEST_ASSERT_EQUAL_UINT8(SYS_SCREEN_TYPE_CHART, s_objs[3].type);
  const uint8_t value[] = {0xF6, 0xFF, 0xFF, 0xFF};
  const uint8_t red[] = {0x00, 0x00, 0xFF, 0x00};
  for (uint8_t id = 2; id <= 4; id++) {
    TEST_ASSERT_NULL(sys_screen_set(id, id == 4 ? SYS_SCREEN_PROP_SAMPLE : SYS_SCREEN_PROP_VALUE, value, sizeof value));
    TEST_ASSERT_EQUAL_HEX8_ARRAY(value, s_set_data, sizeof value);
    TEST_ASSERT_NULL(sys_screen_set(id, SYS_SCREEN_PROP_INDICATOR_COLOR, red, sizeof red));
    TEST_ASSERT_NULL(sys_screen_set(id, SYS_SCREEN_PROP_INDICATOR_COLOR, NULL, 0));
  }
  TEST_ASSERT_NULL(sys_screen_set(2, SYS_SCREEN_PROP_BG_COLOR, red, sizeof red));
  TEST_ASSERT_NULL(sys_screen_set(4, SYS_SCREEN_PROP_BG_COLOR, red, sizeof red));
  TEST_ASSERT_NULL(sys_screen_set(4, SYS_SCREEN_PROP_BORDER_COLOR, red, sizeof red));
  TEST_ASSERT_EQUAL_INT(12, s_set_n);
  const struct {
    uint8_t id;
    sys_screen_prop_e prop;
  } bad[] = {
      {3, SYS_SCREEN_PROP_BG_COLOR},
      {2, SYS_SCREEN_PROP_BORDER_COLOR},
      {4, SYS_SCREEN_PROP_TEXT_COLOR},
      {4, SYS_SCREEN_PROP_VALUE},
      {2, SYS_SCREEN_PROP_SAMPLE},
  };
  for (unsigned i = 0; i < ARRAY_LEN(bad); i++) {
    TEST_ASSERT_ERR_IS(ERR_SCREEN_PROP_UNKNOWN, sys_screen_set(bad[i].id, bad[i].prop, red, sizeof red));
  }
  TEST_ASSERT_EQUAL_INT(12, s_set_n);
}

void test_a_range_is_two_i32_of_a_bar_an_arc_and_a_chart(void) {
  make_widgets();
  TEST_ASSERT_NULL(sys_screen_add(5, SYS_SCREEN_TYPE_ARC, 1));
  TEST_ASSERT_NULL(sys_screen_add(6, SYS_SCREEN_TYPE_CHART, 1));
  TEST_ASSERT_NULL(sys_screen_add(7, SYS_SCREEN_TYPE_LED, 1));
  const uint8_t range[] = {0xEC, 0xFF, 0xFF, 0xFF, 0x2C, 0x01, 0x00, 0x00};
  const uint8_t ids[] = {4, 5, 6};
  for (unsigned i = 0; i < ARRAY_LEN(ids); i++) {
    TEST_ASSERT_NULL(sys_screen_set(ids[i], SYS_SCREEN_PROP_RANGE, range, sizeof range));
    TEST_ASSERT_EQUAL_UINT32(sizeof range, s_set_len);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(range, s_set_data, sizeof range);
    TEST_ASSERT_EQUAL_UINT32(0, s_pool_need);
  }
  TEST_ASSERT_ERR_IS(ERR_SCREEN_PROP_UNKNOWN, sys_screen_set(7, SYS_SCREEN_PROP_RANGE, range, sizeof range));
  err_h e = sys_screen_set(4, SYS_SCREEN_PROP_RANGE, range, 4);
  TEST_ASSERT_EQUAL_HEX32(ERR_SCREEN_PROP_LEN, err_tag(e));
  TEST_ASSERT_EQUAL_UINT16(8, ERR_DATA(e, ERR_SCREEN_PROP_LEN)->need);
  err_free(e);
  TEST_ASSERT_ERR_IS(ERR_SCREEN_PROP_LEN, sys_screen_set(4, SYS_SCREEN_PROP_RANGE, NULL, 0));
  TEST_ASSERT_EQUAL_INT(3, s_set_n);
}

void test_a_charts_points_ask_the_pool_for_theirs(void) {
  make_gauges();
  const uint8_t points[] = {0x2C, 0x01};
  TEST_ASSERT_NULL(sys_screen_set(4, SYS_SCREEN_PROP_POINTS, points, sizeof points));
  TEST_ASSERT_EQUAL_UINT32(300u * 16u, s_pool_need);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(points, s_set_data, sizeof points);
  s_pool_full = true;
  TEST_ASSERT_ERR_IS(ERR_RENDER_POOL_BELOW_RESERVE, sys_screen_set(4, SYS_SCREEN_PROP_POINTS, points, sizeof points));
  s_pool_full = false;
  TEST_ASSERT_ERR_IS(ERR_SCREEN_PROP_UNKNOWN, sys_screen_set(2, SYS_SCREEN_PROP_POINTS, points, sizeof points));
  TEST_ASSERT_EQUAL_INT(1, s_set_n);
}

void test_a_chart_has_a_time_a_fitting_scale_and_axes(void) {
  make_gauges();
  const uint8_t minute[] = {60, 0}, on = 1, two = 2;
  TEST_ASSERT_NULL(sys_screen_set(4, SYS_SCREEN_PROP_SPAN, minute, sizeof minute));
  TEST_ASSERT_NULL(sys_screen_set(4, SYS_SCREEN_PROP_FIT, &on, 1));
  TEST_ASSERT_NULL(sys_screen_set(4, SYS_SCREEN_PROP_AXES, &on, 1));
  TEST_ASSERT_ERR_IS(ERR_SCREEN_PROP_VALUE, sys_screen_set(4, SYS_SCREEN_PROP_FIT, &two, 1));
  TEST_ASSERT_ERR_IS(ERR_SCREEN_PROP_VALUE, sys_screen_set(4, SYS_SCREEN_PROP_AXES, &two, 1));
  TEST_ASSERT_ERR_IS(ERR_SCREEN_PROP_UNKNOWN, sys_screen_set(2, SYS_SCREEN_PROP_SPAN, minute, sizeof minute));
  TEST_ASSERT_EQUAL_INT(3, s_set_n);
}

void test_a_chart_has_a_second_line(void) {
  make_gauges();
  const uint8_t sample[] = {0, 0, 0x70, 0x42}, red[] = {0x00, 0x00, 0xFF, 0x00}, on = 1, two = 2;
  TEST_ASSERT_TRUE(sys_screen_prop_is_float(SYS_SCREEN_PROP_SAMPLE_2));
  TEST_ASSERT_NULL(sys_screen_set(4, SYS_SCREEN_PROP_SAMPLE_2, sample, sizeof sample));
  TEST_ASSERT_NULL(sys_screen_set(4, SYS_SCREEN_PROP_INDICATOR_COLOR_2, red, sizeof red));
  TEST_ASSERT_NULL(sys_screen_set(4, SYS_SCREEN_PROP_INDICATOR_COLOR_2, NULL, 0));
  TEST_ASSERT_NULL(sys_screen_set(4, SYS_SCREEN_PROP_ONE_SCALE, &on, 1));
  TEST_ASSERT_ERR_IS(ERR_SCREEN_PROP_VALUE, sys_screen_set(4, SYS_SCREEN_PROP_ONE_SCALE, &two, 1));
  TEST_ASSERT_ERR_IS(ERR_SCREEN_PROP_UNKNOWN, sys_screen_set(2, SYS_SCREEN_PROP_SAMPLE_2, sample, sizeof sample));
  TEST_ASSERT_EQUAL_INT(4, s_set_n);
}

void test_a_containers_corners_and_border(void) {
  make_widgets();
  const uint8_t round[] = {0xFF, 0x7F};
  TEST_ASSERT_NULL(sys_screen_set(2, SYS_SCREEN_PROP_RADIUS, round, sizeof round));
  TEST_ASSERT_EQUAL_HEX8_ARRAY(round, s_set_data, sizeof round);
  const uint8_t width[] = {0x03, 0x00};
  TEST_ASSERT_NULL(sys_screen_set(2, SYS_SCREEN_PROP_BORDER_WIDTH, width, sizeof width));
  TEST_ASSERT_NULL(sys_screen_set(2, SYS_SCREEN_PROP_RADIUS, NULL, 0));
  const uint8_t negative[] = {0xFF, 0xFF};
  TEST_ASSERT_ERR_IS(ERR_SCREEN_PROP_VALUE, sys_screen_set(2, SYS_SCREEN_PROP_BORDER_WIDTH, negative, sizeof negative));
  TEST_ASSERT_ERR_IS(ERR_SCREEN_PROP_UNKNOWN, sys_screen_set(3, SYS_SCREEN_PROP_RADIUS, round, sizeof round));
  TEST_ASSERT_EQUAL_INT(3, s_set_n);
}

void test_a_number_past_its_max_is_refused(void) {
  make_widgets();
  const uint8_t white[] = {0xFF, 0xFF, 0xFF, 0x00};
  TEST_ASSERT_NULL(sys_screen_set(3, SYS_SCREEN_PROP_TEXT_COLOR, white, sizeof white));
  const uint8_t past[] = {0x00, 0x00, 0x00, 0x01};
  err_h e = sys_screen_set(3, SYS_SCREEN_PROP_TEXT_COLOR, past, sizeof past);
  TEST_ASSERT_EQUAL_HEX32(ERR_SCREEN_PROP_VALUE, err_tag(e));
  TEST_ASSERT_EQUAL_HEX32(0x01000000u, ERR_DATA(e, ERR_SCREEN_PROP_VALUE)->value);
  TEST_ASSERT_EQUAL_HEX32(0xFFFFFFu, ERR_DATA(e, ERR_SCREEN_PROP_VALUE)->max);
  err_free(e);
  const uint8_t first = SYS_SCREEN_FONT_12;
  TEST_ASSERT_NULL(sys_screen_set(3, SYS_SCREEN_PROP_FONT, &first, 1));
  const uint8_t font = SYS_SCREEN_FONT_LAST + 1;
  e = sys_screen_set(3, SYS_SCREEN_PROP_FONT, &font, 1);
  TEST_ASSERT_EQUAL_HEX32(ERR_SCREEN_PROP_VALUE, err_tag(e));
  TEST_ASSERT_EQUAL_UINT32(SYS_SCREEN_FONT_LAST, ERR_DATA(e, ERR_SCREEN_PROP_VALUE)->max);
  err_free(e);
  TEST_ASSERT_EQUAL_INT(2, s_set_n);
}

void test_set_of_no_widget_or_without_data(void) {
  make_widgets();
  TEST_ASSERT_ERR_IS(ERR_SCREEN_NO_OBJECT, sys_screen_set(9, SYS_SCREEN_PROP_TEXT, "a", 1));
  TEST_ASSERT_ERR_IS(ERR_SCREEN_ID_OUT_OF_RANGE, sys_screen_set(0, SYS_SCREEN_PROP_TEXT, "a", 1));
  TEST_ASSERT_ERR_IS(ERR_NULL_PTR, sys_screen_set(3, SYS_SCREEN_PROP_TEXT, NULL, 1));
  s_pool_full = true;
  TEST_ASSERT_ERR_IS(ERR_RENDER_POOL_BELOW_RESERVE, sys_screen_set(3, SYS_SCREEN_PROP_TEXT, "a", 1));
  TEST_ASSERT_EQUAL_INT(0, s_set_n);
}

void test_resettable_properties_accept_zero_bytes(void) {
  make_widgets();
  const struct {
    uint8_t id;
    sys_screen_prop_e prop;
  } resettable[] = {
      {2, SYS_SCREEN_PROP_WIDTH},
      {2, SYS_SCREEN_PROP_HEIGHT},
      {1, SYS_SCREEN_PROP_TEXT_COLOR},
      {1, SYS_SCREEN_PROP_BG_COLOR},
      {2, SYS_SCREEN_PROP_BORDER_COLOR},
      {4, SYS_SCREEN_PROP_INDICATOR_COLOR},
      {3, SYS_SCREEN_PROP_FONT},
  };
  for (unsigned i = 0; i < ARRAY_LEN(resettable); i++) {
    s_pool_need = 99u;
    TEST_ASSERT_NULL(sys_screen_set(resettable[i].id, resettable[i].prop, NULL, 0));
    TEST_ASSERT_EQUAL_UINT8(resettable[i].prop, s_set_prop);
    TEST_ASSERT_EQUAL_UINT32(0, s_set_len);
    TEST_ASSERT_EQUAL_UINT32(0, s_pool_need);
  }
  TEST_ASSERT_ERR_IS(ERR_SCREEN_PROP_LEN, sys_screen_set(2, SYS_SCREEN_PROP_X, NULL, 0));
  TEST_ASSERT_ERR_IS(ERR_SCREEN_PROP_LEN, sys_screen_set(2, SYS_SCREEN_PROP_Y, NULL, 0));
  TEST_ASSERT_ERR_IS(ERR_SCREEN_PROP_LEN, sys_screen_set(4, SYS_SCREEN_PROP_VALUE, NULL, 0));
  TEST_ASSERT_EQUAL_INT(ARRAY_LEN(resettable), s_set_n);
}

void test_show_loads_a_screen_only(void) {
  make_widgets();
  TEST_ASSERT_NULL(new_screen(10));
  TEST_ASSERT_NULL(sys_screen_show(10));
  TEST_ASSERT_EQUAL_INT(4, s_shown);
  err_h e = sys_screen_show(3);
  TEST_ASSERT_EQUAL_HEX32(ERR_SCREEN_NOT_A_SCREEN, err_tag(e));
  TEST_ASSERT_EQUAL_UINT8(3, ERR_DATA(e, ERR_SCREEN_NOT_A_SCREEN)->id);
  err_free(e);
  TEST_ASSERT_ERR_IS(ERR_SCREEN_NO_OBJECT, sys_screen_show(9));
  TEST_ASSERT_ERR_IS(ERR_SCREEN_ID_OUT_OF_RANGE, sys_screen_show(MAX + 1));
  TEST_ASSERT_EQUAL_INT(4, s_shown);
}

static uint8_t shown_id(void) {
  sys_screen_id_t shown = {.id = 0xFF};
  TEST_ASSERT_NULL(sys_screen_shown(&shown));
  return shown.id;
}

void test_shown_is_the_last_screen_shown_while_it_exists(void) {
  TEST_ASSERT_EQUAL_UINT8(SYS_SCREEN_ID_NONE, shown_id());
  make_widgets();
  TEST_ASSERT_NULL(new_screen(10));
  TEST_ASSERT_NULL(sys_screen_show(1));
  TEST_ASSERT_EQUAL_UINT8(1, shown_id());
  TEST_ASSERT_NULL(sys_screen_show(10));
  TEST_ASSERT_EQUAL_UINT8(10, shown_id());
  TEST_ASSERT_ERR_IS(ERR_SCREEN_NOT_A_SCREEN, sys_screen_show(3));
  TEST_ASSERT_EQUAL_UINT8(10, shown_id());
  TEST_ASSERT_NULL(sys_screen_remove(1));
  TEST_ASSERT_EQUAL_UINT8(10, shown_id());
  TEST_ASSERT_NULL(sys_screen_remove(10));
  TEST_ASSERT_EQUAL_UINT8(SYS_SCREEN_ID_NONE, shown_id());
  TEST_ASSERT_NULL(new_screen(10));
  TEST_ASSERT_NULL(sys_screen_show(10));
  render_reset();
  TEST_ASSERT_EQUAL_UINT8(SYS_SCREEN_ID_NONE, shown_id());
  TEST_ASSERT_ERR_IS(ERR_NULL_PTR, sys_screen_shown(NULL));
}
