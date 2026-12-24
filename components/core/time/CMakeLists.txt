# The header is board_time.h, not time.h: this folder is on every dependent's include path and would shadow libc's <time.h>.
# board_deadline.h needs freertos and utils from who includes it: public here, the chip drivers would get them too.
idf_component_register(
    SRCS "board_time.c"
    INCLUDE_DIRS "."
    PRIV_REQUIRES esp_timer esp_rom freertos
)
