module cnetboot.framework.feature_flags.mysql;

import std;
import cnetmod.application;
import cnetmod.coro.task;
import cnetmod.protocol.mysql;
import cnetboot.framework.db.transient_retry;
import cnetboot.framework.feature_flags;

namespace cnetboot::framework::feature_flags {
namespace {

[[nodiscard]] auto parse_csv_set(std::string_view text)
    -> std::unordered_set<std::string>
{
    std::unordered_set<std::string> out;
    while (!text.empty())
    {
        const auto sep = text.find(',');
        auto token = text.substr(0U, sep);
        const auto first = token.find_first_not_of(" \t\r\n");
        if (first != std::string_view::npos)
        {
            const auto last = token.find_last_not_of(" \t\r\n");
            out.emplace(token.substr(first, last - first + 1U));
        }
        if (sep == std::string_view::npos)
            break;
        text.remove_prefix(sep + 1U);
    }
    return out;
}

} // namespace

mysql_feature_flag_loader::mysql_feature_flag_loader(
    cnetmod::application::mysql_service& mysql,
    feature_flag_service& flags) noexcept
    : mysql_{&mysql}, flags_{&flags}
{
}

auto mysql_feature_flag_loader::sync_once()
    -> cnetmod::task<std::expected<std::size_t, std::string>>
{
    co_return co_await cnetboot::framework::db::retry_idempotent_db(
        [this]() -> cnetmod::task<std::expected<std::size_t, std::string>>
        {
            auto conn = co_await mysql_->acquire();
            if (!conn)
                co_return std::unexpected{conn.error().message()};

            const auto res = co_await (*conn)->execute(
                "SELECT flag_key, enabled, rollout_percentage, tenant_allowlist, user_allowlist "
                "FROM sys_feature_flag");
            if (!res.ok())
                co_return std::unexpected{res.error_msg};

            std::vector<feature_flag_rule> rules;
            rules.reserve(res.rows.size());
            for (const auto& r : res.rows)
            {
                if (r.size() < 5U)
                    continue;
                rules.push_back(feature_flag_rule{
                    .key = std::string{r[0].get_string()},
                    .enabled = r[1].get_int64() != 0,
                    .rollout_percentage = static_cast<int>(r[2].get_int64()),
                    .tenant_allowlist = parse_csv_set(r[3].get_string()),
                    .user_allowlist = parse_csv_set(r[4].get_string()),
                });
            }

            const auto count = rules.size();
            flags_->reload(std::move(rules));
            co_return count;
        });
}

} // namespace cnetboot::framework::feature_flags
