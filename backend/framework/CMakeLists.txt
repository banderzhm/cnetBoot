# Reusable framework layers grouped into cohesive CMake targets by dependency tier.

# Tier 1: Pure runtime utilities (zero HTTP/Redis/ORM dependencies).
cnetboot_module(framework_core
    SOURCES
        error/error_code.cpp
        crypto.cpp
        time.cpp
        migration/schema_migrator.cpp
        outbox/outbox.cpp
        feature_flags/feature_flags.cpp
        saas/tenant_capsule.cpp
        saas/hierarchy_scope.cpp
        storage/object_storage.cpp
    MODULES
        db/transient_retry.cppm
        error/error_code.cppm
        crypto.cppm
        encoding.cppm
        pagination.cppm
        time.cppm
        migration/schema_migrator.cppm
        transaction/unit_of_work.cppm
        outbox/outbox.cppm
        concurrency/published_state.cppm
        concurrency/lease_renewal.cppm
        feature_flags/feature_flags.cppm
        concurrency/graceful_drain.cppm
        saas/tenant_capsule.cppm
        saas/hierarchy_scope.cppm
        storage/path_guard.cppm
        storage/object_storage.cppm
        cache/tiered_cache.cppm)

# Tier 2: Distributed infrastructure (MySQL, Redis, ORM, Application config/audit).
cnetboot_module(framework_infra
    SOURCES
        audit/mysql_audit_log.cpp
        config/llm_settings.cpp
        concurrency/distributed_lock.cpp
        feature_flags/mysql_feature_flag_loader.cpp
        integration/ip_geolocation.cpp
        migration/mysql_migration_executor.cpp
        mq/message_queue_factory.cpp
        mq/message_envelope.cpp
        mq/in_memory_queue.cpp
        mq/redis_stream_queue.cpp
        mq/amqp091_queue.cpp
        mq/amqp10_queue.cpp
        mq/kafka_queue.cpp
        mq/mqtt_queue.cpp
        outbox/mysql_outbox_store.cpp
        scheduler/job_scheduler.cpp
        storage/s3_object_storage.cpp
        transaction/mysql_transaction_backend.cpp
    MODULES
        audit/audit_log.cppm
        audit/audit_record.cppm
        audit/mysql_audit_log.cppm
        cache/redis_cache.cppm
        config/llm_settings.cppm
        config/saas_settings.cppm
        concurrency/distributed_lock.cppm
        db/sql_debug.cppm
        db/mysql_statements.cppm
        feature_flags/feature_flag_record.cppm
        feature_flags/mysql_feature_flag_loader.cppm
        integration/ip_geolocation.cppm
        migration/mysql_migration_executor.cppm
        mq/message_queue.cppm
        outbox/mysql_outbox_store.cppm
        scheduler/job_scheduler.cppm
        storage/s3_object_storage.cppm
        transaction/mysql_transaction_backend.cppm
    CNETMOD cnetmod::application cnetmod::mysql cnetmod::orm cnetmod::redis
    DEPENDS cnetboot::framework_core)

foreach(_mq_target IN ITEMS cnetmod::amqp091 cnetmod::amqp10 cnetmod::kafka cnetmod::mqtt)
    if(TARGET ${_mq_target})
        target_link_libraries(cnetboot_framework_infra PUBLIC ${_mq_target})
    endif()
endforeach()

# Tier 3: HTTP/Web middleware, tenant context, idempotency, rate limit, health probes.
cnetboot_module(framework_web
    SOURCES
        web/query.cpp
        web/file_transfer.cpp
        web/wire.cpp
        web/wire_protobuf.cpp
        web/wire_schema.cpp
        web/rpc_runtime.cpp
        web/error_response.cpp
        web/sse_stream.cpp
        web/response.cpp
        web/rate_limit.cpp
        web/idempotency.cpp
        web/validation.cpp
        web/openapi.cpp
        web/ts_sdk_emitter.cpp
        web/outbound_http_client.cpp
        tenant/tenant_context.cpp
        health/readiness_probe.cpp
    MODULES
        web/query.cppm
        web/file_transfer.cppm
        web/wire.cppm
        web/rpc_client.cppm
        web/error_response.cppm
        web/sse_stream.cppm
        web/route_handler.cppm
        web/response.cppm
        web/rate_limit.cppm
        web/idempotency.cppm
        web/validation.cppm
        web/schema_reflect.cppm
        web/openapi.cppm
        web/ts_sdk_emitter.cppm
        web/outbound_http_client.cppm
        web/route_contract.cppm
        web/resource_access.cppm
        web/api_router.cppm
        web/resource_firewall.cppm
        web/request_service.cppm
        web/service_action.cppm
        web/resource_engine.cppm
        web/resource_builder.cppm
        web/resource_crud.cppm
        web/resource_routes.cppm
        web/test_client.cppm
        tenant/tenant_context.cppm
        health/readiness_probe.cppm
    CNETMOD cnetmod::http cnetmod::reflection
    DEPENDS cnetboot::framework_core)

option(CNETBOOT_ENABLE_GRPC "Enable shared typed HTTP and gRPC endpoints" ON)
if(CNETBOOT_ENABLE_GRPC AND TARGET cnetmod::grpc)
    get_target_property(_grpc_flags cnetmod::grpc INTERFACE_COMPILE_DEFINITIONS)
    if(NOT "${_grpc_flags}" MATCHES "CNETMOD_GRPC_NATIVE_STREAMS=1" OR NOT "${_grpc_flags}" MATCHES "CNETMOD_GRPC_STREAM_DEADLINES=1")
        message(FATAL_ERROR "Native gRPC streams require a rebuilt cnetmod SDK at the pinned revision.")
    endif()
    target_link_libraries(cnetboot_framework_web PUBLIC cnetmod::grpc)
    target_compile_definitions(cnetboot_framework_web PRIVATE CNETBOOT_WITH_GRPC=1)
elseif(CNETBOOT_ENABLE_GRPC)
    message(FATAL_ERROR "Missing cnetmod::grpc. Install the pinned SDK or explicitly set CNETBOOT_ENABLE_GRPC=OFF.")
endif()

# Embed the last published field assignments without a runtime filesystem dependency.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS web/published.proto)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/web/published.proto" published_proto)
configure_file(web/wire_history.inc.in wire_history.inc @ONLY)
target_include_directories(cnetboot_framework_web PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")

# Optional Redis adapters for distributed HTTP rate limiting & idempotency.
cnetboot_module(framework_web_redis
    SOURCES
        web/redis_web_stores.cpp
    MODULES
        web/redis_web_stores.cppm
    CNETMOD cnetmod::redis
    DEPENDS cnetboot::framework_web)

# Tier 4: Authentication, RBAC authorization, and request principal binding.
cnetboot_module(security
    SOURCES
        health/preflight.cpp
        security/jwt_security.cpp
        security/jwt_session_store.cpp
        security/authorization.cpp
        security/permission_sync.cpp
        security/mysql_permission_store.cpp
        security/request_identity.cpp
        security/secret_vault.cpp
    MODULES
        health/preflight.cppm
        security/current_user.cppm
        security/jwt_security.cppm
        security/jwt_session_store.cppm
        security/authorization.cppm
        security/permission_sync.cppm
        security/request_identity.cppm
        security/secret_vault.cppm
        web/trace_debug.cppm
    CNETMOD
        cnetmod::application
        cnetmod::http
        cnetmod::redis
        cnetmod::orm
    DEPENDS
        cnetboot::framework_core
        cnetboot::framework_infra
        cnetboot::framework_web)

# Cohesive umbrella target for downstream apps consuming only the technical kernel.
add_library(cnetboot_kernel INTERFACE)
add_library(cnetboot::kernel ALIAS cnetboot_kernel)
target_link_libraries(cnetboot_kernel INTERFACE
    cnetboot::framework_core
    cnetboot::framework_infra
    cnetboot::framework_web
    cnetboot::security)

cnetboot_embed_mapper(cnetboot_framework_infra outbox/OutboxMapper.xml)
cnetboot_embed_mapper(cnetboot_framework_infra migration/MigrationMapper.xml)
cnetboot_embed_mapper(cnetboot_framework_infra migration/schema_history.sql)
cnetboot_embed_mapper(cnetboot_security security/PermissionMapper.xml)
