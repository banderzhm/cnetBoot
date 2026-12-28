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
        saas/gas_meter.cpp
        saas/access_scope.cpp
        saas/hierarchy_scope.cpp
        saas/tenant_lifecycle.cpp
        saas/event_spine.cpp
        saas/async_job.cpp
        saas/realtime_hub.cpp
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
        feature_flags/feature_flags.cppm
        saas/tenant_capsule.cppm
        saas/gas_meter.cppm
        saas/graceful_drain.cppm
        saas/access_scope.cppm
        saas/hierarchy_scope.cppm
        saas/tenant_lifecycle.cppm
        saas/event_spine.cppm
        saas/async_job.cppm
        saas/realtime_hub.cppm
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
        migration/mysql_migration_executor.cpp
        mq/message_queue.cpp
        outbox/mysql_outbox_store.cpp
        scheduler/job_scheduler.cpp
        saas/redis_gas_bank.cpp
        saas/mysql_saas_store.cpp
        storage/s3_object_storage.cpp
        transaction/mysql_transaction_backend.cpp
    MODULES
        audit/audit_log.cppm
        audit/audit_record.cppm
        audit/mysql_audit_log.cppm
        config/llm_settings.cppm
        config/saas_settings.cppm
        concurrency/distributed_lock.cppm
        feature_flags/mysql_feature_flag_loader.cppm
        migration/mysql_migration_executor.cppm
        mq/message_queue.cppm
        outbox/mysql_outbox_store.cppm
        scheduler/job_scheduler.cppm
        saas/redis_gas_bank.cppm
        saas/saas_records.cppm
        saas/mysql_saas_store.cppm
        saas/hierarchy_orm_bridge.cppm
        saas/sql_debug.cppm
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
        web/api_router.cppm
        web/resource_firewall.cppm
        web/resource_engine.cppm
        web/test_client.cppm
        tenant/tenant_context.cppm
        health/readiness_probe.cppm
    CNETMOD cnetmod::http cnetmod::redis cnetmod::reflection
    DEPENDS cnetboot::framework_core)

# Tier 4: Authentication, RBAC authorization, and request principal binding.
cnetboot_module(security
    SOURCES
        health/preflight.cpp
        security/jwt_security.cpp
        security/authorization.cpp
        security/permission_sync.cpp
        security/request_identity.cpp
        security/secret_vault.cpp
    MODULES
        health/preflight.cppm
        security/current_user.cppm
        security/jwt_security.cppm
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
