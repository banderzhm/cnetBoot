
export module cnetboot.framework.saas.tenant_lifecycle;

import std;
import cnetmod.coro.generator;
import cnetmod.coro.task;
import cnetboot.framework.error;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.storage.object_storage;

export namespace cnetboot::framework::saas {


struct export_record
{
    std::string module_name;
    std::string entity_type;
    std::string record_id;
    std::string json_payload;
};


struct export_summary
{
    std::size_t record_count{};
    cnetboot::framework::storage::stored_object artifact;
};


/**
 * @brief Inverted tenant lifecycle hook implemented by each business module.
 *
 * Adding a new module requires only registering one participant; tenant
 * provisioning, suspension, streaming GDPR export, and offboarding purge
 * automatically cover it without central table coupling.
 */
class tenant_lifecycle_participant
{
public:
    virtual ~tenant_lifecycle_participant() = default;

    [[nodiscard]] virtual auto name() const noexcept -> std::string_view = 0;

    [[nodiscard]] virtual auto on_provision(const tenant_scope& scope)
        -> cnetmod::task<std::expected<void, cnetboot::framework::error::error_code>>
    {
        (void)scope;
        co_return std::expected<void, cnetboot::framework::error::error_code>{};
    }

    [[nodiscard]] virtual auto on_suspend(const tenant_scope& scope)
        -> cnetmod::task<std::expected<void, cnetboot::framework::error::error_code>>
    {
        (void)scope;
        co_return std::expected<void, cnetboot::framework::error::error_code>{};
    }

    [[nodiscard]] virtual auto on_export(const tenant_scope& scope)
        -> cnetmod::async_generator<export_record>
    {
        (void)scope;
        co_return;
    }

    [[nodiscard]] virtual auto on_purge(const tenant_scope& scope)
        -> cnetmod::task<std::expected<void, cnetboot::framework::error::error_code>>
    {
        (void)scope;
        co_return std::expected<void, cnetboot::framework::error::error_code>{};
    }
};


class tenant_lifecycle_coordinator
{
public:
    void register_participant(std::shared_ptr<tenant_lifecycle_participant> participant);

    [[nodiscard]] auto provision(const tenant_scope& scope) const
        -> cnetmod::task<std::expected<void, cnetboot::framework::error::error_code>>;

    [[nodiscard]] auto suspend(const tenant_scope& scope) const
        -> cnetmod::task<std::expected<void, cnetboot::framework::error::error_code>>;

    [[nodiscard]] auto stream_export(const tenant_scope& scope) const
        -> cnetmod::async_generator<export_record>;

    [[nodiscard]] auto export_to_storage(const tenant_scope& scope,
        cnetboot::framework::storage::object_storage& storage,
        std::string_view object_key) const
        -> cnetmod::task<std::expected<export_summary,
            cnetboot::framework::error::error_code>>;

    /// Runs participants in reverse registration order to respect dependencies.
    [[nodiscard]] auto purge(const tenant_scope& scope) const
        -> cnetmod::task<std::expected<void, cnetboot::framework::error::error_code>>;

private:
    std::vector<std::shared_ptr<tenant_lifecycle_participant>> participants_;
};

} // namespace cnetboot::framework::saas
