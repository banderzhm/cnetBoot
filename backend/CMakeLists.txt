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
add_subdirectory(platform)
add_subdirectory(modules)

# Ultra-lightweight pure-HTTP kernel target: ZERO MySQL, Redis, ORM, MQ, or Platform.
add_library(cnetboot_http_kernel STATIC)
add_library(cnetboot::http_kernel ALIAS cnetboot_http_kernel)
target_sources(cnetboot_http_kernel PUBLIC
    FILE_SET CXX_MODULES
    BASE_DIRS "${CMAKE_CURRENT_SOURCE_DIR}"
    FILES bootstrap/http_kernel.cppm)
target_link_libraries(cnetboot_http_kernel PUBLIC
    cnetmod::runtime
    cnetmod::http
    cnetboot::framework_core
    cnetboot::framework_web)

add_library(cnetboot_kernel_bootstrap STATIC
    bootstrap/platform_module.cpp)
add_library(cnetboot::kernel_bootstrap ALIAS cnetboot_kernel_bootstrap)
include(cmake/ValidateModels.cmake)
target_sources(cnetboot_kernel_bootstrap PUBLIC
    FILE_SET CXX_MODULES
    BASE_DIRS "${CMAKE_CURRENT_SOURCE_DIR}"
    FILES bootstrap/kernel_bootstrap.cppm bootstrap/static_application.cppm)
target_link_libraries(cnetboot_kernel_bootstrap PUBLIC
    cnetboot::http_kernel
    cnetmod::runtime
    cnetmod::application
    cnetmod::http
    cnetmod::mysql
    cnetmod::redis
    cnetmod::orm
    cnetboot::kernel
    cnetboot::framework_web_redis
    cnetboot::platform_tenancy)

add_library(cnetboot_tenant_bootstrap STATIC bootstrap/tenant_module.cpp)
add_library(cnetboot::tenant_bootstrap ALIAS cnetboot_tenant_bootstrap)
target_sources(cnetboot_tenant_bootstrap PUBLIC
    FILE_SET CXX_MODULES
    BASE_DIRS "${CMAKE_CURRENT_SOURCE_DIR}"
    FILES bootstrap/tenant_bootstrap.cppm)
target_link_libraries(cnetboot_tenant_bootstrap PUBLIC
    cnetboot::kernel_bootstrap
    cnetmod::runtime
    cnetmod::application
    cnetmod::http
    cnetmod::redis
    cnetboot::platform
    cnetboot::tenant
    cnetboot::tenant_web)

add_library(cnetboot_billing_bootstrap STATIC bootstrap/billing_module.cpp)
add_library(cnetboot::billing_bootstrap ALIAS cnetboot_billing_bootstrap)
target_sources(cnetboot_billing_bootstrap PUBLIC
    FILE_SET CXX_MODULES
    BASE_DIRS "${CMAKE_CURRENT_SOURCE_DIR}"
    FILES bootstrap/billing_bootstrap.cppm)
target_link_libraries(cnetboot_billing_bootstrap PUBLIC
    cnetboot::kernel_bootstrap
    cnetboot::tenant_bootstrap
    cnetmod::runtime
    cnetmod::application
    cnetmod::http
    cnetmod::mysql
    cnetboot::billing
    cnetboot::billing_web)

add_library(cnetboot_identity_bootstrap STATIC bootstrap/identity_module.cpp)
add_library(cnetboot::identity_bootstrap ALIAS cnetboot_identity_bootstrap)
target_sources(cnetboot_identity_bootstrap PUBLIC
    FILE_SET CXX_MODULES
    BASE_DIRS "${CMAKE_CURRENT_SOURCE_DIR}"
    FILES bootstrap/identity_bootstrap.cppm)
target_link_libraries(cnetboot_identity_bootstrap PUBLIC
    cnetboot::kernel_bootstrap
    cnetmod::runtime
    cnetmod::application
    cnetmod::http
    cnetmod::redis
    cnetboot::system
    cnetboot::system_web)

add_library(cnetboot_ai_bootstrap STATIC bootstrap/ai_module.cpp)
add_library(cnetboot::ai_bootstrap ALIAS cnetboot_ai_bootstrap)
target_sources(cnetboot_ai_bootstrap PUBLIC
    FILE_SET CXX_MODULES
    BASE_DIRS "${CMAKE_CURRENT_SOURCE_DIR}"
    FILES bootstrap/ai_bootstrap.cppm)
target_link_libraries(cnetboot_ai_bootstrap PUBLIC
    cnetboot::kernel_bootstrap
    cnetmod::runtime
    cnetmod::application
    cnetmod::http
    cnetmod::openai
    cnetboot::ai
    cnetboot::ai_web)

add_library(cnetboot_chat_bootstrap STATIC bootstrap/chat_module.cpp)
add_library(cnetboot::chat_bootstrap ALIAS cnetboot_chat_bootstrap)
target_sources(cnetboot_chat_bootstrap PUBLIC
    FILE_SET CXX_MODULES
    BASE_DIRS "${CMAKE_CURRENT_SOURCE_DIR}"
    FILES bootstrap/chat_bootstrap.cppm)
target_link_libraries(cnetboot_chat_bootstrap PUBLIC
    cnetboot::kernel_bootstrap
    cnetboot::ai_bootstrap
    cnetmod::runtime
    cnetmod::application
    cnetmod::http
    cnetboot::chat
    cnetboot::chat_web)

set(CNETBOOT_SERVER_PROFILE "full" CACHE STRING "Standalone server catalog: full, saas, kernel")
set_property(CACHE CNETBOOT_SERVER_PROFILE PROPERTY STRINGS full saas kernel)
if(NOT CNETBOOT_SERVER_PROFILE MATCHES "^(full|saas|kernel)$")
    message(FATAL_ERROR "CNETBOOT_SERVER_PROFILE must be full, saas or kernel")
endif()
add_library(cnetboot_bootstrap STATIC
    bootstrap/application.cpp)
add_library(cnetboot::bootstrap ALIAS cnetboot_bootstrap)
target_sources(cnetboot_bootstrap PUBLIC
    FILE_SET CXX_MODULES
    BASE_DIRS "${CMAKE_CURRENT_SOURCE_DIR}"
    FILES bootstrap/modules.cppm bootstrap/application.cppm)
target_link_libraries(cnetboot_bootstrap PUBLIC
    cnetmod::runtime
    cnetmod::application
    cnetboot::kernel_bootstrap)
if(CNETBOOT_SERVER_PROFILE STREQUAL "kernel")
    target_compile_definitions(cnetboot_bootstrap PRIVATE CNETBOOT_KERNEL_CATALOG)
else()
    target_link_libraries(cnetboot_bootstrap PUBLIC
        cnetboot::tenant_bootstrap cnetboot::billing_bootstrap cnetboot::identity_bootstrap)
    if(CNETBOOT_SERVER_PROFILE STREQUAL "full")
        target_link_libraries(cnetboot_bootstrap PUBLIC cnetboot::ai_bootstrap cnetboot::chat_bootstrap)
    else()
        target_compile_definitions(cnetboot_bootstrap PRIVATE CNETBOOT_SAAS_CATALOG)
    endif()
endif()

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
    target_link_libraries(cnetboot_server PRIVATE
        cnetmod::runtime
        cnetboot::bootstrap)

    if(CNETBOOT_ENABLE_GRPC AND TARGET cnetmod::grpc)
        add_custom_target(cnetboot_update_proto
            COMMAND cnetboot_server export-artifacts --out "${CMAKE_CURRENT_BINARY_DIR}/contracts"
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                "${CMAKE_CURRENT_BINARY_DIR}/contracts/cnetboot.proto"
                "${CMAKE_CURRENT_SOURCE_DIR}/framework/web/published.proto"
            DEPENDS cnetboot_server
            VERBATIM)
    endif()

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
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS config/application.yaml)
    file(READ "${CMAKE_CURRENT_SOURCE_DIR}/config/application.yaml" server_config)
    if(NOT CNETBOOT_SERVER_PROFILE STREQUAL "full")
        set(omitted_sections chat llm)
        if(CNETBOOT_SERVER_PROFILE STREQUAL "kernel")
            list(APPEND omitted_sections edge identity storage oidc billing)
        endif()
        # Keep the single source YAML and omit top-level blocks owned by excluded modules.
        foreach(section IN LISTS omitted_sections)
            string(REGEX REPLACE "\n${section}:[^\n]*\n([ \t#][^\n]*\n|\n)*" "\n" server_config "${server_config}")
        endforeach()
    endif()
    file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/application.yaml" CONTENT "${server_config}" @ONLY)
    file(COPY modules/system/mapper DESTINATION "${CMAKE_CURRENT_BINARY_DIR}")
    file(GLOB migration_files CONFIGURE_DEPENDS RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}" "migrations/*.sql")
    foreach(migration IN LISTS migration_files)
        configure_file("${migration}" "${migration}" COPYONLY)
    endforeach()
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
