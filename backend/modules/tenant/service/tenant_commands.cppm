export module cnetboot.tenant.service.commands;

import std;
import cnetmod.json;
import cnetmod.coro.task;
import cnetboot.framework.error;
import cnetboot.framework.time;
import cnetboot.framework.saas.access_scope;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.tenant.domain.records;
import cnetboot.tenant.service.api_key_webhook;

export namespace cnetboot::tenant {

// Publish only confirmed writes. A missing mapper denotes the in-memory profile.
template<class Mapper>
class tenant_commands
{
    using error = framework::error::error_code;
    std::shared_ptr<Mapper> mapper_;

    auto persist(const api_key_record& rec) const -> cnetmod::task<bool>
    {
        if (!mapper_) co_return true;
        auto scopes = cnetmod::json::write(std::vector<std::string>{rec.scopes.begin(), rec.scopes.end()});
        if (!scopes) co_return false;
        const saas_api_key_record row{
            .key_id = rec.key_id, .tenant_id = rec.tenant_id, .name = rec.name,
            .prefix = rec.prefix, .key_hash = rec.key_hash, .scopes_json = std::move(*scopes),
            .expires_at_ms = rec.expires_at_ms, .revoked = rec.revoked ? 1 : 0,
            .created_at_ms = rec.created_at_ms};
        co_return (co_await mapper_->save_api_key(row)).has_value();
    }

public:
    explicit tenant_commands(std::shared_ptr<Mapper> mapper) : mapper_{std::move(mapper)} {}

    auto issue(api_key_store& keys, issued_api_key candidate) const
        -> cnetmod::task<std::expected<issued_api_key, error>>
    {
        if (!(co_await persist(candidate.record))) co_return std::unexpected{error::system_internal_error};
        keys.hydrate(candidate.record);
        co_return candidate;
    }

    auto revoke(api_key_store& keys, const tenant_scope& scope, std::string_view id) const
        -> cnetmod::task<std::expected<void, error>>
    {
        auto rec = keys.find_by_id(id);
        if (!rec || (!scope.is_system_admin() && rec->tenant_id != scope.tenant_id()))
            co_return std::unexpected{error::request_not_found};
        rec->revoked = true;
        if (!(co_await persist(*rec))) co_return std::unexpected{error::system_internal_error};
        keys.hydrate(std::move(*rec));
        co_return std::expected<void, error>{};
    }

    auto invite(framework::saas::workspace_directory& directory, framework::saas::workspace_invite candidate) const
        -> cnetmod::task<std::expected<framework::saas::workspace_invite, error>>
    {
        if (mapper_)
        {
            const saas_workspace_invite_record row{
                .token = candidate.token, .tenant_id = candidate.tenant_id,
                .email = candidate.email, .role = candidate.role, .dept_id = candidate.dept_id,
                .expires_at_ms = candidate.expires_at_ms, .accepted = 0, .created_at = framework::now_ms()};
            if (!(co_await mapper_->save_invite(row))) co_return std::unexpected{error::system_internal_error};
        }
        directory.hydrate_invite(candidate);
        co_return candidate;
    }
};

} // namespace cnetboot::tenant
