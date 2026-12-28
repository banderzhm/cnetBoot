# SaaS Platform Layer organized by commercial capability domain:
#   - tenancy/       : lifecycle, access scope, capsule sync, graceful drain, SQL debug
#   - metering/      : gas meter & Redis gas bank
#   - organization/  : dual-axis hierarchy ORM bridge
#   - eventing/      : event spine, async jobs, real-time hub
# Strictly layered ABOVE the technical kernel (backend/framework); the kernel
# never depends on backend/platform.

cnetboot_module(platform_core
    SOURCES
        tenancy/access_scope.cpp
        tenancy/tenant_lifecycle.cpp
        metering/gas_meter.cpp
        eventing/event_spine.cpp
        eventing/async_job.cpp
        eventing/realtime_hub.cpp
    MODULES
        tenancy/access_scope.cppm
        tenancy/tenant_lifecycle.cppm
        tenancy/graceful_drain.cppm
        metering/gas_meter.cppm
        eventing/event_spine.cppm
        eventing/async_job.cppm
        eventing/realtime_hub.cppm
    DEPENDS
        cnetboot::framework_core)

cnetboot_module(platform_infra
    SOURCES
        tenancy/mysql_saas_store.cpp
        metering/redis_gas_bank.cpp
    MODULES
        tenancy/saas_records.cppm
        tenancy/mysql_saas_store.cppm
        tenancy/sql_debug.cppm
        metering/redis_gas_bank.cppm
        organization/hierarchy_orm_bridge.cppm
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
