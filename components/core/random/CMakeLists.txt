# The board's RNG (random.md): board_random.h, this chip's implementation in esp/ (esp_random).
idf_component_register(
    SRCS "esp/board_random_esp.c"
    INCLUDE_DIRS "."
    PRIV_REQUIRES esp_hw_support
)
