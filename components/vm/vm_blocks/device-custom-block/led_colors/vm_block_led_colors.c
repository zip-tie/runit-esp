/**
 * @file vm_block_led_colors.c
 * @brief The LED colours block (VM_BLK_LED_COLORS): draws arrays of the program on an LED strip.
 */
#include <string.h>

#include "crc.h"
#include "device_esp_led_strip_ops.h"
#include "vm_block_device.h"
#include "vm_block_led_strip.h"
#include "vm_blocks.h"

/*
 *            ----------------
 *  ->EN      |              | ->ENO
 *  ->RED     |  LED COLORS  |
 *  ->GREEN   |              |
 *  ->BLUE    |              |
 *  ->WHITE   |              |
 *  (->FIRST) |              |
 *  (->COUNT) ----------------
 *
 *  VM_BLK_LED_COLORS -- a colour for each LED, from an array for each of red, green, blue and white (numbers, 0..255).
 *  - COUNT LEDs are drawn, from FIRST on; 0: as many as the longest array has. Past the end of an array, or with none
 *    wired, its colour is 0.
 *  - The colours are sent when they, FIRST or COUNT changed, on each rising enable, at a start of the program and when
 *    another block turned the strip off: something else may have been shown meanwhile. A send that failed is tried again on the next pass.
 *  - A write marks an array as changed until the next look too, so its checksum tells whether it is another picture.
 *  - They go in parts, as many LEDs as fit CHUNK, and are seen when the last one is there.
 *  - ENO is true while the strip takes them; false with no array wired.
 *  - `idle_op` OFF turns the strip off once when the block is not enabled (0 = stay as it is).
 */

#define VM_IN_LED_COLORS_FIRST 4
#define VM_IN_LED_COLORS_COUNT 5

/** @brief The arrays: red, green, blue, white, in the order of the inputs and of led_strip_rgbw_t. */
#define CHANNELS 4u
/** @brief LEDs of one send. */
#define CHUNK    48u

/** @brief The state of a LED_COLORS block. */
typedef struct __attribute__((aligned(4))) {
  uint16_t device_id;  /**< The strip (a u8 ID; at offset 0, as in every block of a device) */
  uint16_t first;      /**< The LED of element 0 while FIRST is not wired */
  uint16_t count;      /**< How many LEDs while COUNT is not wired; 0: as many as the longest array has */
  uint16_t idle_op;    /**< What the strip is told once when the enable turns off: OFF, or 0 to leave it */
  uint32_t from;       /**< The window of the last look (vm_obj_changed_since) */
  uint32_t seen;       /**< Which arrays were there: a wire with an index may pick another one */
  uint32_t sum;        /**< The checksum of the arrays sent */
  uint16_t at;         /**< The LED they were sent to */
  uint16_t len;        /**< How many LEDs were sent */
  uint8_t sent;        /**< 1: the strip shows what was sent, and the block was enabled ever since */
  uint8_t lit;         /**< 1: something was sent since the strip was last told `idle_op` */
  uint8_t _pad[2];     /**< Padding to 28 bytes */
} vm_block_led_colors_data_t;

_Static_assert(sizeof(vm_block_led_colors_data_t) == 28, "vm_block_led_colors_data_t must be 28 bytes");
_Static_assert(offsetof(vm_block_led_colors_data_t, device_id) == 0, "the app writes the device there");

/** @brief The arrays of a pass: NULL where none is wired. */
typedef struct {
  vm_obj_h array[CHANNELS];
  uint32_t count;  // LEDs: the items of the longest
  uint32_t seen;   // tells these arrays from others
  bool changed;    // written since the last look
} led_colors_t;

/** @brief Finds the wired arrays. @return NULL, or the error of a wire that names no array of numbers. */
static VM_HOT err_h arrays_get(vm_block_h b, uint32_t from, led_colors_t* a) {
  for (uint8_t i = 0; i < CHANNELS; i++) {
    a->seen *= 31u;
    const vm_accessor_t* in = vm_block_optional_in(b, i);
    if (in == NULL) {
      continue;
    }
    vm_obj_h o;
    ERR_TRY(vm_obj_get_obj(&o, in));
    const vm_obj_t_e type = o->head.d.obj_t;
    if (!vm_type_is_scalar(type) || type == VM_OBJ_STR) {
      return vm_obj_not_scalar_err(vm_obj_get_id(o), type, in->id);
    }
    const uint32_t items = vm_obj_get_items_cnt(o);
    a->array[i] = o;
    a->count = items > a->count ? items : a->count;
    a->seen += (uint32_t)(uintptr_t)o;
    a->changed = a->changed || vm_obj_changed_since(o, from);
  }
  return NULL;
}

/** @brief The checksum of the arrays, each with its place and length. */
static VM_HOT uint32_t arrays_sum(const led_colors_t* a) {
  uint32_t sum = 0;
  for (uint8_t i = 0; i < CHANNELS; i++) {
    const vm_obj_h o = a->array[i];
    const uint16_t size = o != NULL ? o->head.payload_size : 0u;
    sum = crc32_ieee(sum, &size, sizeof size);
    if (size != 0u) {
      sum = crc32_ieee(sum, o->payload, size);
    }
  }
  return sum;
}

/** @brief Item `i` of an array as a byte, held to 0..255; 0 past its end or with no array. */
static VM_HOT uint8_t item_get(vm_obj_h o, uint32_t i) {
  const uint8_t* at = o != NULL ? vm_obj_get_elem_ptr(o, i) : NULL;
  uint8_t v = 0;
  if (at != NULL) {
    VM_INTERNAL_LOAD_SCALAR(&v, (vm_obj_t_e)o->head.d.obj_t, at);
  }
  return v;
}

/** @brief Sends `count` colours to the strip, `first` on. @return NULL, or the device's error. */
static VM_HOT err_h colors_send(uint8_t device, uint16_t first, uint32_t count, const led_colors_t* a) {
  struct __attribute__((packed)) {
    led_strip_pixels_t head;
    led_strip_rgbw_t led[CHUNK];
  } part;
  for (uint32_t done = 0; done < count;) {
    const uint32_t left = count - done;
    const uint32_t n = left < CHUNK ? left : CHUNK;
    const uint32_t at = first + done;
    part.head = (led_strip_pixels_t){.first = (uint16_t)(at < UINT16_MAX ? at : UINT16_MAX), .show = n == left};
    for (uint32_t i = 0; i < n; i++) {
      part.led[i] = (led_strip_rgbw_t){.red = item_get(a->array[0], done + i),
                                       .green = item_get(a->array[1], done + i),
                                       .blue = item_get(a->array[2], done + i),
                                       .white = item_get(a->array[3], done + i)};
    }
    ERR_TRY(sys_device_write(device, OWN_LED_STRIP_OP_PIXELS, &part, (uint32_t)(sizeof(part.head) + n * sizeof(part.led[0]))));
    done += n;
  }
  return NULL;
}

/** @brief A number from an input, or its constant, as 16 bits: one past them stays past the end of any strip. */
static VM_HOT bool place_get(vm_block_h b, uint8_t in, uint16_t constant, uint16_t* out) {
  uint32_t v = 0;
  if (!vm_block_check(b, VM_BLOCK_GET_PARAM(v, b, in, constant))) {
    return false;
  }
  *out = (uint16_t)(v < UINT16_MAX ? v : UINT16_MAX);
  return true;
}

/** @brief One pass of an enabled block. @return Whether the strip shows the arrays. */
static VM_HOT bool colors_show(vm_block_h b, vm_block_led_colors_data_t* d) {
  led_colors_t a = {0};
  uint16_t first = 0, len = 0;
  if (!vm_block_check(b, arrays_get(b, d->from, &a)) || !place_get(b, VM_IN_LED_COLORS_FIRST, d->first, &first) ||
      !place_get(b, VM_IN_LED_COLORS_COUNT, d->count, &len) || a.count == 0) {
    return false;
  }
  if (len == 0) {
    len = (uint16_t)a.count;
  }
  const bool same_place =
      d->sent && first == d->at && len == d->len && !vm_dev_idled(g_vm_led_strip_idled, (uint8_t)d->device_id);
  if (same_place && !a.changed && a.seen == d->seen) {
    return true;
  }
  d->from = g_vm_pass;
  d->seen = a.seen;
  const uint32_t sum = arrays_sum(&a);
  if (same_place && sum == d->sum) {
    return true;
  }
  d->sum = sum;
  d->at = first;
  d->len = len;
  d->lit = 1;
  return vm_block_check(b, colors_send((uint8_t)d->device_id, first, len, &a));
}

/** @brief One pass of a block that is not enabled: the strip off, once. */
static VM_HOT void colors_idle(vm_block_h b, vm_block_led_colors_data_t* d) {
  if (!d->lit || d->idle_op == 0) {
    return;
  }
  if (vm_block_check(b, sys_device_write((uint8_t)d->device_id, d->idle_op, NULL, 0))) {
    d->lit = 0;
    g_vm_led_strip_idled[d->device_id] = g_vm_pass;
  }
}

/** @brief The LED_COLORS run function. */
static VM_HOT void vm_blk_led_colors(vm_block_h b) {
  vm_block_led_colors_data_t* d = (vm_block_led_colors_data_t*)vm_block_get_custom_data(b);
  if (vm_block_first_run(b)) {
    d->sent = 0;
  }
  const bool en = vm_block_is_enabled(b);
  if (!en) {
    colors_idle(b, d);
  }
  d->sent = en && colors_show(b, d);
  vm_block_set_eno(b, d->sent);
}

/** @brief The LED_COLORS check at load: the block names a device, and what it does when not enabled is OFF or nothing. */
static bool vm_verify_led_colors(vm_block_h b) {
  vm_block_led_colors_data_t d;
  memcpy(&d, vm_block_get_custom_data(b), sizeof(d));
  return d.device_id < SYS_DEVICE_ID_NONE && (d.idle_op == 0 || d.idle_op == OWN_LED_STRIP_OP_OFF);
}

// LED colours: arrays on a strip
VM_BLOCK_TYPE_DEFINE(VM_BLK_LED_COLORS, 44, .run = vm_blk_led_colors, .check = vm_verify_led_colors, .max_in = 6,
                     .state_len = sizeof(vm_block_led_colors_data_t));
