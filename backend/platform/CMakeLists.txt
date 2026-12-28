# SaaS Platform Layer: commercial tenancy, metering, lifecycle, eventing,
# real-time hub, and dual-axis hierarchy ORM bridge.
# Strictly layered ABOVE the technical kernel (backend/framework); the kernel
# never depends on backend/platform.

cnetboot_module(platform_core
    SOURCES
        saas/gas_meter.cpp
        saas/access_scope.cpp
        saas/tenant_lifecycle.cpp
        saas/event_spine.cpp
        saas/async_job.cpp
        saas/realtime_hub.cpp
    MODULES
        saas/gas_meter.cppm
        saas/access_scope.cppm
        saas/tenant_lifecycle.cppm
        saas/event_spine.cppm
        saas/async_job.cppm
        saas/realtime_hub.cppm
        saas/graceful_drain.cppm
    DEPENDS
        cnetboot::framework_core)

cnetboot_module(platform_infra
    SOURCES
        saas/redis_gas_bank.cpp
        saas/mysql_saas_store.cpp
    MODULES
        saas/redis_gas_bank.cppm
        saas/saas_records.cppm
        saas/mysql_saas_store.cppm
        saas/hierarchy_orm_bridge.cppm
        saas/sql_debug.cppm
    CNETMOD
        cnetmod::application
        cnetmod::mysql
        cnetmod::orm
        cnetmod::redis
    DEPENDS
        cnetboot::framework_core
        cnetboot::framework_infra
        cnetboot::platform_core)

add_library(cnetboot_platform INTERFACE)
add_library(cnetboot::platform ALIAS cnetboot_platform)
target_link_libraries(cnetboot_platform INTERFACE
    cnetboot::platform_core
    cnetboot::platform_infra)
