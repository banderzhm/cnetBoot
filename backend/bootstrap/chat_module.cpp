module cnetboot.bootstrap.chat;

import std;
import cnetmod.application;
import cnetmod.orm;
import cnetmod.protocol.http;
import cnetboot.chat.controller.chat_route_context;
import cnetboot.chat.controller.chat_controller;
import cnetboot.chat.mapper.chat_mapper;
import cnetboot.chat.domain.chat_record;
import cnetboot.chat.service.chat_service;
import cnetboot.chat.domain.chat_repository;
import cnetboot.framework.audit;
import cnetboot.framework.error;
import cnetboot.ai.service.llm_service;
import cnetboot.framework.web.openapi;

namespace cnetboot::bootstrap {
namespace {

namespace application = cnetmod::application;
namespace chat = cnetboot::chat;
using error_code = cnetboot::framework::error::error_code;

struct chat_service_resolver_fn
{
  application::repository_factory<chat::chat_session_record>& sessions;
  application::repository_factory<chat::chat_message_record>& messages;
  std::shared_ptr<const cnetmod::orm::mapper_registry> registry;
  cnetboot::ai::llm_service& llm;
  cnetboot::framework::audit_log_service& audit;
  chat::chat_options options;

  [[nodiscard]] auto operator()(const cnetmod::http::request_context& request) const
      -> std::expected<std::unique_ptr<chat::chat_service>, error_code>
  {
    auto session_rows = sessions.for_request(request);
    auto message_rows = messages.for_request(request);
    if (!session_rows || !message_rows)
      return std::unexpected{error_code::system_internal_error};
    auto repository = std::make_unique<chat::mysql_chat_mapper>(
        std::move(*session_rows), std::move(*message_rows), registry);
    return std::make_unique<chat::chat_service>(std::move(repository), llm, &audit, options);
  }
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
  context.components.singleton<chat_service_resolver_fn>(
      [options](application::component_resolver &resolver) {
        return std::make_shared<chat_service_resolver_fn>(
            resolver.get<application::repository_factory<chat::chat_session_record>>(),
            resolver.get<application::repository_factory<chat::chat_message_record>>(),
            resolver.shared<cnetmod::orm::mapper_registry>(business_statements),
            resolver.get<cnetboot::ai::llm_service>(),
            resolver.get<cnetboot::framework::audit_log_service>(), *options);
      });
  return {};
}

auto chat_module::prepare(application::composition_context &context)
    -> std::expected<void, std::string> {
  const auto registry = context.components.shared<cnetmod::orm::mapper_registry>(business_statements);
  if (auto valid = chat::validate_chat_mapper_registry(*registry); !valid)
    return std::unexpected{valid.error()};
  return {};
}

void chat_module::bind(module_builder& builder) const
{
    auto resolve = builder.request_factory([](const application::component_container& di) {
    return std::cref(di.get<chat_service_resolver_fn>());
  });
  chat::declare_chat_routes(builder.routes, std::move(resolve), builder.openapi);
}

} // namespace cnetboot::bootstrap
