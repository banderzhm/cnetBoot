module cnetboot.bootstrap.kernel;

import std;
import cnetmod.application;
import cnetmod.json;
import cnetmod.core.log;
import cnetmod.coro.task;
import cnetmod.protocol.http;
import cnetboot.framework.sql_debug;

namespace cnetboot::bootstrap {
namespace {
namespace app = cnetmod::application;
namespace fw = cnetboot::framework;
} // namespace

namespace {

// The native snapshot includes validated restart-only sections even though
// their consumers still use the startup values. Track that difference across
// unrelated reloads, including extensions with their own reload policies.
class restart_tracker
{
    decltype(app::application_configuration::sections) initial_;
    std::set<std::string> pending_;

public:
    explicit restart_tracker(app::application_configuration config)
        : initial_{std::move(config.sections)}
    {}

    bool update(app::configuration_reload_result& result, app::application_host& host)
    {
        if (result.changed_sections.empty())
            return result.restart_required || !pending_.empty();
        auto current = host.configuration();
        for (const auto& name : result.changed_sections)
        {
            if (std::ranges::contains(result.changed, name))
                continue;
            auto before = initial_.find(name);
            auto after = current.sections.find(name);
            bool same = before == initial_.end() ? after == current.sections.end()
                                                 : after != current.sections.end() &&
                    cnetmod::json::equivalent(before->second, after->second);
            if (name == "platform")
            {
                // Only the SQL controls can change while the platform is live.
                auto decode = [](const auto& sections) -> std::optional<platform_options> {
                    auto found = sections.find("platform");
                    if (found == sections.end())
                        return platform_options{};
                    auto value = cnetmod::json::from_document_with_defaults<platform_options>(
                        found->second);
                    if (!value)
                        return std::nullopt;
                    return std::move(*value);
                };
                auto original = decode(initial_);
                const auto next = decode(current.sections);
                if (!original || !next)
                {
                    pending_.insert(name);
                    logger::warn{"Cannot decode platform settings for SQL logging"};
                    continue;
                }
                if (fw::configure_sql_debug_logging(next->sql_debug_log, next->slow_query_threshold_ms))
                    result.applied = true;
                original->sql_debug_log = next->sql_debug_log;
                original->slow_query_threshold_ms = next->slow_query_threshold_ms;
                same = original == next;
            }
            if (same)
                pending_.erase(name);
            else
                pending_.insert(name);
        }
        return result.framework_restart_required || !pending_.empty();
    }
};

} // namespace

auto watch_configuration(app::application_host& host, const std::string& configuration_file) -> std::jthread
{

    // Publish only validated, runtime-safe sections through the native host.
    const auto enabled = [](const char* name) {
        const auto* flag = std::getenv(name);
        return flag && std::string_view{flag} == "1";
    };
    const bool watch_config = enabled("CNETBOOT_WATCH_CONFIG");
    std::jthread watcher;
    if (watch_config || enabled("CNETBOOT_WATCH_LOG_LEVEL"))
    {
        std::error_code ec;
        auto stamp = std::filesystem::last_write_time(configuration_file, ec);
        const auto stats = host.components().shared<reload_stats>();
        watcher = std::jthread(
            [&host,
                stats,
                watch_config,
                file = std::filesystem::path{configuration_file},
                stamp,
                restart = restart_tracker{host.configuration()}](std::stop_token stop) mutable {
                while (!stop.stop_requested())
                {
                    std::this_thread::sleep_for(std::chrono::milliseconds{250});
                    if (stop.stop_requested() || host.state() != app::application_state::running)
                        continue;
                    std::error_code error;
                    auto changed = std::filesystem::last_write_time(file, error);
                    if (error || changed == stamp)
                        continue;
                    stamp = changed;
                    if (watch_config)
                    {
                        auto result = host.reload_configuration();
                        if (!result)
                        {
                            ++stats->rejected;
                            logger::warn{"Configuration reload rejected"};
                            continue;
                        }
                        const bool pending = restart.update(*result, host);
                        stats->restart_required.store(pending);
                        if (result->applied)
                        {
                            ++stats->applied;
                            logger::info{"Applied runtime-safe configuration changes"};
                        }
                        if (pending)
                            logger::warn{"Validated configuration, some settings require restart"};
                        continue;
                    }
                    auto candidate = app::load_configuration(file);
                    if (!candidate || !app::validate_configuration(*candidate))
                    {
                        logger::warn{"Rejected log level reload: invalid configuration"};
                        continue;
                    }
                    logger::set_level(candidate->logging.level);
                    logger::info{"Reloaded logging.level from configuration file"};
                }
            });
    }
    return watcher;
}

} // namespace cnetboot::bootstrap
