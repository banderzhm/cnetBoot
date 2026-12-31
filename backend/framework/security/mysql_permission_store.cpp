module cnetboot.framework.security.permission_sync;

import std;
import cnetmod.coro.task;
import cnetmod.application;
import cnetmod.orm;
import cnetmod.protocol.http;
import cnetmod.protocol.mysql;
import cnetboot.framework.db.mysql_statements;

namespace cnetboot::security {
namespace {
auto permission_sql() -> const cnetboot::framework::db::mysql_statements&
{
    static const cnetboot::framework::db::mysql_statements mapper{
#include "PermissionMapper.xml.inc"
    };
    return mapper;
}
} // namespace

auto render_permission_seed_sql(const std::vector<permission_descriptor>& catalog) -> std::string
{
    std::string sql = "-- Auto-generated idempotent RBAC permission seed\n";
    for (const auto& item : catalog)
    {
        cnetmod::orm::param_context parameters;
        parameters.set("code", item.code);
        sql.append(permission_sql().render("PermissionMapper.insertMissing", parameters));
        sql.append(";\n");
    }
    return sql;
}

auto sync_mysql_permissions(const cnetmod::http::router& routes, cnetmod::application::mysql_service& mysql)
    -> cnetmod::task<std::expected<std::size_t, std::string>>
{
    co_return co_await sync_permissions(
        routes,
        [&mysql](const permission_descriptor& item) -> cnetmod::task<std::expected<void, std::string>> {
            auto conn = co_await mysql.acquire();
            if (!conn)
                co_return std::unexpected{conn.error().message()};
            cnetmod::orm::param_context parameters;
            parameters.set("code", item.code);
            auto result = co_await permission_sql().execute(
                conn->get(),
                "PermissionMapper.insertMissing",
                std::move(parameters));
            if (!result.ok())
                co_return std::unexpected{result.error_msg};
            co_return {};
        });
}

} // namespace cnetboot::security
