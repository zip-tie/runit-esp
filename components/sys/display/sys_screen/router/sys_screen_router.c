/**
 * @file sys_screen_router.c
 * @brief Remote interface of sys_screen (router/sys_screen_router.h): maps SCREEN_OPERATIONS onto sys_screen_* and
 *        self-registers under MODULE_ID_SCREEN, on the render lane.
 */
#include "sys_screen_router.h"

#include "sys_render_lane.h"

ROUTER_WRITE(SCREEN, OP_ADD)
{
    return sys_screen_add(args->id, args->type, args->parent);
}

ROUTER_WRITE(SCREEN, OP_REMOVE)
{
    return sys_screen_remove(args->id);
}

ROUTER_WRITE_TAIL(SCREEN, OP_SET)
{
    return sys_screen_set(args->id, args->prop, tail, tail_len);
}

ROUTER_WRITE(SCREEN, OP_SHOW)
{
    return sys_screen_show(args->id);
}

ROUTER_GETTER(SCREEN, OP_SHOWN, sys_screen_shown)

/** @brief The ops this router serves: ROUTER_ENTRY_W write only, ROUTER_ENTRY_R read only */
static const router_op_t k_ops[] = {
    ROUTER_ENTRY_W(SCREEN, OP_ADD),
    ROUTER_ENTRY_W(SCREEN, OP_REMOVE),
    ROUTER_ENTRY_W(SCREEN, OP_SET),
    ROUTER_ENTRY_W(SCREEN, OP_SHOW),
    ROUTER_ENTRY_R(SCREEN, OP_SHOWN),
};

ROUTER_MODULE(sys_screen_router, k_ops)
ROUTER_MODULE_REGISTER(MODULE_ID_SCREEN, sys_screen_router)
ROUTER_LANE_REGISTER(MODULE_ID_SCREEN, &sys_render_lane)
