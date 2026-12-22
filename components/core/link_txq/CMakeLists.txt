# The transmit queue of a link (link_txq.h): urgent frames first. No link and no framing is named here, and the ring
# buffer under it is named in link_txq.c alone.
idf_component_register(
    SRCS "link_txq.c"
    INCLUDE_DIRS "."
    REQUIRES utils
    PRIV_REQUIRES esp_ringbuf freertos mem
)
