module;

#include <cnetmod/json_codec.hpp>

export module cnetboot.bootstrap.identity;

export import cnetboot.bootstrap.kernel;

import std;
import cnetmod.application;
import cnetmod.json;
import cnetboot.system.service.login_guard;

export namespace cnetboot::bootstrap {

struct identity_options
{
    cnetboot::system::login_protection_options login;
    std::int64_t principal_cache_seconds{30};
};

class identity_module final : public cnetboot_module
{
public:
    [[nodiscard]] auto name() const -> std::string_view override;
    void configure_options(cnetmod::application::options_registry& options) override;
    [[nodiscard]] auto register_components(
        cnetmod::application::registration_context& context)
        -> std::expected<void, std::string> override;
    [[nodiscard]] auto compose(cnetmod::application::composition_context& context)
        -> std::expected<void, std::string> override;
    void declare_offline_contract(const offline_contract_context& context) const override;
};

} // namespace cnetboot::bootstrap

CNETMOD_JSON(cnetboot::bootstrap::identity_options,
    CNETMOD_JSON_FIELD(login),
    CNETMOD_JSON_FIELD(principal_cache_seconds))
