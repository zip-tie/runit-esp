# TCP client sockets over lwIP (MODULE_ID_TCP): open with a connect timeout, send, receive with no wait.
# WHOLE_ARCHIVE: ERR_MODULE_DEFINE self-registers via a constructor/linker set.
idf_component_register(
    SRCS "sys_tcp.c"
    INCLUDE_DIRS "." "errors"
    REQUIRES errors utils
    PRIV_REQUIRES lwip
    WHOLE_ARCHIVE
)
