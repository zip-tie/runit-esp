/**
 * @file sys_screen_chart.c
 * @brief A chart's points, scale and texts (sys_screen_chart.h).
 */
#include "sys_screen_chart.h"

#include <math.h>
#include <stdio.h>

/** @brief The most parts of a scale: a step is at least 1/most of the span, and the round ends add two at most */
#define PARTS_MAX 200.0f
/** @brief A value past this has no place in a scale: the difference of two would not be a float */
#define VALUE_MAX 1e30f

void sys_screen_ring_clear(sys_screen_ring_t *r)
{
    for (uint16_t i = 0u; i < r->count; i++) {
        r->at[i] = NAN;
    }
    r->head = 0u;
}

void sys_screen_ring_add(sys_screen_ring_t *r, float value)
{
    r->at[r->head] = value;
    r->head = (uint16_t)((r->head + 1u) % r->count);
}

/** @brief 1, 2, 5 or 10 times a power of ten, the smallest that is not below `rough` (> 0). */
static float round_step(float rough)
{
    const float power = powf(10.0f, floorf(log10f(rough)));
    static const float k_round[] = {1.0f, 2.0f, 5.0f};
    for (uint8_t i = 0u; i < 3u; i++) {
        if (k_round[i] * power >= rough * 0.9999f) {
            return k_round[i] * power;
        }
    }
    return 10.0f * power;
}

/** @brief The lowest and the highest point, with room between them; false when there is none. */
static bool bounds(const sys_screen_ring_t *r, uint8_t rings, float *low, float *high)
{
    *low = INFINITY;
    *high = -INFINITY;
    for (uint8_t n = 0u; n < rings; n++) {
        for (uint16_t i = 0u; i < r[n].count; i++) {
            if (fabsf(r[n].at[i]) <= VALUE_MAX) { /* false for a NAN */
                *low = fminf(*low, r[n].at[i]);
                *high = fmaxf(*high, r[n].at[i]);
            }
        }
    }
    if (*low > *high) {
        return false;
    }
    /* A float has some 7 digits: values closer than that are one value, and one value gets room around it. */
    const float least = fmaxf(fabsf(*low), fabsf(*high)) * 1e-5f;
    if (*high - *low <= least) {
        const float room = fmaxf(1.0f, least * 10.0f);
        *low -= room;
        *high += room;
    }
    return true;
}

bool sys_screen_scale_fit(const sys_screen_ring_t *r, uint8_t rings, uint8_t most, sys_screen_scale_t *out)
{
    float low, high;
    if (!bounds(r, rings, &low, &high)) {
        return false;
    }
    const float step = round_step((high - low) / (float)most);
    const float from = floorf(low / step + 1e-3f), to = ceilf(high / step - 1e-3f);
    *out = (sys_screen_scale_t){.min = from * step, .max = to * step, .parts = (uint8_t)fminf(to - from, PARTS_MAX)};
    return true;
}

bool sys_screen_scale_match(const sys_screen_ring_t *r, uint8_t parts, sys_screen_scale_t *out)
{
    float low, high;
    if (!bounds(r, 1u, &low, &high)) {
        return false;
    }
    float step = round_step((high - low) / (float)parts), from = floorf(low / step + 1e-3f);
    /* The round start may leave the highest above the last part: the next round step then holds it */
    for (uint8_t i = 0u; i < 3u && (from + (float)parts) < high / step - 1e-3f; i++) {
        step = round_step(step * 1.5f);
        from = floorf(low / step + 1e-3f);
    }
    *out = (sys_screen_scale_t){.min = from * step, .max = (from + (float)parts) * step, .parts = parts};
    return true;
}

/** @brief The decimals that tell `step` from 0 and are not all zeros: at most 5. */
static int decimals_of(float step)
{
    int n = 0;
    for (float left = fabsf(step); n < 5 && fabsf(left - roundf(left)) > 1e-3f * fmaxf(1.0f, left); left *= 10.0f) {
        n++;
    }
    return n;
}

void sys_screen_scale_text(const sys_screen_scale_t *s, uint8_t i, char out[SYS_SCREEN_CHART_TEXT])
{
    const float step = (s->max - s->min) / (float)s->parts;
    float value = s->min + step * (float)i;
    if (fabsf(value) < step * 1e-3f) {
        value = 0.0f; /* no "-0" */
    }
    if (fabsf(value) >= 1e7f) {
        snprintf(out, SYS_SCREEN_CHART_TEXT, "%.2e", (double)value);
        return;
    }
    snprintf(out, SYS_SCREEN_CHART_TEXT, "%.*f", decimals_of(step), (double)value);
}

void sys_screen_ago_text(float seconds, char out[SYS_SCREEN_CHART_TEXT])
{
    if (seconds <= 0.0f) {
        snprintf(out, SYS_SCREEN_CHART_TEXT, "now");
        return;
    }
    const float each = seconds >= 3600.0f ? 3600.0f : seconds >= 120.0f ? 60.0f : 1.0f;
    const float n = seconds / each;
    snprintf(out, SYS_SCREEN_CHART_TEXT, "-%.*f %s", fabsf(n - roundf(n)) < 0.05f ? 0 : 1, (double)n,
             each > 60.0f ? "h" : each > 1.0f ? "min" : "s");
}

uint32_t sys_screen_chart_step_ms(uint16_t span_s, uint16_t points)
{
    const uint32_t step = (uint32_t)span_s * 1000u / (points > 1u ? points - 1u : 1u);
    return step > 0u ? step : 1u;
}
