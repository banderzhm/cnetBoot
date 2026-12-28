# Toolchain, C++23 module compilation, fast linker, and Ninja job pool settings.
include_guard(GLOBAL)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_SCAN_FOR_MODULES ON)

option(CNETBOOT_USE_REDUCED_BMI
    "Enable Clang -fmodules-reduced-bmi to reduce downstream module rebuilds" ON)
option(CNETBOOT_SHARED_WEB
    "Build *_web controller modules as shared libraries on Unix for faster incremental HTTP route rebuilds" OFF)
option(CNETBOOT_SLIM_RELEASE
    "Enable section GC, ICF, and hidden symbol visibility in Release builds for compact production binaries" ON)
option(CNETBOOT_STRIP_RELEASE
    "Strip symbol tables from cnetboot_server in Release builds on Unix" ON)
option(CNETBOOT_ENABLE_THINLTO
    "Enable Clang ThinLTO in Release builds for extra production size reduction" OFF)
set(CNETBOOT_PGO_MODE "OFF" CACHE STRING
    "Profile-Guided Optimization mode: OFF, GENERATE, or USE")
set_property(CACHE CNETBOOT_PGO_MODE PROPERTY STRINGS OFF GENERATE USE)
set(CNETBOOT_PGO_PROFILE "" CACHE FILEPATH
    "Path to merged .profdata file when CNETBOOT_PGO_MODE=USE")
set(CNETBOOT_TARGET_ARCH "" CACHE STRING
    "Optional -march=<arch> target CPU tuning (e.g. x86-64-v3, native) for extreme performance builds")

if(CNETBOOT_SHARED_WEB AND UNIX)
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)
    if(APPLE)
        set(CMAKE_BUILD_RPATH "@loader_path")
    else()
        set(CMAKE_BUILD_RPATH "$ORIGIN")
    endif()
endif()

if(MSVC)
    # cnetmod's ORM reflection macros require the conforming preprocessor.
    add_compile_options(/Zc:preprocessor /utf-8 /bigobj)
    if(CNETBOOT_SLIM_RELEASE)
        add_compile_options(
            $<$<OR:$<CONFIG:Release>,$<CONFIG:MinSizeRel>>:/Gy>
            $<$<OR:$<CONFIG:Release>,$<CONFIG:MinSizeRel>>:/Gw>)
        add_link_options(
            $<$<OR:$<CONFIG:Release>,$<CONFIG:MinSizeRel>>:/OPT:REF>
            $<$<OR:$<CONFIG:Release>,$<CONFIG:MinSizeRel>>:/OPT:ICF>)
    endif()
elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    add_compile_options($<$<COMPILE_LANGUAGE:CXX>:-Wno-unused-command-line-argument>)
    if(CNETBOOT_USE_REDUCED_BMI AND
            CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL "19.0")
        add_compile_options(
            $<$<COMPILE_LANGUAGE:CXX>:-fmodules-reduced-bmi>
            $<$<COMPILE_LANGUAGE:CXX>:-Wno-unknown-warning-option>
            $<$<COMPILE_LANGUAGE:CXX>:-Wno-reduced-bmi-output-overrided>)
    endif()
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        find_program(_cnetboot_mold_linker mold)
        find_program(_cnetboot_lld_linker NAMES ld.lld lld)
        if(_cnetboot_mold_linker)
            add_link_options(-fuse-ld=mold)
            message(STATUS "cnetBoot linker: mold (${_cnetboot_mold_linker})")
        elseif(_cnetboot_lld_linker)
            add_link_options(-fuse-ld=lld)
            message(STATUS "cnetBoot linker: lld (${_cnetboot_lld_linker})")
        endif()
    endif()
    if(CNETBOOT_SLIM_RELEASE)
        set(_cnetboot_release_cond "$<OR:$<CONFIG:Release>,$<CONFIG:MinSizeRel>>")
        add_compile_options(
            $<$<AND:$<COMPILE_LANGUAGE:CXX>,${_cnetboot_release_cond}>:-ffunction-sections>
            $<$<AND:$<COMPILE_LANGUAGE:CXX>,${_cnetboot_release_cond}>:-fdata-sections>)
        if(NOT CNETBOOT_SHARED_WEB)
            add_compile_options(
                $<$<AND:$<COMPILE_LANGUAGE:CXX>,${_cnetboot_release_cond}>:-fvisibility=hidden>
                $<$<AND:$<COMPILE_LANGUAGE:CXX>,${_cnetboot_release_cond}>:-fvisibility-inlines-hidden>)
        endif()
        if(APPLE)
            add_link_options($<${_cnetboot_release_cond}:-Wl,-dead_strip>)
        else()
            add_link_options($<${_cnetboot_release_cond}:-Wl,--gc-sections>)
            if(_cnetboot_mold_linker OR _cnetboot_lld_linker)
                add_link_options($<${_cnetboot_release_cond}:-Wl,--icf=safe>)
            endif()
        endif()
        if(CNETBOOT_ENABLE_THINLTO)
            add_compile_options($<$<AND:$<COMPILE_LANGUAGE:CXX>,${_cnetboot_release_cond}>:-flto=thin>)
            add_link_options($<${_cnetboot_release_cond}:-flto=thin>)
        endif()
    endif()
    if(CNETBOOT_TARGET_ARCH)
        add_compile_options($<$<COMPILE_LANGUAGE:CXX>:-march=${CNETBOOT_TARGET_ARCH}>)
    endif()
    if(CNETBOOT_PGO_MODE STREQUAL "GENERATE")
        add_compile_options($<$<COMPILE_LANGUAGE:CXX>:-fprofile-instr-generate>)
        add_link_options(-fprofile-instr-generate)
        message(STATUS "cnetBoot PGO: GENERATE instrumentation enabled")
    elseif(CNETBOOT_PGO_MODE STREQUAL "USE")
        if(NOT CNETBOOT_PGO_PROFILE OR NOT EXISTS "${CNETBOOT_PGO_PROFILE}")
            message(FATAL_ERROR
                "CNETBOOT_PGO_MODE=USE requires CNETBOOT_PGO_PROFILE pointing to an existing .profdata file")
        endif()
        add_compile_options($<$<COMPILE_LANGUAGE:CXX>:-fprofile-instr-use=${CNETBOOT_PGO_PROFILE}>)
        add_link_options(-fprofile-instr-use=${CNETBOOT_PGO_PROFILE})
        message(STATUS "cnetBoot PGO: USE profile ${CNETBOOT_PGO_PROFILE}")
    endif()
endif()

if(CMAKE_GENERATOR MATCHES "Ninja")
    include(ProcessorCount)
    ProcessorCount(_cnetboot_cpus)
    if(_cnetboot_cpus EQUAL 0)
        set(_cnetboot_cpus 4)
    endif()
    set(_cnetboot_link_jobs 2)
    if(_cnetboot_mold_linker OR _cnetboot_lld_linker)
        set(_cnetboot_link_jobs 4)
    endif()
    set_property(GLOBAL PROPERTY JOB_POOLS
        compile_pool=${_cnetboot_cpus}
        link_pool=${_cnetboot_link_jobs})
    set(CMAKE_JOB_POOL_COMPILE compile_pool)
    set(CMAKE_JOB_POOL_LINK link_pool)
endif()

function(cnetboot_module name)
    cmake_parse_arguments(ARG "" "" "SOURCES;MODULES;CNETMOD;DEPENDS" ${ARGN})
    set(target "cnetboot_${name}")
    set(_lib_type STATIC)
    if(CNETBOOT_SHARED_WEB AND UNIX AND name MATCHES "_web$")
        set(_lib_type SHARED)
    endif()
    add_library(${target} ${_lib_type} ${ARG_SOURCES})
    add_library(cnetboot::${name} ALIAS ${target})
    if(ARG_MODULES)
        target_sources(${target} PUBLIC
            FILE_SET CXX_MODULES
            BASE_DIRS "${PROJECT_SOURCE_DIR}"
            FILES ${ARG_MODULES})
    endif()
    # runtime is the shared base component and also supplies the MSVC std
    # module units to Ninja consumers.
    target_link_libraries(${target} PUBLIC
        cnetmod::runtime ${ARG_CNETMOD} ${ARG_DEPENDS})
    set_target_properties(${target} PROPERTIES
        CXX_STANDARD 23
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF)
endfunction()
