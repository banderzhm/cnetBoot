
module cnetboot.bootstrap.modules;

import std;
import cnetmod.application;
import cnetmod.orm;
import cnetmod.protocol.http;
import cnetboot.chat.controller.chat_route_context;
import cnetboot.chat.controller.chat_routes;
import cnetboot.chat.mapper.chat_mapper;
import cnetboot.chat.domain.chat_record;
import cnetboot.chat.service.chat_service;
import cnetboot.chat.service.chat_service_factory;
import cnetboot.framework.audit;
import cnetboot.framework.error;
import cnetboot.ai.service.llm_service;
import cnetboot.framework.web.openapi;

namespace cnetboot::bootstrap {
namespace {

namespace application = cnetmod::application;
namespace chat = cnetboot::chat;
using error_code = cnetboot::framework::error::error_code;

class chat_service_resolver_fn
{
public:
  chat_service_resolver_fn(
      application::repository_factory<chat::chat_session_record>& sessions,
      application::repository_factory<chat::chat_message_record>& messages,
      std::shared_ptr<chat::chat_service_factory> services) noexcept
      : sessions_{&sessions}, messages_{&messages}, services_{std::move(services)}
  {
  }

  [[nodiscard]] auto operator()(
      const cnetmod::http::request_context& request) const
      -> std::expected<std::unique_ptr<chat::chat_service_scope>, error_code>
  {
    auto sessions = sessions_->for_request(request);
    auto messages = messages_->for_request(request);
    if (!sessions || !messages)
      return std::unexpected{error_code::system_internal_error};
    return services_->make(std::move(*sessions), std::move(*messages));
  }

private:
  application::repository_factory<chat::chat_session_record>* sessions_;
  application::repository_factory<chat::chat_message_record>* messages_;
  std::shared_ptr<chat::chat_service_factory> services_;
};

} // namespace

auto chat_module::name() const -> std::string_view { return "chat"; }

void chat_module::configure_options(application::options_registry &options) {
  options.section<chat::chat_options>("chat").validate(
      [](const chat::chat_options &value) -> std::expected<void, std::string> {
        if (value.history_limit == 0)
          return std::unexpected{"history_limit must be greater than 0"};
        if (value.token_budget < 256)
          return std::unexpected{"token_budget must be at least 256"};
        if (value.max_tokens <= 0)
          return std::unexpected{"max_tokens must be greater than 0"};
        return {};
      });
}

auto chat_module::register_components(
    application::registration_context &context)
    -> std::expected<void, std::string> {
  const auto options = context.options.current<chat::chat_options>("chat");
  application::add_repository<chat::chat_session_record>(context.components,
                                                         soft_deleted_source());
  application::add_repository<chat::chat_message_record>(context.components,
                                                         soft_deleted_source());
  context.components.singleton<chat::chat_service_factory>(
      [options](application::component_resolver &resolver) {
        return std::make_shared<chat::chat_service_factory>(
            resolver.shared<cnetmod::orm::mapper_registry>(business_statements),
            resolver.get<cnetboot::ai::llm_service>(),
            resolver.get<cnetboot::framework::audit_log_service>(), *options);
      });
  return {};
}

auto chat_module::compose(application::composition_context &context)
    -> std::expected<void, std::string> {
  const auto registry = context.components.shared<cnetmod::orm::mapper_registry>(business_statements);
  if (auto valid = chat::validate_chat_mapper_registry(*registry); !valid)
    return std::unexpected{valid.error()};
  chat::declare_chat_routes(
      context.routes,
      chat_service_resolver_fn{
          context.components.get<application::repository_factory<
              chat::chat_session_record>>(),
          context.components.get<application::repository_factory<
              chat::chat_message_record>>(),
          context.components.shared<chat::chat_service_factory>()},
      context.components.shared<cnetboot::framework::web::openapi_builder>());
  return {};
}

void chat_module::declare_offline_contract(
    const offline_contract_context &context) const {
  chat::declare_chat_routes(
      context.routes,
      [](const cnetmod::http::request_context &)
          -> std::expected<std::unique_ptr<chat::chat_service_scope>,
                           cnetboot::framework::error::error_code> {
        return std::unexpected{
            cnetboot::framework::error::error_code::upstream_unavailable};
      },
      context.openapi);
}

} // namespace cnetboot::bootstrap
