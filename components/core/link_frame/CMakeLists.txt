# The framing of a link (link_frame.h): how whole frames go over a link that carries packets or bytes. No link is named
# here, and nothing of ESP-IDF.
idf_component_register(
    SRCS "link_frame.c"
    INCLUDE_DIRS "."
    REQUIRES cmd
    PRIV_REQUIRES crc
)
