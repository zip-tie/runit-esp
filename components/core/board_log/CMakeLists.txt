# A line in the log for drivers (board_log.md): board_log.h, ESP-IDF's log in esp/.
idf_component_register(
    SRCS "esp/board_log_esp.c"
    INCLUDE_DIRS "."
    PRIV_REQUIRES log
)
