/**
 * @file sys_render_lane.h
 * @brief The render lane: the commands of the modules that call the engine run on the render task, between its rounds
 *        (router_queue.h, "Lanes"). There the render lock is free, so they never wait for a round with the router's turn
 *        held.
 * @usage ROUTER_LANE_REGISTER(MODULE_ID_SCREEN, &sys_render_lane)
 */
#pragma once

#include "router_queue.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief The lane of the render adapter and of the modules above it whose commands take the render lock. */
extern const router_lane_t sys_render_lane;

#ifdef __cplusplus
}
#endif
