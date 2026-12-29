/**
 * @file sys_screen_chart.h
 * @brief A chart's numbers, with no engine: the points it keeps, the scale that holds them, and the texts at its axes. The engine
 *        (lvgl_impl) draws what these say. Private to sys_screen.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

/** @brief The points a chart has until POINTS is set */
#define SYS_SCREEN_CHART_POINTS 10u

/** @brief Room for a text at an axis, with its NUL */
#define SYS_SCREEN_CHART_TEXT 16u

/** @brief The last points, the oldest at `head`: a ring in the caller's memory. A place with no point yet is NAN. */
typedef struct {
    float *at;
    uint16_t count; /**< The ring's places, at least 1 */
    uint16_t head;  /**< Where the next point goes */
} sys_screen_ring_t;

/** @brief A scale: from `min` to `max` in `parts` parts of one height, a line and its value at the end of each */
typedef struct {
    float min;
    float max;
    uint8_t parts;
} sys_screen_scale_t;

/** @brief Forgets every point. */
void sys_screen_ring_clear(sys_screen_ring_t *r);

/** @brief Adds a point; the oldest goes. */
void sys_screen_ring_add(sys_screen_ring_t *r, float value);

/**
 * @brief The scale that holds every point, its ends and parts round numbers (1, 2 or 5 times a power of ten apart).
 * @param[in]  r    The points, of each line a ring
 * @param[in]  rings How many rings
 * @param[in]  most About how many parts there is room for, at least 1; the round ends may add one or two
 * @param[out] out  The scale; not written without a point
 * @return false when there is no point
 */
bool sys_screen_scale_fit(const sys_screen_ring_t *r, uint8_t rings, uint8_t most, sys_screen_scale_t *out);

/**
 * @brief As sys_screen_scale_fit for one ring, in exactly `parts` parts: a second scale on the lines of the first.
 * @param[in]  r     The points
 * @param[in]  parts The parts, at least 1
 * @param[out] out   The scale; not written without a point
 * @return false when there is no point
 */
bool sys_screen_scale_match(const sys_screen_ring_t *r, uint8_t parts, sys_screen_scale_t *out);

/** @brief Part `i` of a scale as a text, with the decimals its parts need. */
void sys_screen_scale_text(const sys_screen_scale_t *s, uint8_t i, char out[SYS_SCREEN_CHART_TEXT]);

/** @brief A moment `seconds` ago as a text: "-30 s", "-2.5 min", "-1 h"; 0 is "now". */
void sys_screen_ago_text(float seconds, char out[SYS_SCREEN_CHART_TEXT]);

/** @brief The time between two points of a chart that shows `span_s` seconds, in ms, at least 1. */
uint32_t sys_screen_chart_step_ms(uint16_t span_s, uint16_t points);
