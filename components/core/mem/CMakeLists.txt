# The board's memory pools (mem.md): board_mem.h, this chip's implementation in esp/ (heap_caps).
idf_component_register(
    SRCS "esp/board_mem_esp.c"
    INCLUDE_DIRS "."
    PRIV_REQUIRES heap
)
