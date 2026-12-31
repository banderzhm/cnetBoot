module;

#include <cnetmod/orm.hpp>

module cnetboot.framework.outbox.mysql;

import std;
import cnetboot.framework.db.mysql_statements;
import cnetmod.orm;
import cnetmod.application;
import cnetmod.coro.task;
import cnetmod.protocol.mysql;
import cnetboot.framework.outbox;

namespace cnetboot::framework::outbox {
struct backlog_row
{
    std::string status;
    std::int64_t total{};
    std::int64_t oldest{};
};

struct event_row
{
    std::int64_t id{};
    std::string tenant_id;
    std::string aggregate_type;
    std::string aggregate_id;
    std::string event_type;
    std::string payload_json;
    std::string status;
    std::int64_t retry_count{};
    std::int64_t max_retries{};
    std::int64_t next_attempt_at{};
    std::string last_error;
    std::int64_t lease_version{};
    std::string event_key;
};

struct event_count
{
    std::int64_t total{};
};

} // namespace cnetboot::framework::outbox

CNETMOD_PROJECTION(
    cnetboot::framework::outbox::backlog_row,
    CNETMOD_FIELD(status, "status", varchar),
    CNETMOD_FIELD(total, "total", bigint),
    CNETMOD_FIELD(oldest, "oldest", bigint))

CNETMOD_PROJECTION(
    cnetboot::framework::outbox::event_row,
    CNETMOD_FIELD(id, "id", bigint),
    CNETMOD_FIELD(tenant_id, "tenant_id", varchar),
    CNETMOD_FIELD(aggregate_type, "aggregate_type", varchar),
    CNETMOD_FIELD(aggregate_id, "aggregate_id", varchar),
    CNETMOD_FIELD(event_type, "event_type", varchar),
    CNETMOD_FIELD(payload_json, "payload_json", varchar),
    CNETMOD_FIELD(status, "status", varchar),
    CNETMOD_FIELD(retry_count, "retry_count", bigint),
    CNETMOD_FIELD(max_retries, "max_retries", bigint),
    CNETMOD_FIELD(next_attempt_at, "next_attempt_at", bigint),
    CNETMOD_FIELD(last_error, "last_error", varchar),
    CNETMOD_FIELD(lease_version, "lease_version", bigint),
    CNETMOD_FIELD(event_key, "event_key", varchar))

CNETMOD_PROJECTION(cnetboot::framework::outbox::event_count, CNETMOD_FIELD(total, "total", bigint))

namespace {
auto outbox_sql() -> const cnetboot::framework::db::mysql_statements&
{
    static const cnetboot::framework::db::mysql_statements mapper{
#include "OutboxMapper.xml.inc"
    };
    return mapper;
}
} // namespace

namespace cnetboot::framework::outbox {
namespace {

[[nodiscard]] auto status_to_string(outbox_status status) noexcept -> std::string_view
{
    switch (status)
    {
        case outbox_status::processing:
            return "processing";
        case outbox_status::pending:
            return "pending";
        case outbox_status::dispatched:
            return "dispatched";
        case outbox_status::dead_letter:
            return "dead_letter";
    }
    return "pending";
}

[[nodiscard]] auto parse_status(std::string_view value) noexcept -> outbox_status
{
    if (value == "processing")
        return outbox_status::processing;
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

mysql_outbox_store::mysql_outbox_store(cnetmod::application::mysql_service& mysql) noexcept
    : mysql_{&mysql}
{}

auto mysql_outbox_store::backlog(std::int64_t now_ms)
    -> cnetmod::task<std::expected<outbox_backlog, std::string>>
{
    auto conn = co_await mysql_->acquire();
    if (!conn)
        co_return std::unexpected{conn.error().message()};
    const auto rows = co_await outbox_sql().select<backlog_row>(conn->get(), "OutboxMapper.backlog");
    if (!rows)
        co_return std::unexpected{rows.error()};
    outbox_backlog result;
    for (const auto& r : *rows)
    {
        if (r.status == "dead_letter")
        {
            result.dead_letters = r.total;
            continue;
        }
        if (r.status == "pending")
            result.pending = r.total;
        else
            result.processing = r.total;
        result.overdue_ms = std::max(result.overdue_ms, now_ms - r.oldest);
    }
    co_return result;
}

auto mysql_outbox_store::append_on(cnetmod::mysql::client& conn, const outbox_event& event)
    -> cnetmod::task<std::expected<std::int64_t, std::string>>
{
    cnetmod::orm::param_context append_args;
    append_args.set("tenantId", event.tenant_id);
    append_args.set("aggregateType", event.aggregate_type);
    append_args.set("aggregateId", event.aggregate_id);
    append_args.set("eventType", event.event_type);
    append_args.set("payloadJson", event.payload_json);
    append_args.set("maxRetries", event.max_retries);
    append_args.set("nextAttemptAtMs", event.next_attempt_at_ms);
    append_args.set("eventKey", event.event_key);
    const auto res = co_await outbox_sql().execute(conn, "OutboxMapper.append", std::move(append_args));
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

    cnetmod::orm::param_context due_args;
    due_args.set("nowMs", now_ms);
    due_args.set("limit", static_cast<std::int64_t>(limit));
    auto res = co_await outbox_sql().select<event_row>(
        conn->get(),
        "OutboxMapper.due",
        std::move(due_args));
    if (!res)
        co_return std::unexpected{res.error()};

    std::vector<outbox_event> out;
    out.reserve(res->size());
    for (auto& row : *res)
    {
        out.push_back(
            outbox_event{
                .id = row.id,
                .tenant_id = std::move(row.tenant_id),
                .aggregate_type = std::move(row.aggregate_type),
                .aggregate_id = std::move(row.aggregate_id),
                .event_type = std::move(row.event_type),
                .payload_json = std::move(row.payload_json),
                .event_key = std::move(row.event_key),
                .lease_version = row.lease_version,
                .status = parse_status(row.status),
                .retry_count = static_cast<int>(row.retry_count),
                .max_retries = static_cast<int>(row.max_retries),
                .next_attempt_at_ms = row.next_attempt_at,
                .last_error = std::move(row.last_error),
            });
    }
    co_return out;
}

auto mysql_outbox_store::claim(const outbox_event& event, std::int64_t now_ms, std::int64_t until_ms)
    -> cnetmod::task<std::expected<bool, std::string>>
{
    auto conn = co_await mysql_->acquire();
    if (!conn)
        co_return std::unexpected{conn.error().message()};
    cnetmod::orm::param_context claim_args;
    claim_args.set("untilMs", until_ms);
    claim_args.set("id", event.id);
    claim_args.set("leaseVersion", event.lease_version);
    claim_args.set("nowMs", now_ms);
    const auto res = co_await outbox_sql().execute(
        conn->get(),
        "OutboxMapper.claim",
        std::move(claim_args));
    if (!res.ok())
        co_return std::unexpected{res.error_msg};
    co_return res.affected_rows == 1;
}

auto mysql_outbox_store::renew(const outbox_event& event, std::int64_t now_ms, std::int64_t until_ms)
    -> cnetmod::task<std::expected<bool, std::string>>
{
    auto conn = co_await mysql_->acquire();
    if (!conn)
        co_return std::unexpected{conn.error().message()};
    cnetmod::orm::param_context renew_args;
    renew_args.set("untilMs", until_ms);
    renew_args.set("id", event.id);
    renew_args.set("leaseVersion", event.lease_version);
    renew_args.set("nowMs", now_ms);
    const auto res = co_await outbox_sql().execute(
        conn->get(),
        "OutboxMapper.renew",
        std::move(renew_args));
    if (!res.ok())
        co_return std::unexpected{res.error_msg};
    co_return res.affected_rows == 1;
}

auto mysql_outbox_store::mark_dispatched(const outbox_event& claim)
    -> cnetmod::task<std::expected<void, std::string>>
{
    auto conn = co_await mysql_->acquire();
    if (!conn)
        co_return std::unexpected{conn.error().message()};

    cnetmod::orm::param_context dispatched_args;
    dispatched_args.set("id", claim.id);
    dispatched_args.set("leaseVersion", claim.lease_version);
    const auto res = co_await outbox_sql().execute(
        conn->get(),
        "OutboxMapper.dispatched",
        std::move(dispatched_args));
    if (!res.ok())
        co_return std::unexpected{res.error_msg};
    if (res.affected_rows != 1)
        co_return std::unexpected{"outbox claim lost"};
    co_return {};
}

auto mysql_outbox_store::mark_retry(
    const outbox_event& claim,
    int retry_count,
    std::int64_t next_attempt_at_ms,
    std::string_view error_message) -> cnetmod::task<std::expected<void, std::string>>
{
    auto conn = co_await mysql_->acquire();
    if (!conn)
        co_return std::unexpected{conn.error().message()};

    cnetmod::orm::param_context retry_args;
    retry_args.set("retryCount", retry_count);
    retry_args.set("nextAttemptAtMs", next_attempt_at_ms);
    retry_args.set("lastError", truncate_error(error_message));
    retry_args.set("id", claim.id);
    retry_args.set("leaseVersion", claim.lease_version);
    const auto res = co_await outbox_sql().execute(
        conn->get(),
        "OutboxMapper.retry",
        std::move(retry_args));
    if (!res.ok())
        co_return std::unexpected{res.error_msg};
    if (res.affected_rows != 1)
        co_return std::unexpected{"outbox claim lost"};
    co_return {};
}

auto mysql_outbox_store::mark_dead_letter(
    const outbox_event& claim,
    int retry_count,
    std::string_view error_message) -> cnetmod::task<std::expected<void, std::string>>
{
    auto conn = co_await mysql_->acquire();
    if (!conn)
        co_return std::unexpected{conn.error().message()};

    cnetmod::orm::param_context dead_letter_args;
    dead_letter_args.set("retryCount", retry_count);
    dead_letter_args.set("lastError", truncate_error(error_message));
    dead_letter_args.set("id", claim.id);
    dead_letter_args.set("leaseVersion", claim.lease_version);
    const auto res = co_await outbox_sql().execute(
        conn->get(),
        "OutboxMapper.deadLetter",
        std::move(dead_letter_args));
    if (!res.ok())
        co_return std::unexpected{res.error_msg};
    if (res.affected_rows != 1)
        co_return std::unexpected{"outbox claim lost"};
    co_return {};
}

auto mysql_outbox_store::replay_dead_letter(std::int64_t id, std::int64_t now_ms)
    -> cnetmod::task<std::expected<bool, std::string>>
{
    auto conn = co_await mysql_->acquire();
    if (!conn)
        co_return std::unexpected{conn.error().message()};

    cnetmod::orm::param_context replay_args;
    replay_args.set("nowMs", now_ms);
    replay_args.set("id", id);
    const auto res = co_await outbox_sql().execute(
        conn->get(),
        "OutboxMapper.replay",
        std::move(replay_args));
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

    cnetmod::orm::param_context count_args;
    count_args.set("status", std::string{status_to_string(status)});
    const auto res = co_await outbox_sql().select<event_count>(
        conn->get(),
        "OutboxMapper.count",
        std::move(count_args));
    if (!res)
        co_return std::unexpected{res.error()};
    if (res->size() != 1)
        co_return std::unexpected{"Invalid outbox count"};
    co_return static_cast<std::size_t>(res->front().total);
}

} // namespace cnetboot::framework::outbox
