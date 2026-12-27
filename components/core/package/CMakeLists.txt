# Packages (package.md): the image of one, and the interfaces they take from the firmware. package.lf gathers those of any
# archive (PACKAGE_INTERFACE_DEFINE). package_core is the core's own: its REQUIRES are what it opens to packages.
#
#   image/   an image checked, and its words with the addresses of this board
#   store/   the packages in the flash of this board: written, loaded, removed
#   esp/     the partition they are in
#   router/  the commands
#
# WHOLE_ARCHIVE: nothing references an interface or the router.
idf_component_register(
    SRCS "package.c" "package_core.c" "image/package_image.c" "store/package_store.c" "esp/package_flash_esp.c"
         "router/package_router.c"
    INCLUDE_DIRS "." "store" "errors"
    PRIV_INCLUDE_DIRS "image" "router"
    REQUIRES errors time mem random board_log crc utils
    PRIV_REQUIRES cmd router esp_partition esp_mm
    LDFRAGMENTS "package.lf"
    WHOLE_ARCHIVE
)
