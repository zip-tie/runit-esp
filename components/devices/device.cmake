# Common registration for every driver under components/devices/{soc,chips,virtual}/.
# Every driver is linked WHOLE_ARCHIVE (its type an entry of a linker set via SYS_DEVICE_TYPE_DEFINE), has no public
# REQUIRES, never depends on another driver (device_*), and only drivers under devices/soc/ may require ESP-IDF
# peripheral drivers. Its one public header is <component>_ops.h (INCLUDE_DIRS "."), when other C runs its own ops (a VM block, a test):
# the table of those ops, the packed structs they carry and the limits of their values, nothing else.
macro(runit_device)
    cmake_parse_arguments(_RD "" "" "SRCS;INCLUDE_DIRS;PRIV_REQUIRES" ${ARGN})

    if(_RD_UNPARSED_ARGUMENTS)
        message(FATAL_ERROR "${COMPONENT_NAME}: unsupported arguments in runit_device(): ${_RD_UNPARSED_ARGUMENTS}")
    endif()
    if(NOT _RD_SRCS)
        message(FATAL_ERROR "${COMPONENT_NAME}: runit_device() requires SRCS")
    endif()

    string(REGEX REPLACE "/+$" "" _rd_dir "${COMPONENT_DIR}")
    get_filename_component(_rd_parent "${_rd_dir}" DIRECTORY)
    get_filename_component(_rd_tier "${_rd_parent}" NAME)
    if(NOT _rd_tier MATCHES "^(soc|chips|virtual)$")
        message(FATAL_ERROR "${COMPONENT_NAME}: drivers must live under devices/{soc,chips,virtual}/, got '${_rd_tier}'")
    endif()

    if(_RD_INCLUDE_DIRS)
        file(GLOB _rd_headers RELATIVE "${_rd_dir}" "${_rd_dir}/*.h")
        if(NOT "${_RD_INCLUDE_DIRS}" STREQUAL "." OR NOT "${_rd_headers}" STREQUAL "${COMPONENT_NAME}_ops.h")
            message(FATAL_ERROR "${COMPONENT_NAME}: the only public header of a driver is <component>_ops.h, got '${_RD_INCLUDE_DIRS}': '${_rd_headers}'")
        endif()
    endif()

    foreach(_rd_req IN LISTS _RD_PRIV_REQUIRES)
        if(_rd_req MATCHES "^device_")
            message(FATAL_ERROR "${COMPONENT_NAME}: drivers must depend on contracts, not '${_rd_req}'")
        endif()
        if(NOT _rd_tier STREQUAL "soc" AND _rd_req MATCHES "^(esp_driver_|esp_adc$|driver$|esp_rom$|soc$|hal$)")
            message(FATAL_ERROR "${COMPONENT_NAME}: '${_rd_req}' is only allowed under devices/soc/, not devices/${_rd_tier}/")
        endif()
        if(NOT _rd_tier STREQUAL "soc" AND NOT COMPONENT_NAME STREQUAL "device_testdev" AND _rd_req MATCHES "^(esp_|freertos$|utils$|log$)")
            message(FATAL_ERROR "${COMPONENT_NAME}: '${_rd_req}' is not allowed under devices/${_rd_tier}/ (use contracts and board_time)")
        endif()
    endforeach()

    idf_component_register(
        SRCS ${_RD_SRCS}
        INCLUDE_DIRS ${_RD_INCLUDE_DIRS}
        PRIV_REQUIRES ${_RD_PRIV_REQUIRES}
        WHOLE_ARCHIVE
    )
endmacro()
