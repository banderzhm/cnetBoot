module cnetboot.framework.feature_flags.mysql;

import std;
import cnetmod.application;
import cnetmod.coro.task;
import cnetboot.framework.db.transient_retry;
import cnetboot.framework.feature_flags;
import cnetboot.framework.feature_flags.record;

namespace cnetboot::framework::feature_flags {
namespace {

[[nodiscard]] auto parse_csv_set(std::string_view text) -> std::unordered_set<std::string>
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
    cnetmod::application::managed_repository<feature_flag_record> records,
    feature_flag_service& flags) noexcept
    : records_{std::move(records)},
      flags_{&flags}
{}

auto mysql_feature_flag_loader::sync_once() -> cnetmod::task<std::expected<std::size_t, std::string>>
{
    co_return co_await cnetboot::framework::db::retry_idempotent_db(
        [this]() -> cnetmod::task<std::expected<std::size_t, std::string>> {
            auto result = co_await records_.list();
            if (!result.ok())
            {
                if (!result.error_msg.empty())
                    co_return std::unexpected{result.error_msg};
                if (result.framework_error)
                    co_return std::unexpected{result.framework_error.message()};
                co_return std::unexpected{"feature flag query failed"};
            }

            std::vector<feature_flag_rule> rules;
            rules.reserve(result.data.size());
            for (auto& row : result.data)
            {
                rules.push_back(
                    feature_flag_rule{
                        .key = std::move(row.flag_key),
                        .enabled = row.enabled != 0,
                        .rollout_percentage = row.rollout_percentage,
                        .tenant_allowlist = parse_csv_set(row.tenant_allowlist),
                        .user_allowlist = parse_csv_set(row.user_allowlist),
                    });
            }

            const auto count = rules.size();
            flags_->reload(std::move(rules));
            co_return count;
        });
}

} // namespace cnetboot::framework::feature_flags
