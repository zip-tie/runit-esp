# A new firmware over any link (SYS_UPDATE.MD): the steps (sys_update.c), what the chip does of them (esp/) and the commands
# (router/). WHOLE_ARCHIVE: nothing references the router.
idf_component_register(
    SRCS "sys_update.c" "esp/sys_update_esp.c" "router/sys_update_router.c"
    INCLUDE_DIRS "." "errors"
    PRIV_INCLUDE_DIRS "router"
    REQUIRES errors
    PRIV_REQUIRES cmd router utils mem time board_id app_update esp_rom log
    WHOLE_ARCHIVE
)
