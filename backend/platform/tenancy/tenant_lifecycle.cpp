
module cnetboot.framework.saas.tenant_lifecycle;

import std;
import cnetmod.coro.generator;
import cnetmod.coro.task;
import cnetmod.json;
import cnetboot.framework.error;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.storage.object_storage;

namespace cnetboot::framework::saas {

using error_code = cnetboot::framework::error::error_code;

void tenant_lifecycle_coordinator::register_participant(
    std::shared_ptr<tenant_lifecycle_participant> participant)
{
    if (participant)
        participants_.push_back(std::move(participant));
}

auto tenant_lifecycle_coordinator::provision(const tenant_scope& scope) const
    -> cnetmod::task<std::expected<void, error_code>>
{
    for (const auto& participant : participants_)
        if (auto res = co_await participant->on_provision(scope); !res)
            co_return std::unexpected{res.error()};
    co_return {};
}

auto tenant_lifecycle_coordinator::suspend(const tenant_scope& scope) const
    -> cnetmod::task<std::expected<void, error_code>>
{
    for (const auto& participant : participants_)
        if (auto res = co_await participant->on_suspend(scope); !res)
            co_return std::unexpected{res.error()};
    co_return {};
}

auto tenant_lifecycle_coordinator::stream_export(const tenant_scope& scope) const
    -> cnetmod::async_generator<export_record>
{
    for (const auto& participant : participants_)
    {
        auto records = participant->on_export(scope);
        while (auto rec = co_await records.next())
            co_yield std::move(*rec);
    }
}

auto tenant_lifecycle_coordinator::export_to_storage(
    const tenant_scope& scope,
    cnetboot::framework::storage::object_storage& storage,
    std::string_view object_key) const -> cnetmod::task<std::expected<export_summary, error_code>>
{
    std::string ndjson;
    std::size_t count = 0;

    auto records = stream_export(scope);
    while (auto rec = co_await records.next())
    {
        auto line = cnetmod::json::write_document(
            cnetmod::json::object({
                {"module", rec->module_name},
                {"entity", rec->entity_type},
                {"id", rec->record_id},
                {"payload", rec->json_payload},
            }));
        if (!line)
            co_return std::unexpected{error_code::system_internal_error};
        ndjson += *line;
        ndjson.push_back('\n');
        ++count;
    }

    const auto bytes = std::as_bytes(std::span{ndjson});
    auto stored = co_await storage.put(scope, object_key, bytes, "application/x-ndjson");
    if (!stored)
        co_return std::unexpected{stored.error()};

    co_return export_summary{
        .record_count = count,
        .artifact = std::move(*stored),
    };
}

auto tenant_lifecycle_coordinator::purge(const tenant_scope& scope) const
    -> cnetmod::task<std::expected<void, error_code>>
{
    for (auto it = participants_.rbegin(); it != participants_.rend(); ++it)
        if (auto res = co_await (*it)->on_purge(scope); !res)
            co_return std::unexpected{res.error()};
    co_return {};
}

} // namespace cnetboot::framework::saas
