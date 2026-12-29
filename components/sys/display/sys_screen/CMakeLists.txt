# sys_screen: LVGL screens and widgets made at run time on the render adapter (SYS_SCREEN.MD), with its LVGL engine
# (lvgl_impl) and its router. LVGL and its lv_conf.h come through sys_render's CMake. WHOLE_ARCHIVE: the error tags
# and the router self-register via constructors.
idf_component_register(
    SRCS "sys_screen.c" "sys_screen_props.c" "sys_screen_chart.c" "router/sys_screen_router.c" "lvgl_impl/sys_screen_lvgl.c"
    INCLUDE_DIRS "." "errors" "router"
    REQUIRES errors cmd router utils
    PRIV_REQUIRES sys_event sys_render lvgl
    WHOLE_ARCHIVE
)
