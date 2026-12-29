# Declarative CMake helper for compile-time module selection and pruning.
#
# Pure-HTTP minimal API (ZERO MySQL / Redis / ORM / MQ / Platform):
#   cnetboot_application(my_http_api
#       SOURCES src/main.cpp
#       MODULES http
#   )
#
# Modular SaaS application (links only selected business bootstraps + transitive deps):
#   cnetboot_application(myapp
#       SOURCES src/main.cpp
#       MODULES system tenant billing
#   )
include_guard(GLOBAL)

function(cnetboot_application target_name)
    cmake_parse_arguments(ARG "" "" "SOURCES;MODULES;EXTRA_LIBS" ${ARGN})
    if(NOT ARG_SOURCES)
        message(FATAL_ERROR "cnetboot_application(${target_name}): SOURCES is required")
    endif()

    set(_mods ${ARG_MODULES})
    list(REMOVE_ITEM _mods "http")

    # Pure-HTTP mode: no SaaS/DB modules requested -> link ONLY cnetboot::http_kernel.
    if(NOT _mods)
        add_executable(${target_name} ${ARG_SOURCES})
        target_link_libraries(${target_name} PRIVATE
            cnetmod::runtime
            cnetmod::http
            cnetboot::http_kernel
            ${ARG_EXTRA_LIBS})
        return()
    endif()

    # Transitive dependency closure for built-in cnetBoot modules.
    if("chat" IN_LIST _mods AND NOT "ai" IN_LIST _mods)
        list(APPEND _mods ai)
    endif()
    if("billing" IN_LIST _mods AND NOT "tenant" IN_LIST _mods)
        list(APPEND _mods tenant)
    endif()

    set(_link_libs cnetmod::runtime cnetmod::http cnetboot::kernel_bootstrap)
    foreach(_m IN LISTS _mods)
        if(_m STREQUAL "system" OR _m STREQUAL "identity")
            list(APPEND _link_libs cnetboot::identity_bootstrap)
        elseif(_m STREQUAL "tenant")
            list(APPEND _link_libs cnetboot::tenant_bootstrap)
        elseif(_m STREQUAL "billing")
            list(APPEND _link_libs cnetboot::billing_bootstrap)
        elseif(_m STREQUAL "ai")
            list(APPEND _link_libs cnetboot::ai_bootstrap)
        elseif(_m STREQUAL "chat")
            list(APPEND _link_libs cnetboot::chat_bootstrap)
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
