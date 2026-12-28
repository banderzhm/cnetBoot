cmake_minimum_required(VERSION 3.30)
project(cnetboot VERSION 0.1.0 LANGUAGES CXX)

include(CTest)
include(cmake/Toolchain.cmake)
include(cmake/CnetBootApp.cmake)

find_package(cnetmod 2 CONFIG REQUIRED)

set(CNETBOOT_GIT_SHA "unknown")
find_package(Git QUIET)
if(Git_FOUND)
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" rev-parse --short HEAD
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        OUTPUT_VARIABLE _cnetboot_git_sha
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
        RESULT_VARIABLE _cnetboot_git_rc)
    if(_cnetboot_git_rc EQUAL 0 AND NOT _cnetboot_git_sha STREQUAL "")
        set(CNETBOOT_GIT_SHA "${_cnetboot_git_sha}")
    endif()
endif()
string(TIMESTAMP CNETBOOT_BUILD_TIME "%Y-%m-%dT%H:%M:%SZ" UTC)

set(_cnetboot_mq_backends "outbox,redis_stream")
if(TARGET cnetmod::amqp091)
    string(APPEND _cnetboot_mq_backends ",amqp091")
endif()
if(TARGET cnetmod::amqp10)
    string(APPEND _cnetboot_mq_backends ",amqp10")
endif()
if(TARGET cnetmod::kafka)
    string(APPEND _cnetboot_mq_backends ",kafka")
endif()
if(TARGET cnetmod::mqtt)
    string(APPEND _cnetboot_mq_backends ",mqtt")
endif()

add_subdirectory(framework)
add_subdirectory(modules)

add_library(cnetboot_kernel_bootstrap STATIC
    bootstrap/platform_module.cpp)
add_library(cnetboot::kernel_bootstrap ALIAS cnetboot_kernel_bootstrap)
target_sources(cnetboot_kernel_bootstrap PUBLIC
    FILE_SET CXX_MODULES
    BASE_DIRS "${CMAKE_CURRENT_SOURCE_DIR}"
    FILES bootstrap/kernel_bootstrap.cppm bootstrap/static_application.cppm)
target_link_libraries(cnetboot_kernel_bootstrap PUBLIC
    cnetmod::runtime
    cnetmod::application
    cnetmod::http
    cnetmod::mysql
    cnetmod::redis
    cnetmod::orm
    cnetboot::kernel)

add_library(cnetboot_bootstrap STATIC
    bootstrap/application.cpp
    bootstrap/tenant_module.cpp
    bootstrap/billing_module.cpp
    bootstrap/identity_module.cpp
    bootstrap/ai_module.cpp
    bootstrap/chat_module.cpp)
add_library(cnetboot::bootstrap ALIAS cnetboot_bootstrap)
target_sources(cnetboot_bootstrap PUBLIC
    FILE_SET CXX_MODULES
    BASE_DIRS "${CMAKE_CURRENT_SOURCE_DIR}"
    FILES bootstrap/modules.cppm bootstrap/application.cppm)
target_link_libraries(cnetboot_bootstrap PUBLIC
    cnetboot::kernel_bootstrap
    cnetmod::openai
    cnetboot::system
    cnetboot::system_web
    cnetboot::ai
    cnetboot::ai_web
    cnetboot::chat
    cnetboot::chat_web
    cnetboot::billing
    cnetboot::billing_web
    cnetboot::tenant
    cnetboot::tenant_web)

target_compile_definitions(cnetboot_bootstrap PRIVATE
    CNETBOOT_VERSION_STR="${PROJECT_VERSION}"
    CNETBOOT_GIT_SHA_STR="${CNETBOOT_GIT_SHA}"
    CNETBOOT_BUILD_TIME_STR="${CNETBOOT_BUILD_TIME}"
    CNETBOOT_MQ_BACKENDS_STR="${_cnetboot_mq_backends}")
target_compile_definitions(cnetboot_framework_web PRIVATE
    CNETBOOT_VERSION_STR="${PROJECT_VERSION}"
    CNETBOOT_GIT_SHA_STR="${CNETBOOT_GIT_SHA}")

option(CNETBOOT_BUILD_SERVER
    "Build standalone cnetboot_server executable" ${PROJECT_IS_TOP_LEVEL})

if(CNETBOOT_BUILD_SERVER)
    add_executable(cnetboot_server bootstrap/main.cpp)
    target_link_libraries(cnetboot_server PRIVATE cnetboot::bootstrap)

    if(CNETBOOT_STRIP_RELEASE AND UNIX AND NOT MSVC)
        if(APPLE)
            target_link_options(cnetboot_server PRIVATE
                $<$<OR:$<CONFIG:Release>,$<CONFIG:MinSizeRel>>:-Wl,-S,-x>)
        else()
            target_link_options(cnetboot_server PRIVATE
                $<$<OR:$<CONFIG:Release>,$<CONFIG:MinSizeRel>>:-Wl,--strip-all>)
        endif()
    endif()
endif()

if(PROJECT_IS_TOP_LEVEL)
    configure_file(config/application.yaml application.yaml COPYONLY)
    file(COPY modules/system/mapper DESTINATION "${CMAKE_CURRENT_BINARY_DIR}")
    file(COPY migrations DESTINATION "${CMAKE_CURRENT_BINARY_DIR}")
    configure_file(modules/chat/mapper/ChatMapper.xml mapper/ChatMapper.xml COPYONLY)
    configure_file(modules/billing/mapper/BillingMapper.xml mapper/BillingMapper.xml COPYONLY)
    configure_file(modules/tenant/mapper/TenantMapper.xml mapper/TenantMapper.xml COPYONLY)
endif()

option(CNETBOOT_RUN_ARCHITECTURE_GATE
    "Run architecture layering gate automatically on default ALL builds"
    ${PROJECT_IS_TOP_LEVEL})

if(PROJECT_IS_TOP_LEVEL)
    add_executable(cnetboot_framework_layering_boundaries_test
        testing/framework_layering_boundaries.cpp)
    target_link_libraries(cnetboot_framework_layering_boundaries_test PRIVATE
        cnetmod::runtime)
    if(CNETBOOT_RUN_ARCHITECTURE_GATE)
        add_custom_target(cnetboot_architecture_gate ALL
            COMMAND $<TARGET_FILE:cnetboot_framework_layering_boundaries_test>
            DEPENDS cnetboot_framework_layering_boundaries_test
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
            COMMENT "Running mandatory cnetBoot architecture gate"
            VERBATIM
            USES_TERMINAL)
    else()
        add_custom_target(cnetboot_architecture_gate
            COMMAND $<TARGET_FILE:cnetboot_framework_layering_boundaries_test>
            DEPENDS cnetboot_framework_layering_boundaries_test
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
            COMMENT "Running cnetBoot architecture gate"
            VERBATIM
            USES_TERMINAL)
    endif()

    if(BUILD_TESTING)
        add_subdirectory(testing)
    endif()
endif()
