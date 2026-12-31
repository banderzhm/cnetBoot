import std;
import cnetboot.framework.web.request_service;
import cnetboot.framework.error;
import cnetboot.framework.web.resource_engine;
import cnetboot.framework.web.api_router;
import cnetboot.system.service.auth_service;
import cnetboot.system.service.permission_service;
import cnetboot.chat.service.chat_service;
import cnetboot.framework.web.openapi;
import cnetboot.framework.web.wire;
import cnetmod.protocol.http;
import cnetboot.chat.controller.chat_route_context;
import cnetboot.chat.controller.chat_controller;
import cnetboot.framework.config.llm_settings;
import cnetboot.ai.controller.llm_controller;
import cnetboot.system.controller.auth_controller;

namespace {

enum class access_kind
{
    authenticated,
    anonymous,
    optional,
    permission,
};

struct route_expectation
{
    cnetmod::http::http_method method;
    std::string_view path;
    access_kind access;
    std::string_view permission;
};

[[nodiscard]] auto find_endpoint(
    const cnetmod::http::router& routes,
    cnetmod::http::http_method method,
    std::string_view path) -> std::shared_ptr<const cnetmod::http::endpoint>
{
    for (const auto& endpoint : routes.endpoints())
        if (endpoint->method == method && endpoint->pattern == path)
            return endpoint;
    return {};
}

[[nodiscard]] auto matches_access(
    const cnetmod::http::endpoint& endpoint,
    const route_expectation& expected) -> bool
{
    const auto anonymous = endpoint.metadata.contains<cnetmod::http::allow_anonymous>();
    const auto optional = endpoint.metadata.contains<cnetmod::http::optional_authentication>();
    const auto* permissions = endpoint.metadata.find<cnetmod::http::required_permissions>();

    switch (expected.access)
    {
        case access_kind::authenticated:
            return !anonymous && !optional && permissions == nullptr;
        case access_kind::anonymous:
            return anonymous && !optional && permissions == nullptr;
        case access_kind::optional:
            return !anonymous && optional && permissions == nullptr;
        case access_kind::permission:
            return !anonymous && !optional && permissions != nullptr && permissions->all_of.size() == 1 &&
                permissions->all_of.front() == expected.permission && permissions->any_of.empty();
    }
    return false;
}

} // namespace

auto main() -> int
{
    cnetmod::http::router routes;

    namespace web = cnetboot::framework::web;
    cnetboot::system::bind_auth(web::service_api<cnetboot::system::auth_service>::offline(routes), {});
    cnetboot::system::bind_permissions(
        web::service_api<cnetboot::system::permission_service>::offline(routes));
    cnetboot::ai::bind_llm(
        web::service_api<const cnetboot::framework::config::llm_directory>::offline(routes));
    using chat_api = web::service_api<cnetboot::chat::chat_service>;
    using chat_factory = web::request_factory<
        decltype([](const cnetmod::http::request_context&) -> std::expected<std::unique_ptr<cnetboot::chat::chat_service>, cnetboot::framework::error::error_code> {
            return std::unexpected{cnetboot::framework::error::error_code::upstream_unavailable};
        })>;
    // Live registration rejects a missing factory. Offline registration must
    // expose exactly the same routes without creating a chat service.
    try
    {
        cnetmod::http::router invalid;
        cnetboot::chat::bind_chat(chat_api::scoped(web::api_router{invalid}, chat_factory{nullptr}));
        return 1;
    }
    catch (const std::invalid_argument&)
    {}
    cnetboot::chat::bind_chat(chat_api::scoped(web::api_router{routes}, chat_factory::offline()));

    using enum cnetmod::http::http_method;
    std::vector<route_expectation> expected{
        {GET, "/api/system/users/:id/authorization", access_kind::authenticated, {}},
        {POST, "/api/auth/register", access_kind::anonymous, {}},
        {POST, "/api/auth/claim-guest", access_kind::authenticated, {}},
        {POST, "/api/auth/login", access_kind::anonymous, {}},
        {POST, "/api/auth/refresh", access_kind::optional, {}},
        {POST, "/api/auth/logout", access_kind::authenticated, {}},
        {GET, "/api/v1/llm/providers", access_kind::anonymous, {}},
        {POST, "/api/v1/chat/sessions", access_kind::permission, "chat:session:create"},
        {GET, "/api/v1/chat/sessions", access_kind::permission, "chat:session:list"},
        {GET, "/api/v1/chat/sessions/:id", access_kind::permission, "chat:session:list"},
        {PATCH, "/api/v1/chat/sessions/:id", access_kind::permission, "chat:session:update"},
        {DELETE_, "/api/v1/chat/sessions/:id", access_kind::permission, "chat:session:delete"},
        {GET, "/api/v1/chat/sessions/:id/messages", access_kind::permission, "chat:session:list"},
        {POST, "/api/v1/chat/sessions/:id/messages", access_kind::permission, "chat:message:send"},
    };

    namespace wire = cnetboot::framework::web::wire;
    if (wire::enabled())
    {
        expected.push_back(
            {POST, "/cnetboot.v1.SystemService/GetUserAuthorization", access_kind::authenticated, {}});
        expected.push_back({POST, "/cnetboot.v1.AuthService/Login", access_kind::anonymous, {}});
        expected.push_back({POST, "/cnetboot.v1.AuthService/Register", access_kind::anonymous, {}});
        expected.push_back({POST, "/cnetboot.v1.AuthService/ClaimGuest", access_kind::authenticated, {}});
        expected.push_back({POST, "/cnetboot.v1.AuthService/Refresh", access_kind::optional, {}});
        expected.push_back({POST, "/cnetboot.v1.AuthService/Logout", access_kind::authenticated, {}});
        expected.push_back({POST, "/cnetboot.v1.AiService/ListLlmProviders", access_kind::anonymous, {}});
        for (auto method :
            {"CreateChatSession",
                "ListChatSessions",
                "GetChatSession",
                "UpdateChatSession",
                "DeleteChatSession",
                "ListChatMessages"})
        {
            const auto alias = find_endpoint(
                routes,
                POST,
                std::string("/cnetboot.v1.ChatService/") + method);
            if (!alias)
                return 7;
            auto binding = alias->metadata.find<wire::contract>();
            if (!binding)
                return 8;
            auto verb = std::string_view{method}.starts_with("Create") ? POST
                : std::string_view{method}.starts_with("Update")       ? PATCH
                : std::string_view{method}.starts_with("Delete")       ? DELETE_
                                                                       : GET;
            auto original = std::ranges::find_if(expected, [&](const auto& item) {
                return item.path == binding->http_path && item.method == verb;
            });
            if (original == expected.end())
                return 9;
            expected.push_back({POST, alias->pattern, original->access, original->permission});
        }
        auto unary = expected;
        for (const auto& route : unary)
        {
            if (!route.path.starts_with("/cnetboot.v1."))
                continue;
            auto method = find_endpoint(routes, POST, route.path);
            if (!method)
                return 5;
            const auto* contract = method->metadata.find<wire::contract>();
            if (!contract || contract->rpc_path != route.path ||
                !std::ranges::any_of(expected, [&](auto& item) {
                    return item.path == contract->http_path;
                }))
                return 6;
            auto path = wire::stream_name(route.path);
            if (!path.empty())
            {
                auto stream = find_endpoint(routes, POST, path);
                if (!stream)
                    return 10;
                expected.push_back({POST, stream->pattern, route.access, route.permission});
            }
        }
    }
    if (routes.endpoints().size() != expected.size())
    {
        std::println(std::cerr, "Expected {} routes, got {}", expected.size(), routes.endpoints().size());
        return 1;
    }
    for (const auto& route : expected)
    {
        const auto endpoint = find_endpoint(routes, route.method, route.path);
        if (!endpoint)
            return 2;
        if (!matches_access(*endpoint, route))
            return 3;
    }

    std::set<std::pair<cnetmod::http::http_method, std::string>> unique;
    for (const auto& endpoint : routes.endpoints())
        if (!endpoint->method || !unique.emplace(*endpoint->method, endpoint->pattern).second)
            return 4;
    return 0;
}
