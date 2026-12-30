module cnetboot.framework.security.permission_sync;

import std;
import cnetmod.coro.task;
import cnetmod.protocol.http;

namespace cnetboot::security {
namespace {

[[nodiscard]] auto method_name(std::optional<cnetmod::http::http_method> m) -> std::string_view
{
    if (!m)
        return "ANY";
    using enum cnetmod::http::http_method;
    switch (*m)
    {
    case GET: return "GET";
    case POST: return "POST";
    case PUT: return "PUT";
    case PATCH: return "PATCH";
    case DELETE_: return "DELETE";
    case HEAD: return "HEAD";
    case OPTIONS: return "OPTIONS";
    default: return "OTHER";
    }
}

[[nodiscard]] auto escape_sql_single_quote(std::string_view value) -> std::string
{
    std::string out;
    out.reserve(value.size());
    for (const char ch : value)
    {
        if (ch == '\'')
            out.append("''");
        else
            out.push_back(ch);
    }
    return out;
}

} // namespace

auto extract_permission_catalog(const cnetmod::http::router& routes)
    -> std::vector<permission_descriptor>
{
    std::map<std::string, std::set<std::string, std::less<>>, std::less<>> index;
    for (const auto& ep : routes.endpoints())
    {
        const auto* perms = ep->metadata.find<cnetmod::http::required_permissions>();
        if (perms == nullptr)
            continue;
        const auto label = std::format("{} {}", method_name(ep->method), ep->pattern);
        for (const auto& code : perms->all_of)
            index[code].insert(label);
        for (const auto& code : perms->any_of)
            index[code].insert(label);
    }

    std::vector<permission_descriptor> out;
    out.reserve(index.size());
    for (auto& [code, eps] : index)
    {
        permission_descriptor desc{.code = code};
        desc.endpoints.assign(eps.begin(), eps.end());
        out.push_back(std::move(desc));
    }
    return out;
}

auto verify_route_security(const cnetmod::http::router& routes)
    -> route_security_audit
{
    route_security_audit report{};
    std::set<std::string, std::less<>> seen;

    for (const auto& ep : routes.endpoints())
    {
        ++report.total_routes;
        const auto key = std::format("{} {}", method_name(ep->method), ep->pattern);
        if (!seen.insert(key).second)
            report.duplicate_routes.push_back(key);

        if (ep->metadata.contains<cnetmod::http::allow_anonymous>())
            ++report.anonymous_routes;
        else if (ep->metadata.contains<cnetmod::http::required_permissions>())
            ++report.rbac_routes;
        else
            ++report.authenticated_only_routes;
    }
    return report;
}

auto render_permission_seed_sql(const std::vector<permission_descriptor>& catalog)
    -> std::string
{
    std::string sql = "-- Auto-generated idempotent RBAC permission seed\n";
    for (const auto& item : catalog)
    {
        const auto safe = escape_sql_single_quote(item.code);
        sql.append(std::format(
            "INSERT IGNORE INTO sys_menu (parent_id, menu_name, permission, menu_type, status, visible, route_permission) "
            "SELECT 0, LEFT('{0}', 64), '{0}', 'F', 0, 1, '{0}' FROM DUAL "
            "WHERE NOT EXISTS (SELECT 1 FROM sys_menu WHERE permission = '{0}');\n",
            safe));
    }
    return sql;
}

auto sync_permissions(const cnetmod::http::router& routes,
    permission_upsert_fn upsert) -> cnetmod::task<std::expected<std::size_t, std::string>>
{
    if (!upsert)
        co_return std::unexpected{"permission_upsert_fn must not be empty"};
    const auto catalog = extract_permission_catalog(routes);
    for (const auto& desc : catalog)
    {
        if (auto res = co_await upsert(desc); !res)
            co_return std::unexpected{std::move(res.error())};
    }
    co_return catalog.size();
}

} // namespace cnetboot::security
