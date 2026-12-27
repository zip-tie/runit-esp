# The interface of the simulated hardware for packages (sim_package.h). Only the firmware for QEMU has it, so a real board
# refuses the simulation of a package. WHOLE_ARCHIVE: nothing references an interface.
idf_component_register(
    SRCS "sim_package.c"
    INCLUDE_DIRS "."
    REQUIRES package sim_hw errors sys_io_contract
    WHOLE_ARCHIVE
)
