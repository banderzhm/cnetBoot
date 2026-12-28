# Declarative CMake helper for compile-time module selection and pruning.
#
# Usage:
#   cnetboot_application(myapp
#       SOURCES src/main.cpp
#       MODULES system tenant billing
#   )
#
# Only the selected modules (plus their transitive dependencies) are linked;
# unselected built-in business modules are excluded from the target graph.
include_guard(GLOBAL)

function(cnetboot_application target_name)
    cmake_parse_arguments(ARG "" "" "SOURCES;MODULES;EXTRA_LIBS" ${ARGN})
    if(NOT ARG_SOURCES)
        message(FATAL_ERROR "cnetboot_application(${target_name}): SOURCES is required")
    endif()

    set(_mods ${ARG_MODULES})

    # Transitive dependency closure for built-in cnetBoot modules.
    if("chat" IN_LIST _mods AND NOT "ai" IN_LIST _mods)
        list(APPEND _mods ai)
    endif()
    if("billing" IN_LIST _mods AND NOT "tenant" IN_LIST _mods)
        list(APPEND _mods tenant)
    endif()

    set(_link_libs cnetboot::kernel_bootstrap)
    foreach(_m IN LISTS _mods)
        if(_m STREQUAL "system")
            list(APPEND _link_libs cnetboot::system cnetboot::system_web)
        elseif(_m STREQUAL "tenant")
            list(APPEND _link_libs cnetboot::tenant cnetboot::tenant_web)
        elseif(_m STREQUAL "billing")
            list(APPEND _link_libs cnetboot::billing cnetboot::billing_web)
        elseif(_m STREQUAL "ai")
            list(APPEND _link_libs cnetboot::ai cnetboot::ai_web cnetmod::openai)
        elseif(_m STREQUAL "chat")
            list(APPEND _link_libs cnetboot::chat cnetboot::chat_web)
        elseif(TARGET "${_m}")
            list(APPEND _link_libs "${_m}")
        else()
            message(FATAL_ERROR
                "cnetboot_application(${target_name}): unknown module '${_m}'")
        endif()
    endforeach()

    add_executable(${target_name} ${ARG_SOURCES})
    target_link_libraries(${target_name} PRIVATE ${_link_libs} ${ARG_EXTRA_LIBS})
endfunction()
