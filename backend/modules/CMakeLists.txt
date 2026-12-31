# Business bounded contexts: system, ai, chat, billing, and tenant.

cnetboot_module(system
    SOURCES
        system/dto/inspection_dto.cpp
        system/mapper/mysql_department_access_mapper.cpp
        system/mapper/mysql_menu_mapper.cpp
        system/mapper/redis_login_attempt_mapper.cpp
        system/mapper/mysql_role_mapper.cpp
        system/mapper/detail/system_mapper_registry.cpp
        system/mapper/mysql_user_mapper.cpp
        system/service/account_registration.cpp
        system/service/auth_service.cpp
        system/service/auth_session.cpp
        system/service/department_service.cpp
        system/service/login_guard.cpp
        system/service/login_history_service.cpp
        system/service/permission_service.cpp
        system/service/role_service.cpp
        system/service/session_inspection_service.cpp
        system/service/system_inspection_service.cpp
        system/service/user_service.cpp
    MODULES
        system/domain/login_policy.cppm
        system/mapper/login_attempt_mapper.cppm
        system/mapper/role_mapper.cppm
        system/mapper/menu_mapper.cppm
        system/mapper/department_access_mapper.cppm
        system/domain/sys_dept.cppm
        system/domain/sys_login_history.cppm
        system/domain/sys_menu.cppm
        system/domain/sys_role.cppm
        system/domain/sys_role_dept.cppm
        system/domain/sys_role_menu.cppm
        system/domain/sys_user.cppm
        system/domain/sys_user_role.cppm
        system/domain/user_projection.cppm
        system/mapper/user_mapper.cppm
        system/dto/auth_dto.cppm
        system/dto/inspection_dto.cppm
        system/dto/role_dto.cppm
        system/dto/user_dto.cppm
        system/mapper/mysql_department_access_mapper.cppm
        system/mapper/detail/mapper_error.cppm
        system/mapper/mysql_menu_mapper.cppm
        system/mapper/redis_login_attempt_mapper.cppm
        system/mapper/mysql_role_mapper.cppm
        system/mapper/detail/system_mapper_registry.cppm
        system/mapper/mysql_user_mapper.cppm
        system/service/auth_service.cppm
        system/service/department_service.cppm
        system/service/login_guard.cppm
        system/service/login_history_service.cppm
        system/service/permission_service.cppm
        system/service/role_service.cppm
        system/service/service_failure.cppm
        system/service/session_inspection_service.cppm
        system/service/system_inspection_service.cppm
        system/service/user_service.cppm
    CNETMOD
        cnetmod::application
        cnetmod::redis
        cnetmod::orm
    DEPENDS
        cnetboot::framework_core
        cnetboot::framework_infra
        cnetboot::framework_web
        cnetboot::security)

cnetboot_module(system_web
    SOURCES
        system/controller/auth_controller.cpp
        system/controller/role_controller.cpp
        system/controller/system_inspection_controller.cpp
        system/controller/user_controller.cpp
    MODULES
        system/controller/auth_controller.cppm
        system/controller/role_controller.cppm
        system/controller/system_inspection_controller.cppm
        system/controller/user_controller.cppm
    CNETMOD cnetmod::http
    DEPENDS
        cnetboot::security
        cnetboot::system
        cnetboot::framework_core
        cnetboot::framework_infra
        cnetboot::framework_web)

cnetboot_module(ai
    SOURCES
        ai/service/composed_llm_service.cpp
        ai/service/llm_catalog.cpp
        ai/service/llm_service.cpp
        ai/service/provider_dialect.cpp
    MODULES
        ai/domain/llm_contract.cppm
        ai/dto/llm_dto.cppm
        ai/service/composed_llm_service.cppm
        ai/service/llm_catalog.cppm
        ai/service/llm_saas_guard.cppm
        ai/service/llm_service.cppm
        ai/service/metered_llm_service.cppm
        ai/service/provider_dialect.cppm
        ai/service/stream_bridge.cppm
    CNETMOD
        cnetmod::application
        cnetmod::openai
    DEPENDS
        cnetboot::framework_core
        cnetboot::framework_infra
        cnetboot::platform_metering)

cnetboot_module(ai_web
    SOURCES
        ai/controller/llm_controller.cpp
    MODULES
        ai/controller/llm_controller.cppm
    CNETMOD cnetmod::http
    DEPENDS
        cnetboot::ai
        cnetboot::framework_core
        cnetboot::framework_web)

cnetboot_module(chat
    SOURCES
        chat/domain/chat_domain.cpp
        chat/dto/chat_message_dto.cpp
        chat/dto/chat_session_dto.cpp
        chat/mapper/mysql_chat_mapper.cpp
        chat/service/chat_context.cpp
        chat/service/chat_service.cpp
        chat/service/chat_turn.cpp
    MODULES
        chat/domain/chat_domain.cppm
        chat/domain/chat_record.cppm
        chat/mapper/chat_mapper.cppm
        chat/dto/chat_message_dto.cppm
        chat/dto/chat_session_dto.cppm
        chat/mapper/mysql_chat_mapper.cppm
        chat/service/chat_service.cppm
    CNETMOD
        cnetmod::application
        cnetmod::orm
    DEPENDS
        cnetboot::framework_core
        cnetboot::framework_infra
        cnetboot::ai)

cnetboot_module(chat_web
    SOURCES
        chat/controller/chat_message_controller.cpp
        chat/controller/chat_route_bindings.cpp
    MODULES
        chat/controller/chat_controller.cppm
        chat/controller/chat_message_controller.cppm
        chat/controller/chat_route_context.cppm
    CNETMOD cnetmod::http
    DEPENDS
        cnetboot::chat
        cnetboot::framework_core
        cnetboot::framework_web
        cnetboot::security)

cnetboot_module(billing
    SOURCES
        billing/domain/money_ledger.cpp
        billing/domain/settlement.cpp
        billing/mapper/billing_mapper.cpp
        billing/mapper/billing_read_mapper.cpp
        billing/mapper/checkout_mapper.cpp
        billing/mapper/refund_mapper.cpp
        billing/mapper/settlement_write_mapper.cpp
        billing/service/billing_service.cpp
        billing/service/payment_rail.cpp
        billing/service/providers/alipay_rail.cpp
        billing/service/providers/stripe_rail.cpp
        billing/service/providers/wechat_pay_rail.cpp
        billing/service/settlement/checkout.cpp
        billing/service/settlement/refund.cpp
        billing/service/settlement/reconciliation.cpp
        billing/service/settlement/settlement_engine.cpp
        billing/service/settlement/commit.cpp
        billing/service/settlement/cache.cpp
    MODULES
        billing/domain/billing_records.cppm
        billing/domain/money_ledger.cppm
        billing/domain/payment.cppm
        billing/domain/settlement.cppm
        billing/mapper/settlement_mapper.cppm
        billing/dto/checkout_dto.cppm
        billing/dto/invoice_dto.cppm
        billing/dto/refund_dto.cppm
        billing/dto/settlement_dto.cppm
        billing/mapper/billing_mapper.cppm
        billing/mapper/detail/transaction_parameters.cppm
        billing/service/billing_service.cppm
        billing/service/payment_rail.cppm
        billing/service/providers/payment_rails.cppm
        billing/service/settlement/settlement_engine.cppm
    CNETMOD
        cnetmod::application
        cnetmod::mysql
        cnetmod::orm
    DEPENDS
        cnetboot::framework_core
        cnetboot::framework_infra
        cnetboot::framework_web
        cnetboot::platform_tenancy
        cnetboot::platform_metering
        cnetboot::platform_eventing)

cnetboot_module(billing_web
    SOURCES
        billing/controller/billing_controller.cpp
        billing/controller/checkout_controller.cpp
        billing/controller/invoice_controller.cpp
        billing/controller/refund_controller.cpp
    MODULES
        billing/controller/billing_controller.cppm
        billing/controller/checkout_controller.cppm
        billing/controller/invoice_controller.cppm
        billing/controller/refund_controller.cppm
    CNETMOD cnetmod::http
    DEPENDS
        cnetboot::billing
        cnetboot::security
        cnetboot::framework_core
        cnetboot::framework_web)

cnetboot_module(tenant
    SOURCES
        tenant/mapper/tenant_mapper.cpp
        tenant/service/api_key_service.cpp
        tenant/service/file_service.cpp
        tenant/service/oidc_auth_service.cpp
        tenant/service/tenant_hydrator.cpp
        tenant/service/webhook_resource_service.cpp
        tenant/service/webhook_resource_store.cpp
        tenant/service/webhook_service.cpp
    MODULES
        tenant/mapper/api_key_mapper.cppm
        tenant/mapper/invite_mapper.cppm
        tenant/mapper/webhook_mapper.cppm
        tenant/mapper/tenant_snapshot_mapper.cppm
        tenant/domain/tenant_record.cppm
        tenant/dto/api_key_dto.cppm
        tenant/dto/file_dto.cppm
        tenant/dto/job_dto.cppm
        tenant/dto/oidc_dto.cppm
        tenant/dto/tenant_control_dto.cppm
        tenant/dto/webhook_dto.cppm
        tenant/dto/workspace_dto.cppm
        tenant/mapper/tenant_mapper.cppm
        tenant/service/api_key_service.cppm
        tenant/service/file_service.cppm
        tenant/service/job_service.cppm
        tenant/service/oidc_auth_service.cppm
        tenant/service/tenant_hydrator.cppm
        tenant/service/tenant_lifecycle_service.cppm
        tenant/service/webhook_resource_service.cppm
        tenant/service/webhook_resource_store.cppm
        tenant/service/webhook_service.cppm
        tenant/service/workspace_service.cppm
    CNETMOD
        cnetmod::application
        cnetmod::orm
    DEPENDS
        cnetboot::security
        cnetboot::framework_core
        cnetboot::framework_web
        cnetboot::platform_tenancy
        cnetboot::platform_eventing)

cnetboot_module(tenant_web
    SOURCES
        tenant/controller/api_key_auth_middleware.cpp
        tenant/controller/api_key_controller.cpp
        tenant/controller/file_controller.cpp
        tenant/controller/job_controller.cpp
        tenant/controller/oidc_auth_controller.cpp
        tenant/controller/tenant_control_controller.cpp
        tenant/controller/webhook_controller.cpp
        tenant/controller/workspace_controller.cpp
    MODULES
        tenant/controller/api_key_auth_middleware.cppm
        tenant/controller/api_key_controller.cppm
        tenant/controller/file_controller.cppm
        tenant/controller/job_controller.cppm
        tenant/controller/oidc_auth_controller.cppm
        tenant/controller/tenant_control_controller.cppm
        tenant/controller/webhook_controller.cppm
        tenant/controller/workspace_controller.cppm
    CNETMOD cnetmod::http
    DEPENDS
        cnetboot::tenant
        cnetboot::security
        cnetboot::framework_core
        cnetboot::framework_web)

# Check the actual targets, including their C++ module file sets. New source
# files must participate in the build even when no existing unit imports them.
file(GLOB business_units CONFIGURE_DEPENDS RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}"
    "*/*/*.cpp" "*/*/*.cppm" "*/mapper/detail/*.cpp" "*/mapper/detail/*.cppm")
foreach(unit IN LISTS business_units)
    string(REGEX MATCH "^[^/]+" context "${unit}")
    set(owner "cnetboot_${context}")
    if(unit MATCHES "/controller/")
        string(APPEND owner "_web")
    endif()
    if(unit MATCHES "[.]cppm$")
        get_target_property(registered ${owner} CXX_MODULE_SET)
    else()
        get_target_property(registered ${owner} SOURCES)
    endif()
    if(NOT unit IN_LIST registered AND NOT "${CMAKE_CURRENT_SOURCE_DIR}/${unit}" IN_LIST registered)
        message(FATAL_ERROR "Register ${unit} in ${owner}")
    endif()
endforeach()

cnetboot_embed_mapper(cnetboot_billing billing/mapper/CheckoutMapper.xml)
cnetboot_embed_mapper(cnetboot_billing billing/mapper/SettlementMapper.xml)
cnetboot_embed_mapper(cnetboot_billing billing/mapper/RefundMapper.xml)
cnetboot_embed_mapper(cnetboot_billing billing/mapper/BillingReadMapper.xml)
