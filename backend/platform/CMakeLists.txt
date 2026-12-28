# SaaS Platform Layer organized into 4 independently linkable capability domains
# with ZERO cross-domain transitive dependencies:
#   - cnetboot::platform_metering      : gas meter, Redis gas bank, MySQL gas ledger
#   - cnetboot::platform_organization  : dual-axis hierarchy ORM bridge
#   - cnetboot::platform_eventing      : event spine, async jobs, real-time hub
#   - cnetboot::platform_tenancy       : lifecycle, access scope, capsule sync, SQL debug
# Strictly layered ABOVE the technical kernel (backend/framework); the kernel
# never depends on backend/platform.

cnetboot_module(platform_metering
    SOURCES
        metering/gas_meter.cpp
        metering/redis_gas_bank.cpp
        metering/mysql_gas_ledger.cpp
    MODULES
        metering/gas_meter.cppm
        metering/redis_gas_bank.cppm
        metering/mysql_gas_ledger.cppm
    CNETMOD
        cnetmod::application
        cnetmod::orm
        cnetmod::redis
    DEPENDS
        cnetboot::framework_core
        cnetboot::framework_infra)

cnetboot_module(platform_organization
    MODULES
        organization/hierarchy_orm_bridge.cppm
    CNETMOD
        cnetmod::orm
    DEPENDS
        cnetboot::framework_core)

cnetboot_module(platform_tenancy
    SOURCES
        tenancy/access_scope.cpp
        tenancy/tenant_lifecycle.cpp
        tenancy/mysql_saas_store.cpp
    MODULES
        tenancy/access_scope.cppm
        tenancy/tenant_lifecycle.cppm
        tenancy/saas_records.cppm
        tenancy/mysql_saas_store.cppm
        tenancy/sql_debug.cppm
    CNETMOD
        cnetmod::application
        cnetmod::mysql
        cnetmod::orm
    DEPENDS
        cnetboot::framework_core
        cnetboot::framework_infra)

cnetboot_module(platform_eventing
    SOURCES
        eventing/event_spine.cpp
        eventing/async_job.cpp
        eventing/realtime_hub.cpp
    MODULES
        eventing/event_spine.cppm
        eventing/async_job.cppm
        eventing/realtime_hub.cppm
    DEPENDS
        cnetboot::framework_core)

# Umbrella targets preserved for convenience and backward compatibility.
add_library(cnetboot_platform_core INTERFACE)
add_library(cnetboot::platform_core ALIAS cnetboot_platform_core)
target_link_libraries(cnetboot_platform_core INTERFACE
    cnetboot::platform_tenancy
    cnetboot::platform_metering
    cnetboot::platform_eventing)

add_library(cnetboot_platform_infra INTERFACE)
add_library(cnetboot::platform_infra ALIAS cnetboot_platform_infra)
target_link_libraries(cnetboot_platform_infra INTERFACE
    cnetboot::platform_tenancy
    cnetboot::platform_metering
    cnetboot::platform_organization)

add_library(cnetboot_platform INTERFACE)
add_library(cnetboot::platform ALIAS cnetboot_platform)
target_link_libraries(cnetboot_platform INTERFACE
    cnetboot::platform_tenancy
    cnetboot::platform_metering
    cnetboot::platform_organization
    cnetboot::platform_eventing)
