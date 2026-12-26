cmake_minimum_required(VERSION 3.30)
project(cnetboot VERSION 0.1.0 LANGUAGES CXX)

include(CTest)
include(cmake/Toolchain.cmake)

find_package(cnetmod 2 CONFIG REQUIRED)

add_subdirectory(framework)
add_subdirectory(modules)

add_executable(cnetboot_server
    bootstrap/main.cpp
    bootstrap/application.cpp
    bootstrap/platform_module.cpp
    bootstrap/tenant_module.cpp
    bootstrap/billing_module.cpp
    bootstrap/identity_module.cpp
    bootstrap/ai_module.cpp
    bootstrap/chat_module.cpp)
target_sources(cnetboot_server PRIVATE
    FILE_SET CXX_MODULES
    BASE_DIRS "${CMAKE_CURRENT_SOURCE_DIR}"
    FILES bootstrap/modules.cppm bootstrap/application.cppm)
target_link_libraries(cnetboot_server PRIVATE
    cnetmod::runtime
    cnetmod::application
    cnetmod::http
    cnetmod::mysql
    cnetmod::redis
    cnetmod::orm
    cnetmod::openai
    cnetboot::framework_core
    cnetboot::framework_infra
    cnetboot::framework_web
    cnetboot::security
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

if(CNETBOOT_STRIP_RELEASE AND UNIX AND NOT MSVC)
    if(APPLE)
        target_link_options(cnetboot_server PRIVATE
            $<$<OR:$<CONFIG:Release>,$<CONFIG:MinSizeRel>>:-Wl,-S,-x>)
    else()
        target_link_options(cnetboot_server PRIVATE
            $<$<OR:$<CONFIG:Release>,$<CONFIG:MinSizeRel>>:-Wl,--strip-all>)
    endif()
endif()

configure_file(config/application.yaml application.yaml COPYONLY)
file(COPY modules/system/mapper DESTINATION "${CMAKE_CURRENT_BINARY_DIR}")
file(COPY migrations DESTINATION "${CMAKE_CURRENT_BINARY_DIR}")
configure_file(modules/chat/mapper/ChatMapper.xml mapper/ChatMapper.xml COPYONLY)
configure_file(modules/billing/mapper/BillingMapper.xml mapper/BillingMapper.xml COPYONLY)
configure_file(modules/tenant/mapper/TenantMapper.xml mapper/TenantMapper.xml COPYONLY)

option(CNETBOOT_RUN_ARCHITECTURE_GATE
    "Run architecture layering gate automatically on default ALL builds" ON)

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
