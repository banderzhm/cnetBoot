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

# Deploy only the XML mappers and migrations belonging to the selected modules.
# Passing `MODULES kernel` (or an empty list) deploys zero SaaS business resources.
function(cnetboot_deploy_module_resources output_dir)
    cmake_parse_arguments(ARG "" "SOURCE_ROOT" "MODULES" ${ARGN})
    if(NOT ARG_SOURCE_ROOT)
        set(ARG_SOURCE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}")
    endif()

    set(_mods ${ARG_MODULES})
    list(REMOVE_ITEM _mods "http" "kernel")
    file(MAKE_DIRECTORY "${output_dir}/mapper")

    if(NOT _mods)
        return()
    endif()

    if("chat" IN_LIST _mods AND NOT "ai" IN_LIST _mods)
        list(APPEND _mods ai)
    endif()
    if("billing" IN_LIST _mods AND NOT "tenant" IN_LIST _mods)
        list(APPEND _mods tenant)
    endif()

    if("system" IN_LIST _mods OR "identity" IN_LIST _mods)
        file(COPY "${ARG_SOURCE_ROOT}/modules/system/mapper" DESTINATION "${output_dir}")
    endif()
    if("chat" IN_LIST _mods)
        configure_file(
            "${ARG_SOURCE_ROOT}/modules/chat/mapper/ChatMapper.xml"
            "${output_dir}/mapper/ChatMapper.xml" COPYONLY)
    endif()
    if("billing" IN_LIST _mods)
        configure_file(
            "${ARG_SOURCE_ROOT}/modules/billing/mapper/BillingMapper.xml"
            "${output_dir}/mapper/BillingMapper.xml" COPYONLY)
    endif()
    if("tenant" IN_LIST _mods)
        configure_file(
            "${ARG_SOURCE_ROOT}/modules/tenant/mapper/TenantMapper.xml"
            "${output_dir}/mapper/TenantMapper.xml" COPYONLY)
    endif()
    if(EXISTS "${ARG_SOURCE_ROOT}/migrations")
        file(COPY "${ARG_SOURCE_ROOT}/migrations" DESTINATION "${output_dir}")
    endif()
endfunction()
