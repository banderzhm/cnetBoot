module cnetboot.framework.outbox.mysql;

import std;
import cnetmod.application;
import cnetmod.coro.task;
import cnetmod.protocol.mysql;
import cnetboot.framework.outbox;

namespace cnetboot::framework::outbox {
namespace {

[[nodiscard]] auto status_to_string(outbox_status status) noexcept -> std::string_view
{
    switch (status)
    {
    case outbox_status::pending: return "pending";
    case outbox_status::dispatched: return "dispatched";
    case outbox_status::dead_letter: return "dead_letter";
    }
    return "pending";
}

[[nodiscard]] auto parse_status(std::string_view value) noexcept -> outbox_status
{
    if (value == "dispatched")
        return outbox_status::dispatched;
    if (value == "dead_letter")
        return outbox_status::dead_letter;
    return outbox_status::pending;
}

[[nodiscard]] auto truncate_error(std::string_view err) -> std::string
{
    constexpr std::size_t max_len{512};
    return std::string{err.substr(0U, std::min(err.size(), max_len))};
}

} // namespace

mysql_outbox_store::mysql_outbox_store(
    cnetmod::application::mysql_service& mysql) noexcept
    : mysql_{&mysql}
{
}

auto mysql_outbox_store::append_on(
    cnetmod::mysql::client& conn, const outbox_event& event)
    -> cnetmod::task<std::expected<std::int64_t, std::string>>
{
    const auto res = co_await conn.execute(cnetmod::mysql::with_params(
        "INSERT INTO sys_outbox_event "
        "(tenant_id, aggregate_type, aggregate_id, event_type, payload_json, "
        "status, retry_count, max_retries, next_attempt_at, last_error) "
        "VALUES ({}, {}, {}, {}, {}, 'pending', 0, {}, {}, '')",
        {cnetmod::mysql::param_value::from_string(event.tenant_id),
         cnetmod::mysql::param_value::from_string(event.aggregate_type),
         cnetmod::mysql::param_value::from_string(event.aggregate_id),
         cnetmod::mysql::param_value::from_string(event.event_type),
         cnetmod::mysql::param_value::from_string(event.payload_json),
         cnetmod::mysql::param_value::from_int(event.max_retries),
         cnetmod::mysql::param_value::from_int(event.next_attempt_at_ms)}));
    if (!res.ok())
        co_return std::unexpected{res.error_msg};
    co_return static_cast<std::int64_t>(res.last_insert_id);
}

auto mysql_outbox_store::append(outbox_event event)
    -> cnetmod::task<std::expected<std::int64_t, std::string>>
{
    auto conn = co_await mysql_->acquire();
    if (!conn)
        co_return std::unexpected{conn.error().message()};

    co_return co_await append_on(conn->get(), event);
}

auto mysql_outbox_store::fetch_due(std::int64_t now_ms, std::size_t limit)
    -> cnetmod::task<std::expected<std::vector<outbox_event>, std::string>>
{
    auto conn = co_await mysql_->acquire();
    if (!conn)
        co_return std::unexpected{conn.error().message()};

    const auto res = co_await (*conn)->execute(cnetmod::mysql::with_params(
        "SELECT id, tenant_id, aggregate_type, aggregate_id, event_type, payload_json, "
        "status, retry_count, max_retries, next_attempt_at, last_error "
        "FROM sys_outbox_event "
        "WHERE status = 'pending' AND next_attempt_at <= {} "
        "ORDER BY id ASC LIMIT {}",
        {cnetmod::mysql::param_value::from_int(now_ms),
         cnetmod::mysql::param_value::from_int(static_cast<std::int64_t>(limit))}));
    if (!res.ok())
        co_return std::unexpected{res.error_msg};

    std::vector<outbox_event> out;
    out.reserve(res.rows.size());
    for (const auto& r : res.rows)
    {
        if (r.size() < 11U)
            continue;
        out.push_back(outbox_event{
            .id = r[0].get_int64(),
            .tenant_id = std::string{r[1].get_string()},
            .aggregate_type = std::string{r[2].get_string()},
            .aggregate_id = std::string{r[3].get_string()},
            .event_type = std::string{r[4].get_string()},
            .payload_json = std::string{r[5].get_string()},
            .status = parse_status(r[6].get_string()),
            .retry_count = static_cast<int>(r[7].get_int64()),
            .max_retries = static_cast<int>(r[8].get_int64()),
            .next_attempt_at_ms = r[9].get_int64(),
            .last_error = std::string{r[10].get_string()},
        });
    }
    co_return out;
}

auto mysql_outbox_store::mark_dispatched(std::int64_t id)
    -> cnetmod::task<std::expected<void, std::string>>
{
    auto conn = co_await mysql_->acquire();
    if (!conn)
        co_return std::unexpected{conn.error().message()};

    const auto res = co_await (*conn)->execute(cnetmod::mysql::with_params(
        "UPDATE sys_outbox_event SET status = 'dispatched', last_error = '' WHERE id = {}",
        {cnetmod::mysql::param_value::from_int(id)}));
    if (!res.ok())
        co_return std::unexpected{res.error_msg};
    co_return {};
}

auto mysql_outbox_store::mark_retry(
    std::int64_t id, int retry_count, std::int64_t next_attempt_at_ms,
    std::string_view error_message)
    -> cnetmod::task<std::expected<void, std::string>>
{
    auto conn = co_await mysql_->acquire();
    if (!conn)
        co_return std::unexpected{conn.error().message()};

    const auto res = co_await (*conn)->execute(cnetmod::mysql::with_params(
        "UPDATE sys_outbox_event "
        "SET status = 'pending', retry_count = {}, next_attempt_at = {}, last_error = {} "
        "WHERE id = {}",
        {cnetmod::mysql::param_value::from_int(retry_count),
         cnetmod::mysql::param_value::from_int(next_attempt_at_ms),
         cnetmod::mysql::param_value::from_string(truncate_error(error_message)),
         cnetmod::mysql::param_value::from_int(id)}));
    if (!res.ok())
        co_return std::unexpected{res.error_msg};
    co_return {};
}

auto mysql_outbox_store::mark_dead_letter(
    std::int64_t id, int retry_count, std::string_view error_message)
    -> cnetmod::task<std::expected<void, std::string>>
{
    auto conn = co_await mysql_->acquire();
    if (!conn)
        co_return std::unexpected{conn.error().message()};

    const auto res = co_await (*conn)->execute(cnetmod::mysql::with_params(
        "UPDATE sys_outbox_event "
        "SET status = 'dead_letter', retry_count = {}, last_error = {} "
        "WHERE id = {}",
        {cnetmod::mysql::param_value::from_int(retry_count),
         cnetmod::mysql::param_value::from_string(truncate_error(error_message)),
         cnetmod::mysql::param_value::from_int(id)}));
    if (!res.ok())
        co_return std::unexpected{res.error_msg};
    co_return {};
}

auto mysql_outbox_store::replay_dead_letter(std::int64_t id, std::int64_t now_ms)
    -> cnetmod::task<std::expected<bool, std::string>>
{
    auto conn = co_await mysql_->acquire();
    if (!conn)
        co_return std::unexpected{conn.error().message()};

    const auto res = co_await (*conn)->execute(cnetmod::mysql::with_params(
        "UPDATE sys_outbox_event "
        "SET status = 'pending', retry_count = 0, next_attempt_at = {}, last_error = '' "
        "WHERE id = {} AND status = 'dead_letter'",
        {cnetmod::mysql::param_value::from_int(now_ms),
         cnetmod::mysql::param_value::from_int(id)}));
    if (!res.ok())
        co_return std::unexpected{res.error_msg};
    co_return res.affected_rows > 0U;
}

auto mysql_outbox_store::count_by_status(outbox_status status)
    -> cnetmod::task<std::expected<std::size_t, std::string>>
{
    auto conn = co_await mysql_->acquire();
    if (!conn)
        co_return std::unexpected{conn.error().message()};

    const auto res = co_await (*conn)->execute(cnetmod::mysql::with_params(
        "SELECT COUNT(*) FROM sys_outbox_event WHERE status = {}",
        {cnetmod::mysql::param_value::from_string(std::string{status_to_string(status)})}));
    if (!res.ok())
        co_return std::unexpected{res.error_msg};
    if (res.rows.empty() || res.rows[0].empty())
        co_return 0U;
    co_return static_cast<std::size_t>(res.rows[0][0].get_int64());
}

} // namespace cnetboot::framework::outbox
