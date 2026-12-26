module cnetboot.bootstrap.modules;

import std;
import cnetmod.application;
import cnetmod.core.log;
import cnetboot.ai.controller.llm_routes;
import cnetboot.ai.service.llm_service;
import cnetboot.ai.service.metered_llm_service;
import cnetboot.ai.service.model.composed_llm_service;
import cnetboot.framework.config.llm_settings;
import cnetboot.framework.saas.gas_meter;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.tenant;
import cnetboot.framework.web.openapi;

namespace cnetboot::bootstrap {
namespace {

namespace app = cnetmod::application;
namespace ai = cnetboot::ai;
namespace config = cnetboot::framework::config;
namespace saas = cnetboot::framework::saas;
namespace tenant_ctx = cnetboot::framework::tenant;
namespace web = cnetboot::framework::web;

} // namespace

auto ai_module::name() const -> std::string_view { return "ai"; }

void ai_module::configure_options(app::options_registry& options)
{
    options.section<config::llm_options>(std::string{config::llm_section_name})
        .validate(config::validate_llm_options);
}

auto ai_module::register_components(app::registration_context& context)
    -> std::expected<void, std::string>
{
    auto& di = context.components;
    const auto options = context.options.current<config::llm_options>(config::llm_section_name);
    auto directory = config::resolve_llm_directory(*options, context.configuration.services);
    if (!directory)
        return std::unexpected{std::move(directory.error())};

    ai::add_llm_models(di, *directory);
    auto snapshot = std::make_shared<config::llm_directory>(std::move(*directory));
    di.instance(snapshot);

    di.singleton<ai::llm_service>(
        [snapshot](app::component_resolver& r) -> std::shared_ptr<ai::llm_service> {
            auto raw = ai::make_llm_service(r, *snapshot);
            const auto tenant_opts =
                r.get<app::options_monitor<tenant_ctx::tenant_options>>("tenant").current();
            auto metered = std::make_shared<ai::metered_llm_service>(
                std::move(raw),
                r.shared<saas::tenant_capsule_store>(),
                r.shared<saas::gas_bank>(),
                ai::metered_llm_options{
                    .default_tenant = tenant_opts->default_tenant,
                    .strict_tenant_capsule = false,
                });
            logger::info{"llm configured={} providers={} default={} metered=true",
                         metered->configured(), snapshot->providers.size(),
                         snapshot->default_provider};
            return metered;
        });

    return {};
}

auto ai_module::compose(app::composition_context& context)
    -> std::expected<void, std::string>
{
    auto& di = context.components;
    ai::declare_llm_routes(
        context.routes,
        di.shared<config::llm_directory>(),
        di.shared<web::openapi_builder>());
    return {};
}

void ai_module::declare_offline_contract(const offline_contract_context& context) const
{
    ai::declare_llm_routes(
        context.routes,
        std::make_shared<config::llm_directory>(),
        context.openapi);
}

} // namespace cnetboot::bootstrap
