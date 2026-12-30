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

    cnetboot_resolve_modules(_mods ${_mods})
    set(_link_libs cnetmod::runtime cnetmod::http cnetboot::kernel_bootstrap)
    foreach(_m IN LISTS _mods)
        if(_m STREQUAL "kernel")
            continue()
        elseif(_m STREQUAL "system")
            list(APPEND _link_libs cnetboot::identity_bootstrap)
        elseif(TARGET "cnetboot::${_m}_bootstrap")
            list(APPEND _link_libs "cnetboot::${_m}_bootstrap")
        elseif(TARGET "${_m}")
            list(APPEND _link_libs "${_m}")
        else()
            message(FATAL_ERROR "Unknown cnetBoot module '${_m}'")
        endif()
    endforeach()
    add_executable(${target_name} ${ARG_SOURCES})
    target_link_libraries(${target_name} PRIVATE ${_link_libs} ${ARG_EXTRA_LIBS})
endfunction()

# Share the dependency closure between consumers and resource deployment.
function(cnetboot_resolve_modules result)
    set(mods ${ARGN})
    list(TRANSFORM mods REPLACE "^identity$" "system")
    if("chat" IN_LIST mods)
        list(APPEND mods ai)
    endif()
    if("billing" IN_LIST mods)
        list(APPEND mods tenant)
    endif()
    list(REMOVE_DUPLICATES mods)
    set(${result} "${mods}" PARENT_SCOPE)
endfunction()

function(cnetboot_deploy_module_resources output_dir)
    cmake_parse_arguments(ARG "" "SOURCE_ROOT" "MODULES" ${ARGN})
    if(NOT ARG_SOURCE_ROOT)
        set(ARG_SOURCE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}")
    endif()
    cnetboot_resolve_modules(mods ${ARG_MODULES})
    list(REMOVE_ITEM mods http kernel)
    file(MAKE_DIRECTORY "${output_dir}/mapper" "${output_dir}/migrations")
    set(deployed "")
    set(sources "")
    foreach(mod IN LISTS mods)
        if(mod MATCHES "^[a-zA-Z0-9_]+$")
            file(GLOB files CONFIGURE_DEPENDS
                "${ARG_SOURCE_ROOT}/modules/${mod}/mapper/*.xml"
                "${ARG_SOURCE_ROOT}/modules/${mod}/migrations/V*__*.sql")
            list(APPEND sources ${files})
        endif()
    endforeach()
    if(mods)
        file(GLOB shared CONFIGURE_DEPENDS "${ARG_SOURCE_ROOT}/migrations/V*__*.sql")
        if(NOT "chat" IN_LIST mods)
            list(FILTER shared EXCLUDE REGEX "/V005__chat[.]sql$")
        endif()
        list(APPEND sources ${shared})
    endif()
    foreach(source IN LISTS sources)
        get_filename_component(name "${source}" NAME)
        if(name MATCHES "[.]xml$")
            set(path "mapper/${name}")
        else()
            set(path "migrations/${name}")
        endif()
        if(path IN_LIST deployed)
            message(FATAL_ERROR "Resource collision: ${path}")
        endif()
        configure_file("${source}" "${output_dir}/${path}" COPYONLY)
        list(APPEND deployed "${path}")
    endforeach()
    # Only remove files previously deployed by this helper, never user assets.
    set(manifest "${output_dir}/.cnetboot-resources")
    if(EXISTS "${manifest}")
        file(STRINGS "${manifest}" previous)
        foreach(path IN LISTS previous)
            if(NOT path IN_LIST deployed AND path MATCHES "^(mapper/[A-Za-z0-9_-]+[.]xml|migrations/V[0-9]+__[A-Za-z0-9_-]+[.]sql)$")
                file(REMOVE "${output_dir}/${path}")
            endif()
        endforeach()
    endif()
    list(JOIN deployed "\n" entries)
    file(WRITE "${manifest}" "${entries}\n")
endfunction()

function(cnetboot_configure_profile output_dir profile)
    if(NOT profile MATCHES "^(kernel|saas|full)$")
        message(FATAL_ERROR "Invalid cnetBoot profile ${profile}")
    endif()
    set(root "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/..")
    file(MAKE_DIRECTORY "${output_dir}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${root}/config/application.yaml")
    file(READ "${root}/config/application.yaml" server_config)
    set(_deploy_modules system tenant billing ai chat)
    if(NOT profile STREQUAL "full")
        set(omitted_sections chat llm)
        set(_deploy_modules system tenant billing)
        if(profile STREQUAL "kernel")
            list(APPEND omitted_sections edge identity storage oidc billing tenant)
            set(_deploy_modules kernel)
        endif()
        # Keep the single source YAML and omit top-level blocks owned by excluded modules.
        foreach(section IN LISTS omitted_sections)
            string(REGEX REPLACE "\n${section}:[^\n]*\n([ \t#][^\n]*\n|\n)*" "\n" server_config "${server_config}")
        endforeach()
    endif()
    file(CONFIGURE OUTPUT "${output_dir}/application.yaml" CONTENT "${server_config}" @ONLY)
    cnetboot_deploy_module_resources("${output_dir}"
        SOURCE_ROOT "${root}"
        MODULES ${_deploy_modules})
endfunction()
