import std;
import cnetboot.framework.web.query;
import cnetmod.coro.generator;
import cnetboot.framework.web.sse_stream;
import cnetboot.framework.error;
import cnetmod.coro.task;
import cnetmod.protocol.http;
import cnetboot.framework.web.api_router;
import cnetboot.framework.web.idempotency;
import cnetboot.framework.web.schema_reflect;
import cnetboot.framework.web.test_client;
import cnetmod.json;
import cnetboot.framework.web.wire;
import cnetboot.ai.dto.llm_dto;
import cnetboot.billing.dto.checkout_dto;
import cnetboot.billing.dto.refund_dto;
import cnetboot.billing.dto.invoice_dto;
import cnetboot.billing.dto.settlement_dto;
import cnetboot.chat.dto.chat_session_dto;
import cnetboot.chat.dto.chat_message_dto;
import cnetboot.chat.domain.chat_domain;
import cnetboot.system.dto.auth_dto;
import cnetboot.system.dto.inspection_dto;
import cnetboot.system.domain.sys_menu;
import cnetboot.system.dto.role_dto;
import cnetboot.system.dto.user_dto;
import cnetboot.tenant.dto.api_key_dto;
import cnetboot.tenant.dto.webhook_dto;
import cnetboot.tenant.dto.workspace_dto;
import cnetboot.tenant.dto.job_dto;
import cnetboot.tenant.dto.oidc_dto;
import cnetboot.tenant.dto.tenant_control_dto;
import cnetboot.tenant.dto.file_dto;

namespace wire = cnetboot::framework::web::wire;

namespace wire_test {
enum class stage
{
    initial,
    active
};
struct extended
{
    stage state{};
    std::map<std::string, int> limits;
    std::unordered_map<std::string, bool> toggles;
    std::variant<int, std::string> selected;
    wire::bytes binary;
    wire::uuid id;
    wire::decimal amount;
    std::chrono::sys_time<std::chrono::milliseconds> created;
    std::string private_data;
    std::string renamed;
    static auto protobuf_name(std::string_view s) -> std::string_view
    {
        if (s == "private_data")
            return {};
        if (s == "renamed")
            return "old_name";
        return s;
    }
};

void check(bool ok)
{
    if (!ok)
        throw std::logic_error("DTO round trip failed");
}

std::map<std::string, std::string> catalog;

template <class T>
auto roundtrip(T input = {}) -> T
{
    wire::message<T> codec;
    codec.declare(catalog);
    auto bytes = codec.serialize(input);
    auto decoded = codec.parse(bytes);
    check(decoded && codec.serialize(*decoded) == bytes);
    return std::move(*decoded);
}

using event = cnetboot::framework::web::sse_event;
struct recording_writer
{
    std::string trace;
    bool connected{true};
    auto begin() -> cnetmod::task<bool>
    {
        trace += "start ";
        co_return true;
    }
    auto delta(std::string_view value) -> cnetmod::task<bool>
    {
        trace += value;
        co_return connected;
    }
    auto reasoning(std::string_view value) -> cnetmod::task<bool>
    {
        trace += value;
        co_return true;
    }
    auto done(std::string_view value) -> cnetmod::task<bool>
    {
        trace += value;
        co_return true;
    }
    auto error(cnetboot::framework::error::error_code) -> cnetmod::task<bool>
    {
        trace += "error ";
        co_return true;
    }
    auto finish() -> cnetmod::task<bool>
    {
        trace += "end";
        co_return true;
    }
};

auto scripted_events(event::kind terminal) -> cnetmod::async_generator<event>
{
    co_yield event{event::kind::reasoning, "reason "};
    co_yield event{event::kind::delta, "text "};
    co_yield event{terminal, "done "};
    co_yield event{event::kind::delta, "ignored"};
}

auto stream_trace(event::kind terminal, bool connected = true) -> std::string
{
    recording_writer writer{.connected = connected};
    auto events = scripted_events(terminal);
    cnetmod::sync_wait(cnetboot::framework::web::write_sse_events(writer, events, std::identity{}));
    return writer.trace;
}

} // namespace wire_test

int main()
{
    using namespace wire_test;
    check(stream_trace(event::kind::done) == "start reason text done end");
    check(stream_trace(event::kind::failure) == "start reason text error end");
    check(stream_trace(event::kind::done, false) == "start reason text ");
    namespace web = cnetboot::framework::web;
    using namespace cnetboot::system;
    check(web::query::path_id_as<std::int64_t>("4294967297") == 4294967297LL);
    check(!web::query::path_id_as<std::int64_t>("9223372036854775808"));
    const auto filter = [](std::string_view q) {
        return web::query::bind<audit_filter>(
            q,
            web::query::unknown_fields::ignore,
            web::query::optional("user_id", &audit_filter::user_id));
    };
    check(filter("user_id=4294967297&page=2")->user_id == 4294967297LL);
    check(!filter("user_id=bad") && !filter("user_id=1&user_id=2"));
    cnetmod::http::router routes;
    web::api_router api{routes};
    struct sample_service
    {
        auto handle(const login_request& dto) -> cnetmod::task<web::typed_api_result<logout_response>>
        {
            co_return logout_response{.revoked = !dto.username.empty()};
        }
    };
    api.post({.path = "/sample"}, std::make_shared<sample_service>(), &sample_service::handle);
    if (!wire::enabled())
    {
        check(routes.endpoints().size() == 1);
        return 0;
    }
    check(wire::export_proto(routes).contains("rpc POSTSample(LoginRequest) returns (LogoutReply)"));
    int hits = 0;
    api.post_json<login_request>(
        {.path = "/verify",
            .operation_id = "verify",
            .tag = "test",
            .idempotency_ttl_seconds = 30,
            .require_idempotency_key = true},
        [&](const login_request&,
            const wire::call& call) -> cnetmod::task<web::typed_api_result<logout_response>> {
            ++hits;
            co_return logout_response{.revoked = !call.cancelled()};
        });
    int uncertain_hits = 0;
    api.post_json<login_request>(
        {.path = "/uncertain",
            .operation_id = "uncertain",
            .tag = "test",
            .idempotency_ttl_seconds = 30,
            .require_idempotency_key = true},
        [&](const login_request&,
            const wire::call&) -> cnetmod::task<web::typed_api_result<logout_response>> {
            ++uncertain_hits;
            co_return std::unexpected{cnetboot::framework::error::error_code::system_commit_unknown};
        });
    auto store = std::make_shared<web::in_memory_idempotency_store>();
    web::test_client client{routes, {wire::adapt_errors(), web::idempotency_middleware(store)}};
    client.with_default_header("Authorization", "Bearer test")
        .with_default_header("Idempotency-Key", "same");
    auto first = client.request(
        "POST",
        "/verify",
        R"({"password":"p","username":"u"})",
        {{"Content-Type", "application/json"}});
    check(first.status == 200);
    auto pb = wire::message<login_request>{}.serialize({"u", "p"});
    std::string frame(5, char{});
    frame[4] = static_cast<char>(pb.size());
    (void)client.request(
        "POST",
        "/cnetboot.v1.TestService/Uncertain",
        frame + pb,
        {{"Content-Type", "application/grpc"}},
        true);
    auto unresolved = client.request(
        "POST",
        "/uncertain",
        R"({"password":"p","username":"u"})",
        {{"Content-Type", "application/json"}});
    check(
        uncertain_hits == 1 && unresolved.status == 500 &&
        unresolved.body.contains("SYSTEM.COMMIT_UNKNOWN"));
    auto again = client.request(
        "POST",
        "/cnetboot.v1.TestService/Verify",
        frame + pb,
        {{"Content-Type", "application/grpc"}},
        true);
    check(again.status == 200 && hits == 1 && again.header("X-Idempotent-Replayed") == "true");
    check(again.body.size() > 5 && wire::message<logout_response>{}.parse(again.body.substr(5))->revoked);
    auto mismatch = client.request(
        "POST",
        "/verify",
        R"({"password":"p","username":"other"})",
        {{"Content-Type", "application/json"}});
    check(mismatch.status == 409 && hits == 1);
    client.with_default_header("Idempotency-Key", "reverse");
    auto other = client.request(
        "POST",
        "/cnetboot.v1.TestService/Verify",
        frame + pb,
        {{"Content-Type", "application/grpc"}},
        true);
    auto replay = client.request(
        "POST",
        "/verify",
        R"({"username":"u", "password":"p"})",
        {{"Content-Type", "application/json"}});
    check(other.status == 200 && replay.body == first.body && hits == 2);
    std::println("PASS bidirectional JSON and gRPC idempotency and conflicting payload");
    const std::array packed{wire::field{1, "items", "repeated int32"}};
    auto numbers = wire::decode(packed, std::string_view{"\x0a\x03\x01\xac\x02", 5});
    check(numbers && numbers->size() == 2 && std::get<std::uint64_t>(numbers->rbegin()->second) == 300);
    check(!wire::decode(packed, std::string_view{"\x0a\x01\xac", 3}));
    roundtrip<cnetboot::ai::dto::llm_key_dto>();
    roundtrip<cnetboot::ai::dto::llm_model_capability_dto>();
    roundtrip<cnetboot::ai::dto::llm_provider_dto>();
    roundtrip<cnetboot::ai::dto::llm_catalog_response>();
    roundtrip<cnetboot::billing::dto::checkout_request>();
    roundtrip<cnetboot::billing::dto::checkout_response>();
    roundtrip<cnetboot::billing::dto::refund_request>();
    roundtrip<cnetboot::billing::dto::refund_response>();
    roundtrip<cnetboot::billing::dto::invoice_response>();
    roundtrip<cnetboot::billing::dto::webhook_ack_response>();
    roundtrip<cnetboot::chat::dto::chat_session_request>();
    roundtrip<cnetboot::chat::dto::chat_message_request>();
    roundtrip<cnetboot::chat::dto::chat_session_response>();
    roundtrip<cnetboot::chat::dto::chat_message_response>();
    roundtrip<cnetboot::chat::dto::chat_stream_done_response>();
    roundtrip<cnetboot::chat::dto::chat_turn_response>();
    roundtrip<cnetboot::system::login_request>();
    roundtrip<cnetboot::system::email_registration_request>();
    roundtrip<cnetboot::system::email_registration_response>();
    roundtrip<cnetboot::system::refresh_request>();
    roundtrip<cnetboot::system::token_response>();
    roundtrip<cnetboot::system::logout_response>();
    roundtrip<cnetboot::system::role_dto>();
    roundtrip<cnetboot::system::menu_dto>();
    roundtrip<cnetboot::system::authorization_dto>();
    roundtrip<cnetboot::system::admin_role_item>();
    roundtrip<cnetboot::system::admin_role_page>();
    roundtrip<cnetboot::system::admin_permission>();
    roundtrip<cnetboot::system::admin_permission_tree>();
    {
        const std::vector<cnetboot::system::sys_menu> menus{
            {.menu_id = 3, .parent_id = 1, .menu_type = "C"},
            {.menu_id = 1, .menu_type = "M"},
            {.menu_id = 2, .parent_id = 1, .menu_type = "F"},
            {.menu_id = 1, .parent_id = 2},
            {.menu_id = 4, .parent_id = 999},
        };
        const auto tree = cnetboot::system::to_permission_tree(menus);
        check(
            tree.size() == 1 && tree[0].type == "directory" && tree[0].children.size() == 2 &&
            tree[0].children[0].id == 3 && tree[0].children[1].id == 2 &&
            tree[0].children[1].children.empty());
        check(cnetboot::system::to_permissions(menus).size() == menus.size());
    }
    roundtrip<cnetboot::system::audit_record_item>();
    roundtrip<cnetboot::system::audit_page_response>();
    roundtrip<cnetboot::system::online_session_item>();
    roundtrip<cnetboot::system::login_history_item>();
    roundtrip<cnetboot::system::revocation_count>();
    roundtrip<cnetboot::system::runtime_setting_item>();
    roundtrip<cnetboot::system::user_dto>();
    roundtrip<cnetboot::system::user_page_response>();
    roundtrip<cnetboot::tenant::dto::create_api_key_request>();
    roundtrip<cnetboot::tenant::dto::create_api_key_response>();
    roundtrip<cnetboot::tenant::dto::revoke_api_key_response>();
    roundtrip<cnetboot::tenant::dto::create_webhook_request>();
    roundtrip<cnetboot::tenant::dto::create_webhook_response>();
    roundtrip<cnetboot::tenant::dto::create_invite_request>();
    roundtrip<cnetboot::tenant::dto::create_invite_response>();
    roundtrip<cnetboot::tenant::dto::async_job_response>();
    roundtrip<cnetboot::tenant::dto::oidc_authorize_response>();
    roundtrip<cnetboot::tenant::dto::oidc_callback_request>();
    roundtrip<cnetboot::tenant::dto::workspace_membership_item>();
    roundtrip<cnetboot::tenant::dto::oidc_callback_response>();
    roundtrip<cnetboot::tenant::dto::tenant_action_request>();
    roundtrip<cnetboot::tenant::dto::tenant_suspend_response>();
    roundtrip<cnetboot::tenant::dto::tenant_export_response>();
    roundtrip<cnetboot::tenant::dto::file_upload_response>();
    roundtrip<cnetboot::tenant::dto::file_delete_response>();
    roundtrip<cnetboot::tenant::dto::multipart_init_request>();
    roundtrip<cnetboot::tenant::dto::multipart_init_response>();
    roundtrip<cnetboot::tenant::dto::multipart_part_response>();
    roundtrip<cnetboot::tenant::dto::multipart_abort_response>();
    extended extra{
        .state = stage::active,
        .limits = {{"a", -4}},
        .toggles = {{"dark", true}},
        .selected = std::string{"selected"},
        .binary = {std::byte{0}, std::byte{255}},
        .id = {std::byte{15}},
        .amount = {"-123456789012345678901234567890.00001"},
        .created = std::chrono::sys_time<std::chrono::milliseconds>{std::chrono::milliseconds{-14}},
        .private_data = "private",
        .renamed = "kept"
    };
    auto encoded = web::encode_typed_json(extra);
    check(encoded && !encoded->contains("private_data"));
    auto restored = web::decode_request_body<extended>(*encoded);
    check(
        restored && restored->amount.value == extra.amount.value && restored->selected == extra.selected &&
        restored->binary == extra.binary && restored->state == extra.state &&
        restored->limits == extra.limits);
    check(!web::json_schema_for<extended>()["properties"].contains("private_data"));
    auto copy = roundtrip(extra);
    check(
        copy.state == extra.state && copy.limits == extra.limits && copy.toggles == extra.toggles &&
        copy.selected == extra.selected && copy.binary == extra.binary && copy.id == extra.id &&
        copy.amount.value == extra.amount.value && copy.created == extra.created &&
        copy.private_data.empty() && copy.renamed == "kept");
    check(!wire::decimal::valid("1.0e4") && !wire::decimal::valid("1.2.3"));
    auto extended_name = wire::codec::name<extended>();
    check(
        catalog.at(extended_name).contains("old_name") &&
        !catalog.at(extended_name).contains("private_data"));
    using namespace cnetboot::chat::dto;
    roundtrip<chat_page_response<chat_session_response>>();
    roundtrip<chat_page_response<chat_message_response>>();
    auto chat = roundtrip(
        chat_message_request{
            .context = cnetmod::json::document::parse(R"({"x":[1,2]})"),
            .stream = false,
            .thinkingBudget = -3
        });
    check(chat.context && chat.context->is_object() && chat.stream == false && chat.thinkingBudget == -3);
    check(!to_command(chat));
    chat.content = "hello";
    const auto command = to_command(chat);
    check(
        command && command->value().reference_context == R"({"x":[1,2]})" &&
        command->value().thinking_budget == -3);
    chat.context = cnetmod::json::document::parse("42");
    check(!to_command(chat));
    chat.context = cnetmod::json::document::parse("[]");
    chat.content = std::string(cnetboot::chat::max_message_characters, 'x');
    const auto boundary = to_command(chat);
    check(boundary && boundary->value().reference_context.empty());
    chat.content->push_back('x');
    check(!to_command(chat));
    check(roundtrip(chat_session_request{.temperature = 0.625}).temperature == 0.625);

    using cnetboot::tenant::dto::create_api_key_request;
    auto empty = roundtrip(create_api_key_request{.scopes = std::vector<std::string>{}});
    check(empty.scopes && empty.scopes->empty() && !roundtrip<create_api_key_request>().scopes);
    check(
        roundtrip(create_api_key_request{.scopes = std::vector<std::string>{"a", "b"}}).scopes->at(1) ==
        "b");

    using cnetboot::system::menu_dto;
    check(roundtrip(menu_dto{.children = {{.id = 123}}}).children.at(0).id == 123);
    menu_dto tree;
    for (int i = 0; i < 66; ++i)
    {
        menu_dto parent;
        parent.children.push_back(std::move(tree));
        tree = std::move(parent);
    }
    try
    {
        (void)wire::message<menu_dto>{}.serialize(tree);
        return 2;
    }
    catch (const std::length_error&)
    {}

    const auto old =
        "message Sample {\n  string label = 7;\n  reserved 11; // removed\n  reserved \"removed\";\n}\n";
    auto a = wire::resolve("Sample", {{0, "total", "uint64"}, {0, "label", "string"}}, old);
    auto b = wire::resolve("Sample", {{0, "label", "string"}, {0, "total", "uint64"}}, old);
    check(a[1].number == 7 && a[0].number == b[1].number && a[0].number != 11);
    for (const auto& name : {"label", "removed"})
    {
        try
        {
            (void)wire::resolve("Sample", {{0, name, "bool"}}, old);
            return 3;
        }
        catch (const std::logic_error&)
        {}
    }
    std::println("Verified {} protobuf message layouts", catalog.size());
}
