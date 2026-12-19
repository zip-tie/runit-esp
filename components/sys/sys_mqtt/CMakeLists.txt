# MQTT 3.1.1 codec, transport-agnostic client, the board's link (its TCP socket over Wi-Fi, the session, channels of
# topics; the driver SYS_DATA_PROVIDER_TYPE_MQTT over it is providers/provider_mqtt), and router (MODULE_ID_MQTT).
# WHOLE_ARCHIVE: ERR_MODULE_DEFINE and ROUTER_MODULE_REGISTER self-register via constructors/linker set.
idf_component_register(
    SRCS "sys_mqtt_codec.c" "sys_mqtt_topic.c" "sys_mqtt_client.c" "sys_mqtt_link.c"
         "router/sys_mqtt_router.c"
    INCLUDE_DIRS "." "errors" "router"
    REQUIRES errors utils freertos cmd router
    PRIV_REQUIRES time mem esp_ringbuf board_id sys_wifi sys_tcp
    WHOLE_ARCHIVE
)
