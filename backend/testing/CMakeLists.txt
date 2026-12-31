# Unit, contract, and component tests for cnetBoot.

add_executable(cnetboot_request_principal_test request_principal.cpp)
target_link_libraries(cnetboot_request_principal_test PRIVATE
    cnetmod::runtime cnetmod::http cnetboot::security)
add_test(NAME cnetboot_request_principal COMMAND cnetboot_request_principal_test)

add_executable(cnetboot_system_mapper_test system_mapper_registry.cpp)
target_link_libraries(cnetboot_system_mapper_test PRIVATE cnetmod::orm)
add_test(NAME cnetboot_system_mapper_registry
    COMMAND cnetboot_system_mapper_test "${CMAKE_BINARY_DIR}/mapper")

add_executable(cnetboot_authorization_snapshot_test authorization_snapshot.cpp)
target_link_libraries(cnetboot_authorization_snapshot_test PRIVATE
    cnetmod::runtime cnetmod::orm cnetboot::system)
add_test(NAME cnetboot_authorization_snapshot COMMAND cnetboot_authorization_snapshot_test)

set(CNETBOOT_UNIT_TESTS
    framework_query
    framework_error_registry
    framework_error_contract
    framework_pagination
    framework_route_contract
    framework_wire_dto
    framework_rpc_client
    framework_rpc_codec_bench
    framework_jwt
    framework_sse_frames
    framework_rate_limit
    framework_typed_response
    framework_migration
    framework_concurrency_idempotency
    framework_outbox_scheduler_platform
    framework_saas_gas_metering
    framework_saas_commercial_suite
    framework_saas_platform_spine
    framework_saas_production_adapters
    framework_billing_clearinghouse
    framework_production_wiring
    identity_sessions
    chat_delivery
    llm_provider_selection)
foreach(name IN LISTS CNETBOOT_UNIT_TESTS)
    add_executable(cnetboot_${name}_test ${name}.cpp)
    add_test(NAME cnetboot_${name} COMMAND cnetboot_${name}_test)
endforeach()

target_link_libraries(cnetboot_framework_query_test PRIVATE cnetboot::framework_web)
target_link_libraries(cnetboot_framework_error_registry_test PRIVATE cnetboot::framework_web)
target_link_libraries(cnetboot_framework_error_contract_test PRIVATE
    cnetmod::runtime cnetmod::application cnetboot::framework_core)
target_link_libraries(cnetboot_framework_pagination_test PRIVATE cnetboot::framework_core)
target_link_libraries(cnetboot_framework_rpc_codec_bench_test PRIVATE
    cnetboot::framework_web cnetboot::system cnetboot::chat_web)
target_link_libraries(cnetboot_framework_rpc_client_test PRIVATE
    cnetmod::runtime cnetboot::framework_web cnetboot::ai)
if(CNETBOOT_ENABLE_GRPC AND TARGET cnetmod::grpc)
    target_compile_definitions(cnetboot_framework_rpc_client_test PRIVATE TEST_RPC=1)
endif()
target_link_libraries(cnetboot_framework_wire_dto_test PRIVATE
    cnetboot::framework_web cnetboot::system cnetboot::ai cnetboot::chat_web
    cnetboot::tenant cnetboot::billing)
target_link_libraries(cnetboot_framework_route_contract_test PRIVATE
    cnetmod::runtime cnetmod::http cnetboot::system_web cnetboot::ai cnetboot::ai_web cnetboot::chat_web)
target_link_libraries(cnetboot_framework_jwt_test PRIVATE cnetmod::runtime)
target_link_libraries(cnetboot_framework_sse_frames_test PRIVATE
    cnetmod::runtime cnetmod::http cnetboot::framework_web)
target_link_libraries(cnetboot_framework_rate_limit_test PRIVATE
    cnetmod::runtime cnetmod::http cnetboot::framework_web)
target_link_libraries(cnetboot_framework_typed_response_test PRIVATE
    cnetmod::runtime cnetmod::http cnetboot::framework_web)
target_link_libraries(cnetboot_framework_migration_test PRIVATE
    cnetmod::runtime cnetboot::framework_core)
target_link_libraries(cnetboot_framework_concurrency_idempotency_test PRIVATE
    cnetmod::runtime cnetmod::http cnetboot::framework_infra cnetboot::framework_web)
target_link_libraries(cnetboot_framework_outbox_scheduler_platform_test PRIVATE
    cnetmod::runtime cnetmod::http cnetboot::framework_core
    cnetboot::framework_infra cnetboot::framework_web)
target_link_libraries(cnetboot_identity_sessions_test PRIVATE
    cnetmod::runtime cnetmod::redis cnetboot::security cnetboot::system cnetboot::framework_web_redis)
target_link_libraries(cnetboot_chat_delivery_test PRIVATE
    cnetmod::runtime cnetboot::chat cnetboot::ai)
target_link_libraries(cnetboot_llm_provider_selection_test PRIVATE
    cnetmod::runtime cnetmod::application cnetmod::openai
    cnetboot::ai cnetboot::framework_infra)
target_link_libraries(cnetboot_framework_saas_gas_metering_test PRIVATE
    cnetmod::runtime cnetmod::application cnetmod::openai
    cnetboot::ai cnetboot::framework_core cnetboot::framework_infra cnetboot::platform)
target_link_libraries(cnetboot_framework_saas_commercial_suite_test PRIVATE
    cnetmod::runtime cnetboot::framework_core cnetboot::platform cnetboot::tenant)
target_link_libraries(cnetboot_framework_saas_platform_spine_test PRIVATE
    cnetmod::runtime cnetboot::framework_core cnetboot::framework_web cnetboot::platform cnetboot::tenant)
target_link_libraries(cnetboot_framework_saas_production_adapters_test PRIVATE
    cnetmod::runtime cnetmod::http cnetboot::framework_core
    cnetboot::framework_web cnetboot::security cnetboot::platform cnetboot::tenant cnetboot::tenant_web)
target_link_libraries(cnetboot_framework_billing_clearinghouse_test PRIVATE
    cnetmod::runtime cnetmod::http cnetboot::framework_core
    cnetboot::framework_web cnetboot::platform cnetboot::billing cnetboot::billing_web)
target_link_libraries(cnetboot_framework_production_wiring_test PRIVATE
    cnetmod::runtime cnetmod::http cnetboot::framework_core
    cnetboot::framework_infra cnetboot::framework_web cnetboot::platform cnetboot::ai
    cnetboot::billing cnetboot::billing_web cnetboot::tenant cnetboot::tenant_web)

add_executable(cnetboot_chat_mapper_registry_test chat_mapper_registry.cpp)
target_link_libraries(cnetboot_chat_mapper_registry_test PRIVATE
    cnetmod::orm cnetboot::chat)
add_test(NAME cnetboot_chat_mapper_registry
    COMMAND cnetboot_chat_mapper_registry_test "${CMAKE_BINARY_DIR}/mapper")

add_executable(cnetboot_mq_brokers_test mq_brokers.cpp)
target_link_libraries(cnetboot_mq_brokers_test PRIVATE
    cnetmod::runtime cnetboot::framework_core cnetboot::framework_infra)
add_test(NAME cnetboot_mq_brokers COMMAND cnetboot_mq_brokers_test)
set_tests_properties(cnetboot_mq_brokers PROPERTIES SKIP_RETURN_CODE 77)

add_executable(cnetboot_framework_overhead_bench_test framework_overhead_bench.cpp)
target_link_libraries(cnetboot_framework_overhead_bench_test PRIVATE
    cnetmod::runtime cnetmod::http cnetboot::kernel_bootstrap)
add_test(NAME cnetboot_framework_overhead_bench
    COMMAND cnetboot_framework_overhead_bench_test)

cnetboot_application(cnetboot_minimal_http_app_test
    SOURCES minimal_http_app.cpp
    MODULES http)
add_test(NAME cnetboot_minimal_http_app
    COMMAND cnetboot_minimal_http_app_test)

cnetboot_application(cnetboot_downstream_billing_app_test
    SOURCES downstream_billing_app.cpp
    MODULES billing)
add_test(NAME cnetboot_downstream_billing_app
    COMMAND cnetboot_downstream_billing_app_test)

add_executable(cnetboot_module_services_test module_services.cpp)
target_link_libraries(cnetboot_module_services_test PRIVATE cnetmod::runtime cnetboot::kernel_bootstrap)
add_test(NAME cnetboot_module_services COMMAND cnetboot_module_services_test)

add_executable(cnetboot_billing_mysql_tx_test billing_mysql_tx.cpp)
target_link_libraries(cnetboot_billing_mysql_tx_test PRIVATE
    cnetboot::security
    cnetmod::runtime cnetmod::application cnetmod::mysql cnetmod::orm
    cnetboot::framework_core cnetboot::framework_infra
    cnetboot::platform cnetboot::billing cnetboot::tenant)
add_test(NAME cnetboot_billing_mysql_tx
    COMMAND cnetboot_billing_mysql_tx_test "${CMAKE_SOURCE_DIR}/migrations")
set_tests_properties(cnetboot_billing_mysql_tx PROPERTIES
    SKIP_RETURN_CODE 77
    TIMEOUT 30)

set_tests_properties(cnetboot_framework_error_contract PROPERTIES
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
add_test(NAME cnetboot_framework_layering_boundaries
    COMMAND cnetboot_framework_layering_boundaries_test)
set_tests_properties(cnetboot_framework_layering_boundaries PROPERTIES
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
set_tests_properties(cnetboot_identity_sessions PROPERTIES SKIP_RETURN_CODE 77)

if(TARGET cnetboot_server)
    find_package(Python3 QUIET COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND)
        if(CNETBOOT_ENABLE_GRPC AND TARGET cnetmod::grpc)
            add_test(NAME cnetboot_rpc_deadlines
                COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/rpc_deadlines.py"
                    $<TARGET_FILE:cnetboot_framework_rpc_client_test>)
            set_tests_properties(cnetboot_rpc_deadlines PROPERTIES TIMEOUT 12
                ENVIRONMENT "NO_PROXY=localhost,127.0.0.1;no_proxy=localhost,127.0.0.1")
        endif()
        set(generator "${CMAKE_CURRENT_SOURCE_DIR}/../../script/new_module.py")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${generator}")
        file(SHA256 "${generator}" scaffold_hash)
        string(SUBSTRING "${scaffold_hash}" 0 12 scaffold_id)
        set(sample "${CMAKE_CURRENT_BINARY_DIR}/scaffold-${scaffold_id}")
        if(NOT EXISTS "${sample}/CMakeLists.txt")
            execute_process(COMMAND "${Python3_EXECUTABLE}" -B "${generator}" sample_extension --out "${sample}"
                COMMAND_ERROR_IS_FATAL ANY)
        endif()
        add_executable(cnetboot_extension_test "${sample}/main.cpp")
        target_sources(cnetboot_extension_test PRIVATE FILE_SET CXX_MODULES
            BASE_DIRS "${sample}" FILES
            "${sample}/modules/sample_extension/dto/echo_dto.cppm"
            "${sample}/modules/sample_extension/service/echo_service.cppm"
            "${sample}/modules/sample_extension/controller/echo_controller.cppm")
        target_link_libraries(cnetboot_extension_test PRIVATE cnetmod::runtime cnetboot::bootstrap)
        cnetboot_configure_profile("${CMAKE_CURRENT_BINARY_DIR}/sample_extension" kernel)
        target_compile_definitions(cnetboot_extension_test PRIVATE CNETBOOT_MODULE_SELF_TEST)
        add_test(NAME cnetboot_extension_self_test COMMAND cnetboot_extension_test --self-test)
        add_test(NAME cnetboot_extension_contract
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/extension_contract.py"
                $<TARGET_FILE:cnetboot_extension_test> "${CMAKE_CURRENT_BINARY_DIR}/sample_extension")
        if(CNETBOOT_SERVER_PROFILE MATCHES "^(saas|full)$")
            set(crud "${CMAKE_CURRENT_BINARY_DIR}/crud-${scaffold_id}")
            if(NOT EXISTS "${crud}/CMakeLists.txt")
                execute_process(COMMAND "${Python3_EXECUTABLE}" -B "${generator}" sample_crud --crud --out "${crud}"
                    COMMAND_ERROR_IS_FATAL ANY)
            endif()
            add_subdirectory("${crud}" "${CMAKE_CURRENT_BINARY_DIR}/crud-host")
            add_test(NAME cnetboot_crud_contract
                COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/crud_contract.py"
                    $<TARGET_FILE:sample_crud_server>)
        endif()
        add_test(NAME cnetboot_cli_contract
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/cli_contract.py"
                $<TARGET_FILE:cnetboot_server> "${CMAKE_BINARY_DIR}/application.yaml" "${CNETBOOT_SERVER_PROFILE}")
    endif()
endif()
