export module cnetboot.tenant.service.workspace_service;

import std;
import cnetboot.tenant.mapper.invite_mapper;
import cnetmod.coro.task;
import cnetboot.framework.error;
import cnetboot.framework.time;
import cnetboot.framework.saas.access_scope;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.tenant.domain.tenant_record;
import cnetboot.tenant.dto.workspace_dto;

export namespace cnetboot::tenant {

// Publish only confirmed writes. A missing writer denotes the in-memory profile.
class workspace_service
{
    using error = framework::error::error_code;
    std::shared_ptr<invite_mapper> writer_;

    std::shared_ptr<framework::saas::workspace_directory> directory_;

public:
    explicit workspace_service(
        std::shared_ptr<framework::saas::workspace_directory> directory,
        std::shared_ptr<invite_mapper> writer = {})
        : writer_{std::move(writer)},
          directory_{std::move(directory)}
    {
        if (!directory_)
            throw std::invalid_argument{"workspace store required"};
    }

    auto invite(const framework::saas::tenant_scope& scope, const dto::create_invite_request& body) const
        -> cnetmod::task<std::expected<dto::create_invite_response, error>>
    {
        if (!body.email)
            co_return std::unexpected{error::request_invalid_argument};
        auto invite = co_await this->invite(
            framework::saas::workspace_directory::prepare_create_invite(
                scope,
                *body.email,
                body.role.value_or("member"),
                body.deptId.value_or(0),
                body.ttlMs.value_or(86'400'000)));
        if (!invite)
            co_return std::unexpected{invite.error()};
        co_return dto::create_invite_response{
            .token = invite->token,
            .tenantId = invite->tenant_id,
            .role = invite->role,
            .expiresAtMs = invite->expires_at_ms,
        };
    }

    auto invite(framework::saas::workspace_invite candidate) const
        -> cnetmod::task<std::expected<framework::saas::workspace_invite, error>>
    {
        if (writer_)
        {
            const saas_workspace_invite_record row{
                .token = candidate.token,
                .tenant_id = candidate.tenant_id,
                .email = candidate.email,
                .role = candidate.role,
                .dept_id = candidate.dept_id,
                .expires_at_ms = candidate.expires_at_ms,
                .accepted = 0,
                .created_at = framework::now_ms()
            };
            if (!(co_await writer_->save_invite(row)))
                co_return std::unexpected{error::system_internal_error};
        }
        co_await directory_->hydrate_invite(candidate);
        co_return candidate;
    }
};

} // namespace cnetboot::tenant
