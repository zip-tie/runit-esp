cmake_minimum_required(VERSION 3.16)
# The firmware for Espressif's QEMU (README.md): the board's own components and configuration, with what the emulator
# lacks replaced by components/qemu_board. Built by tools/idf.sh -q and tools/idf.ps1 -Qemu into build_qemu_<target>/.
set(_esp "${CMAKE_CURRENT_LIST_DIR}/../..")
get_filename_component(_esp "${_esp}" ABSOLUTE)

# The board's sdkconfig, then sdkconfig.qemu over it. The build's own copy is made anew when either one changes, so the
# emulated firmware never keeps an option that the board's no longer has.
set(SDKCONFIG "${CMAKE_BINARY_DIR}/sdkconfig")
set(SDKCONFIG_DEFAULTS "${_esp}/config/sdkconfig.${IDF_TARGET}" "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.qemu"
    "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.qemu.${IDF_TARGET}")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${SDKCONFIG_DEFAULTS})
set(_sum "")
foreach(_f ${SDKCONFIG_DEFAULTS})
    file(SHA256 "${_f}" _one)
    string(APPEND _sum "${_one}")
endforeach()
set(_stamp "${CMAKE_BINARY_DIR}/sdkconfig.from")
set(_was "")
if(EXISTS "${_stamp}")
    file(READ "${_stamp}" _was)
endif()
if(NOT "${_was}" STREQUAL "${_sum}")
    file(REMOVE "${SDKCONFIG}")
    file(WRITE "${_stamp}" "${_sum}")
endif()

include("${_esp}/runit.cmake")
project(runIT)

# What a program needs to start the simulated board (twin.py): made anew by every build.
idf_build_get_property(_python PYTHON)
add_custom_target(twin ALL COMMAND ${_python} "${CMAKE_CURRENT_LIST_DIR}/twin.py" "${CMAKE_BINARY_DIR}" VERBATIM)
