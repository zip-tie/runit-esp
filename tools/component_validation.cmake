# A faster lookup for ESP-IDF v6.1's component validation, included by runit.cmake's idf_build_get_property().
#
# ESP-IDF's __component_validation_get_component_for_path() (tools/cmake/component_validation.cmake) compares each
# folder above each source file and include folder with every component's folder in turn: over a million property reads,
# most of the configure time. This one has the same arguments and the same result, and reads a map from a component's
# folder to its target, made at the first call. The checks and their warnings stay ESP-IDF's.
function(__component_validation_get_component_for_path var path)
    get_property(mapped GLOBAL PROPERTY RUNIT_COMPONENT_DIRS_MAPPED)
    if(NOT mapped)
        idf_build_get_property(component_targets __COMPONENT_TARGETS)
        foreach(component_target ${component_targets})
            __component_get_property(component_dir ${component_target} COMPONENT_DIR)
            get_property(known GLOBAL PROPERTY "RUNIT_COMPONENT_AT:${component_dir}" SET)
            if(NOT known)  # two components in one folder: the first is the owner, as in ESP-IDF's
                set_property(GLOBAL PROPERTY "RUNIT_COMPONENT_AT:${component_dir}" ${component_target})
            endif()
        endforeach()
        set_property(GLOBAL PROPERTY RUNIT_COMPONENT_DIRS_MAPPED TRUE)
    endif()

    set(current_dir "${path}")
    if(NOT IS_DIRECTORY "${current_dir}")
        get_filename_component(current_dir "${path}" DIRECTORY)
    endif()
    while(NOT "${current_dir}" STREQUAL "" AND
          NOT "${current_dir}" STREQUAL "/" AND
          NOT "${current_dir}" MATCHES "^[A-Za-z]:/$")
        get_property(owner GLOBAL PROPERTY "RUNIT_COMPONENT_AT:${current_dir}")
        if(owner)
            set(${var} ${owner} PARENT_SCOPE)
            return()
        endif()
        get_filename_component(current_dir "${current_dir}" DIRECTORY)
    endwhile()
    set(${var} "" PARENT_SCOPE)
endfunction()
