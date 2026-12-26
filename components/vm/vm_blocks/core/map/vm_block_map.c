/**
 * @file vm_block_map.c
 * @brief The MAP block (VM_BLK_MAP): maps X from one range onto another, along a choice of curves.
 */
#include "vm_blocks.h"

/*
 *           -------------
 *  ->EN     |    MAP    | ->ENO
 *  ->X      |           | ->Y
 *           -------------
 *
 *  VM_BLK_MAP -- X from [in_min, in_max] onto [out_min, out_max] along a curve:
 *    t = (X - in_min) / (in_max - in_min),   Y = out_min + curve(t) * (out_max - out_min)
 *  The curve takes 0 to 0 and 1 to 1 (vm_map_curve_e); the pairs are each other's inverse, so a value mapped
 *  one way and back is the same. The four ends are constants of the state (floats). A range may run downwards
 *  (in_min > in_max or out_min > out_max): the map then inverts. With `clamp` t is held to [0, 1] first, so Y never
 *  leaves [out_min, out_max]; without it a linear map goes on past the ends (any other curve is always held: it is
 *  not defined, or not useful, outside [0, 1]). Not enabled: Y keeps its value, ENO off.
 */

/** @brief The inputs of the MAP block. */
typedef enum vm_in_map_e {
  VM_IN_MAP_X = 0,
} vm_in_map_e;

/** @brief The outputs of the MAP block. */
typedef enum vm_out_map_e {
  VM_OUT_MAP_Y = 0,
} vm_out_map_e;

/** @brief The shape of the map: t in [0, 1] -> [0, 1]. A program holds the number: never renumber. */
typedef enum vm_map_curve_e {
  VM_MAP_LINEAR = 0,  /**< t */
  VM_MAP_LOG = 1,  /**< log10(1 + 9t): rises fast, then flattens (a volume knob, a sensor that saturates) */
  VM_MAP_EXP = 2,  /**< (10^t - 1) / 9: starts slow, then rises fast (the inverse of LOG) */
  VM_MAP_SQUARE = 3,  /**< t^2: gentle start, fine control at low values (a throttle) */
  VM_MAP_SQRT = 4,  /**< sqrt(t): steep start (the inverse of SQUARE) */
  VM_MAP_SMOOTH = 5,  /**< 3t^2 - 2t^3: eases in and out (an S-curve) */
  VM_MAP_CURVE_CNT
} vm_map_curve_e;

/** @brief The state of a MAP block: the ends of both ranges, the clamp flag and the curve. */
typedef struct __attribute__((aligned(4))) {
  float in_min;  /**< The value of X that maps to out_min */
  float in_max;  /**< The value of X that maps to out_max (not equal to in_min) */
  float out_min;  /**< Y at in_min */
  float out_max;  /**< Y at in_max */
  uint8_t clamp;  /**< 1: X is held to [in_min, in_max], so Y stays in [out_min, out_max] */
  uint8_t curve;  /**< vm_map_curve_e */
  uint8_t _pad[2];  /**< Padding to 20 bytes */
} vm_block_map_data_t;

_Static_assert(sizeof(vm_block_map_data_t) == 20, "vm_block_map_data_t must be 20 bytes");
_Static_assert(offsetof(vm_block_map_data_t, clamp) == 16, "clamp must be at offset 16");
_Static_assert(offsetof(vm_block_map_data_t, curve) == 17, "curve must be at offset 17");

#include <math.h>
#include <string.h>

/**
 * @brief Load-time check: the ranges are finite and not empty, the clamp is 0 or 1, and the curve is a known one.
 * @param[in] b The block
 * @return true when the state is valid
 */
static bool vm_verify_map(vm_block_h b) {
  vm_block_map_data_t d;
  memcpy(&d, vm_block_get_custom_data(b), sizeof(d));
  return isfinite(d.in_min) && isfinite(d.in_max) && isfinite(d.out_min) && isfinite(d.out_max) &&
         d.in_min != d.in_max && d.clamp <= 1 && d.curve < VM_MAP_CURVE_CNT;
}

/**
 * @brief The curve applied to t in [0, 1]; the caller holds t there for every curve but LINEAR.
 * @param[in] curve The curve, vm_map_curve_e
 * @param[in] t     The position in the range, in [0, 1]
 * @return The curved position, in [0, 1]
 */
static float vm_map_curve(uint8_t curve, float t) {
  switch (curve) {
    case VM_MAP_LOG:
      return log10f(1.0f + 9.0f * t);
    case VM_MAP_EXP:
      return (powf(10.0f, t) - 1.0f) / 9.0f;
    case VM_MAP_SQUARE:
      return t * t;
    case VM_MAP_SQRT:
      return sqrtf(t);
    case VM_MAP_SMOOTH:
      return t * t * (3.0f - 2.0f * t);
    default:
      return t;
  }
}

/**
 * @brief Y for X, with the state's range ends and curve (the state is checked at load).
 * @param[in] d The block's state
 * @param[in] x The input value X
 * @return The mapped value Y
 */
static float vm_map_value(const vm_block_map_data_t* d, float x) {
  float t = (x - d->in_min) / (d->in_max - d->in_min);
  if (d->clamp || d->curve != VM_MAP_LINEAR) {
    t = t < 0.0f ? 0.0f : t > 1.0f ? 1.0f : t;
  }
  return d->out_min + vm_map_curve(d->curve, t) * (d->out_max - d->out_min);
}

/**
 * @brief The MAP run function: on each enabled pass maps X to Y and writes Y. ENO is on when the write completed.
 * @param[in] b The block
 */
static VM_HOT void vm_blk_map(vm_block_h b) {
  IF_BLOCK_ENABLED(b) {
    vm_block_map_data_t d;
    memcpy(&d, vm_block_get_custom_data(b), sizeof(d));
    float x = 0;
    if (vm_block_check(b, VM_OBJ_SCALAR_GET(x, vm_block_get_inputs(b)[VM_IN_MAP_X]))) {
      const float y = vm_map_value(&d, x);
      BLOCK_CALL(VM_OBJ_SET_SCALAR(y, vm_block_get_outputs(b)[VM_OUT_MAP_Y]), b);
    }
    vm_block_set_eno(b, !vm_block_failed(b));
    return;
  }
  vm_block_set_eno(b, false);
}

// Map
VM_BLOCK_TYPE_DEFINE(VM_BLK_MAP, 16, .run = vm_blk_map, .check = vm_verify_map, .max_in = 1, .min_q = 1, .max_q = 1,
                     .required_in = 0x1u, .state_len = sizeof(vm_block_map_data_t));
