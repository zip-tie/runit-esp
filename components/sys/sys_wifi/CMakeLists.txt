# The board's Wi-Fi station (ESP-IDF esp_wifi + esp_netif) and its router (MODULE_ID_WIFI).
# WHOLE_ARCHIVE: ERR_MODULE_DEFINE and ROUTER_MODULE_REGISTER self-register via constructors/linker set.
idf_component_register(
    SRCS "sys_wifi.c" "router/sys_wifi_router.c"
    INCLUDE_DIRS "." "errors" "router"
    REQUIRES errors utils freertos cmd router
    PRIV_REQUIRES esp_wifi esp_netif esp_event timer mem
    WHOLE_ARCHIVE
)
