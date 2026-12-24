# Toolchain, C++23 module compilation, fast linker, and Ninja job pool settings.

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_SCAN_FOR_MODULES ON)

option(CNETBOOT_USE_REDUCED_BMI
    "Enable Clang -fmodules-reduced-bmi to reduce downstream module rebuilds" ON)

if(MSVC)
    # cnetmod's ORM reflection macros require the conforming preprocessor.
    add_compile_options(/Zc:preprocessor /utf-8 /bigobj)
elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    if(CNETBOOT_USE_REDUCED_BMI AND
            CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL "19.0")
        add_compile_options($<$<COMPILE_LANGUAGE:CXX>:-fmodules-reduced-bmi>)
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
    add_library(${target} STATIC ${ARG_SOURCES})
    add_library(cnetboot::${name} ALIAS ${target})
    if(ARG_MODULES)
        target_sources(${target} PUBLIC
            FILE_SET CXX_MODULES
            BASE_DIRS "${CMAKE_SOURCE_DIR}"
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
