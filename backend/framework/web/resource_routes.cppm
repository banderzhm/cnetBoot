export module cnetboot.framework.web.resource_routes;

import std;
import cnetmod.json;
import cnetboot.framework.web.resource_firewall;
import cnetboot.framework.web.api_router;
import cnetboot.framework.web.openapi;

export namespace cnetboot::framework::web::detail {

template <class Spec>
struct resource_routes
{
    using document = cnetmod::json::document;

    [[nodiscard]] static auto make_perm(std::string_view action) -> std::string
    {
        if (Spec::perm_prefix.empty())
            return {};
        return std::format("{}:{}", Spec::perm_prefix, action);
    }
    static auto action_spec(
        std::string_view scope,
        std::string_view method,
        std::string_view suffix,
        std::string_view permission,
        std::string summary) -> api_route_spec
    {
        auto path = std::string{Spec::base_path} + std::string{suffix};
        if (summary.empty())
            summary = std::format("{} {}", method, path);
        if (suffix.starts_with("/:id/"))
            suffix.remove_prefix(4);
        if (suffix.starts_with('/'))
            suffix.remove_prefix(1);
        std::string action{suffix};
        for (auto& ch : action)
            if (!std::isalnum(static_cast<unsigned char>(ch)))
                ch = '_';
        if (action.empty())
            throw std::invalid_argument("Missing resource action name");
        return {
            .path = std::move(path),
            .summary = std::move(summary),
            .operation_id = std::format("{}_{}_{}", detail::resource_name<Spec>(), scope, action),
            .tag = std::string{Spec::tag},
            .permission = make_perm(permission),
            .rpc_operation = std::format("{}_{}_{}", detail::resource_name<Spec>(), scope, action)
        };
    }

    static auto crud_spec(
        const std::string& path,
        std::string_view action,
        std::string summary,
        std::optional<document> request,
        std::optional<document> response,
        std::vector<openapi_parameter> params = {}) -> api_route_spec
    {
        return {
            .path = path,
            .summary = std::move(summary),
            .operation_id = std::format("{}_{}", detail::resource_name<Spec>(), action),
            .tag = std::string{Spec::tag},
            .permission = make_perm(action),
            .parameters = std::move(params),
            .request_schema = std::move(request),
            .response_schema = std::move(response),
            .rpc_operation = std::format("{}_{}", detail::resource_name<Spec>(), action)
        };
    }
};

} // namespace cnetboot::framework::web::detail
