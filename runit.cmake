# ESP-IDF v6.1 comes from the environment: its export script (export.sh, export.ps1, the EIM activation script) or the
# ESP-IDF extension of VS Code sets IDF_PATH.
if(NOT DEFINED ENV{IDF_PATH})
    message(FATAL_ERROR "IDF_PATH is not set: activate ESP-IDF v6.1 (export.sh on Linux, export.ps1 or the EIM "
                        "activation script on Windows) or build from the ESP-IDF extension of VS Code.")
endif()

# The firmware's project setup, included by CMakeLists.txt. Paths are taken from this file's folder. Each target has its
# sdkconfig in config/, in git: sdkconfig.esp32s3 (the default) and sdkconfig.esp32 (pass
# -DSDKCONFIG=config/sdkconfig.esp32). tools/idf.sh and tools/idf.ps1 pass the target's.
set(RUNIT_ESP "${CMAKE_CURRENT_LIST_DIR}")
if(NOT SDKCONFIG)
    set(SDKCONFIG "${RUNIT_ESP}/config/sdkconfig.esp32s3")
endif()
if(NOT SDKCONFIG_DEFAULTS)
    set(SDKCONFIG_DEFAULTS "${RUNIT_ESP}/config/sdkconfig.defaults")
endif()

include($ENV{IDF_PATH}/tools/cmake/project.cmake)

# ESP-IDF v6.1's component validation takes most of the configure time: tools/component_validation.cmake replaces its
# slow lookup. ESP-IDF includes its own file and runs the checks at once, with no hook between the two, so the
# replacement goes in at the checks' first step, the only read of __BUILD_COMPONENT_TARGETS once they are defined.
# Another ESP-IDF version keeps its own lookup. (CMake keeps the overridden function under its name with a "_".)
if("${IDF_VERSION_MAJOR}.${IDF_VERSION_MINOR}" STREQUAL "6.1" AND NOT COMMAND _idf_build_get_property)
    macro(idf_build_get_property)
        if("${ARGV1}" STREQUAL "__BUILD_COMPONENT_TARGETS" AND COMMAND __component_validation_run_checks)
            include("${RUNIT_ESP}/tools/component_validation.cmake")
        endif()
        _idf_build_get_property(${ARGV})
    endmacro()
endif()

# The managed components' versions (lvgl) are locked per target, in git: config/dependencies.lock.esp32s3
# and config/dependencies.lock.esp32. One lock for both would be rewritten by each target's build (it names its target).
if(NOT IDF_TARGET)
    message(FATAL_ERROR "IDF_TARGET is not known here: give -DIDF_TARGET=esp32s3 or esp32")
endif()
idf_build_set_property(DEPENDENCIES_LOCK "${RUNIT_ESP}/config/dependencies.lock.${IDF_TARGET}")

# The firmware: a project of its own (its sdkconfig and build/). components/ holds the components, grouped by layer
# (core -> sys, sys/{devices_contracts,display,wireless} -> devices/{soc,chips,virtual} -> vm). A component is built
# when its folder is found here.
list(APPEND EXTRA_COMPONENT_DIRS "${RUNIT_ESP}/components/core")
list(APPEND EXTRA_COMPONENT_DIRS "${RUNIT_ESP}/components/sys")
list(APPEND EXTRA_COMPONENT_DIRS "${RUNIT_ESP}/components/sys/devices_contracts")
list(APPEND EXTRA_COMPONENT_DIRS "${RUNIT_ESP}/components/sys/display")
list(APPEND EXTRA_COMPONENT_DIRS "${RUNIT_ESP}/components/sys/wireless")
list(APPEND EXTRA_COMPONENT_DIRS "${RUNIT_ESP}/components/devices/soc")
list(APPEND EXTRA_COMPONENT_DIRS "${RUNIT_ESP}/components/devices/chips")
list(APPEND EXTRA_COMPONENT_DIRS "${RUNIT_ESP}/components/devices/virtual")
list(APPEND EXTRA_COMPONENT_DIRS "${RUNIT_ESP}/components/providers")
list(APPEND EXTRA_COMPONENT_DIRS "${RUNIT_ESP}/components/vm")
list(APPEND EXTRA_COMPONENT_DIRS "${RUNIT_ESP}/components/app")

# ESP-IDF finds main/ only beside the top-level CMakeLists.txt.
if(NOT CMAKE_SOURCE_DIR STREQUAL RUNIT_ESP)
    list(APPEND EXTRA_COMPONENT_DIRS "${RUNIT_ESP}/main")
endif()

# The runIT components' options: Kconfig.runit, not ESP-IDF's sdkconfig (tools/runit_config.py). <build>/runit_config/
# holds kconfig/<component>.h, one per component, rewritten only when its values change, so a changed option rebuilds
# the files that include its component's header and no others. Made at configure (the first compile and
# compile_commands.json have them) and by the build whenever runit.config, a Kconfig.runit or the tool changes. Runs
# after project(), when the components' targets exist.
function(runit_config_setup)
    idf_build_get_property(python PYTHON)
    set(out "${CMAKE_BINARY_DIR}/runit_config")
    set(tool "${RUNIT_ESP}/tools/runit_config.py")
    execute_process(COMMAND ${python} ${tool} gen ${out} RESULT_VARIABLE failed)
    if(failed)
        message(FATAL_ERROR "tools/runit_config.py gen failed: Kconfig.runit or runit.config")
    endif()
    file(GLOB_RECURSE kconfigs CONFIGURE_DEPENDS "${RUNIT_ESP}/components/*/Kconfig.runit")
    set(headers "")
    foreach(k ${kconfigs})
        get_filename_component(dir ${k} DIRECTORY)
        get_filename_component(comp ${dir} NAME)
        list(APPEND headers "${out}/kconfig/${comp}.h")
    endforeach()
    add_custom_command(OUTPUT "${out}/runit_config.stamp" BYPRODUCTS ${headers}
                       COMMAND ${python} ${tool} gen ${out}
                       DEPENDS ${tool} "${RUNIT_ESP}/Kconfig.runit" "${RUNIT_ESP}/config/runit.config" ${kconfigs}
                       COMMENT "runIT options (runit.config)" VERBATIM)
    add_custom_target(runit_config DEPENDS "${out}/runit_config.stamp")

    # Every runIT component: the headers on its include path, made before it compiles.
    idf_build_get_property(comps BUILD_COMPONENTS)
    foreach(c ${comps})
        idf_component_get_property(dir ${c} COMPONENT_DIR)
        idf_component_get_property(lib ${c} COMPONENT_LIB)
        if(NOT (dir MATCHES "^${RUNIT_ESP}/(components|main)(/|$)") OR NOT TARGET ${lib})
            continue()
        endif()
        add_dependencies(${lib} runit_config)
        get_target_property(type ${lib} TYPE)
        if(type STREQUAL "INTERFACE_LIBRARY")
            target_include_directories(${lib} INTERFACE ${out})
        else()
            target_include_directories(${lib} PRIVATE ${out})
        endif()
    endforeach()

    # LVGL reads sys_render's lvgl_impl/lv_conf.h, which takes its pool's size from kconfig/sys_render.h.
    if("lvgl__lvgl" IN_LIST comps)
        idf_component_get_property(lvgl_lib lvgl__lvgl COMPONENT_LIB)
        add_dependencies(${lvgl_lib} runit_config)
        target_include_directories(${lvgl_lib} PRIVATE ${out})
    endif()
endfunction()
cmake_language(DEFER DIRECTORY ${CMAKE_SOURCE_DIR} CALL runit_config_setup)
