
export module cnetboot.framework.web.openapi;

import std;
import cnetmod.json;

export namespace cnetboot::framework::web {

enum class route_mode { live, contract };

template<class... Dependencies>
bool route_enabled(route_mode mode, const Dependencies&... dependencies)
{
    return mode == route_mode::contract || (static_cast<bool>(dependencies) && ...);
}

struct openapi_info
{
    std::string title{"cnetBoot SaaS API"};
    std::string version{"1.0.0"};
    std::string description;
};

struct openapi_parameter
{
    std::string name;
    std::string in{"query"}; ///< "path", "query", "header"
    std::string schema_type{"string"};
    bool required{false};
    std::string description;
};

struct openapi_operation
{
    std::string method; ///< "get", "post", "patch", "put", "delete"
    std::string path;   ///< e.g. "/api/v1/chat/sessions/{id}"
    std::string summary;
    std::string operation_id;
    std::vector<std::string> tags;
    std::vector<openapi_parameter> parameters;
    std::string permission;
    bool requires_auth{true};
    int success_status{200};
    std::optional<cnetmod::json::document> request_schema{};
    std::optional<cnetmod::json::document> response_schema{};
    bool binary_request{false};
    bool binary_response{false};
    bool event_stream{false};
    bool optional_body{false};
    std::string rpc_path{};
    bool external_callback{};
};

class openapi_builder
{
public:
    explicit openapi_builder(openapi_info info = {});

    auto add_operation(openapi_operation op) -> openapi_builder&;

    [[nodiscard]] auto info() const noexcept -> const openapi_info& { return info_; }
    [[nodiscard]] auto operations() const noexcept
        -> const std::vector<openapi_operation>& { return operations_; }

    [[nodiscard]] auto build_document() const -> cnetmod::json::document;

private:
    openapi_info info_;
    std::vector<openapi_operation> operations_;
};

} // namespace cnetboot::framework::web
