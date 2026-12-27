# Packages (package.md): the image of one, and the interfaces they take from the firmware. package.lf gathers those of any
# archive (PACKAGE_INTERFACE_DEFINE). package_core is the core's own: its REQUIRES are what it opens. WHOLE_ARCHIVE:
# nothing references an interface.
idf_component_register(
    SRCS "package.c" "package_core.c"
    INCLUDE_DIRS "."
    REQUIRES errors time mem random utils
    LDFRAGMENTS "package.lf"
    WHOLE_ARCHIVE
)
