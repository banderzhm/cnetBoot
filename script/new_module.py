"""Generate a standalone cnetBoot module consumer without changing framework sources."""
import argparse
from pathlib import Path
import re
import sys

IMPORTS = r"""import std;
import cnetmod.core.net_init;
import cnetmod.coro.task;
import cnetboot.bootstrap.application;
import cnetboot.bootstrap.kernel;
import cnetboot.bootstrap.static_application;
import cnetboot.framework.web.api_router;
#ifdef CNETBOOT_MODULE_SELF_TEST
import cnetboot.bootstrap.module_test_context;
import cnetboot.framework.web.test_client;
import cnetboot.framework.web.wire;
#endif

namespace boot = cnetboot::bootstrap;
namespace web = cnetboot::framework::web;

"""
DTO = r"""struct @TYPE@Request { std::string value; };
struct @TYPE@Reply { std::string value; };"""
SERVICE = r"""struct service
{
    auto echo(const @TYPE@Request& request) -> cnetmod::task<web::typed_api_result<@TYPE@Reply>>
    {
        co_return @TYPE@Reply{request.value};
    }
};"""
CONTROLLER = r"""struct extension final : boot::module<extension, service>
{
    static constexpr std::string_view module_name{"@NAME@"};
    using dependencies = boot::requires_modules<boot::platform_module>;

    static void bind(boot::module_builder& module)
    {
        module.service<service>().post<&service::echo>({.path = "/@NAME@/echo", .summary = "Echo the submitted value",
            .operation_id = "Echo@TYPE@",
            .tag = "@NAME@", .is_anonymous = true});
    }
};"""
SELF_TEST = r"""        boot::module_test_context<app_@NAME@::extension> test;
        auto client = test.client();
        auto response = client.request("POST", "/@NAME@/echo", R"({"value":"probe"})",
            {{"Content-Type", "application/json"}});
        if (response.status != 200 || !response.body.contains("probe")) return 1;
        if (web::wire::enabled() && !test.proto().contains("rpc Echo@TYPE@(")) return 2;"""
MAIN = r"""int main(int argc, char** argv)
{
    cnetmod::net_init network;
#ifdef CNETBOOT_MODULE_SELF_TEST
    if (argc == 2 && std::string_view{argv[1]} == "--self-test")
    {
@SELF_TEST@
        std::println("PASS @NAME@ isolated module");
        return 0;
    }
#endif
    boot::bootstrap_options options;
    options.app_name = "@NAME@";
    options.api_title = "@TYPE@ API";
    options.kernel_only = @KERNEL_ONLY@;
    options.extra_modules = [] {
        return std::vector<std::shared_ptr<boot::cnetboot_module>>{
            std::make_shared<app_@NAME@::extension>()};
    };
    return boot::dispatch_cli(argc, argv, options);
}
"""

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("name")
parser.add_argument("--crud", action="store_true", help="Generate a tenant-scoped CRUD resource for a SaaS or full host")
parser.add_argument("--out", type=Path, help="New directory for a CMake subproject")
args = parser.parse_args()
if not re.fullmatch(r"[a-z][a-z0-9]*(?:_[a-z][a-z0-9]*)*", args.name):
    parser.error("Use lower_snake_case starting with a letter")
name = args.name
if name in {"platform", "host_finalizer", "cnetboot", "tenant", "identity", "billing", "chat", "ai"}:
    parser.error("Choose a name distinct from framework-owned modules and targets")
stem = name if args.crud else "echo"
service_imports = ""
if args.crud:
    IMPORTS = """import cnetboot.bootstrap.tenant;
import cnetboot.bootstrap.identity;
import cnetmod.application;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.tenant;
""" + IMPORTS
    service_imports = """import cnetboot.framework.error;
import cnetboot.framework.pagination;
import cnetboot.framework.web.resource_engine;
"""
    DTO = """struct @TYPE@Record
{
    std::uint64_t id{};
    std::string tenant_id;
    std::string value;
};"""
    SERVICE = r"""struct resource
{
    using entity = @TYPE@Record;
    static constexpr std::string_view base_path = "/api/v1/@NAME@";
    static constexpr std::string_view tag = "@NAME@";
    static constexpr std::string_view perm_prefix = "@NAME@";
    static constexpr auto id_field = &entity::id;
    static constexpr auto tenant_field = &entity::tenant_id;
    static constexpr auto readable = web::fields<&entity::id, &entity::value>;
    static constexpr auto writable = web::fields<&entity::value>;
    static constexpr auto filterable = web::fields<&entity::value>;
};

// Process-local example. Replace the store for durable deployments.
class service
{
    using entity = resource::entity;
    using error = cnetboot::framework::error::error_code;
    using page = cnetboot::framework::pagination::page_result<entity>;
    template<class T> using result = cnetmod::task<std::expected<T, error>>;
    std::mutex mutex_;
    std::map<std::uint64_t, entity> rows_;
    std::uint64_t sequence_{};
public:
    using resource_spec = resource;

    auto list(std::string_view tenant, const cnetboot::framework::pagination::resource_query& q)
        -> result<page>
    {
        page out{.page = q.page.page, .page_size = q.page.page_size};
        const auto filter = q.filters.find("value");
        std::lock_guard guard{mutex_};
        for (const auto& [id, row] : rows_)
        {
            if (row.tenant_id != tenant || (filter != q.filters.end() && filter->second != row.value)) continue;
            if (out.total++ >= q.page.offset() && out.items.size() < static_cast<std::size_t>(q.page.page_size))
                out.items.push_back(row);
        }
        co_return out;
    }

    auto find(std::string_view tenant, const std::uint64_t& id) -> result<std::optional<entity>>
    {
        std::lock_guard guard{mutex_};
        auto it = rows_.find(id);
        if (it == rows_.end() || it->second.tenant_id != tenant) co_return std::optional<entity>{};
        co_return std::optional<entity>{it->second};
    }

    auto save(entity row, bool create) -> result<entity>
    {
        std::lock_guard guard{mutex_};
        if (create) row.id = ++sequence_;
        else if (auto it = rows_.find(row.id); it == rows_.end() || it->second.tenant_id != row.tenant_id)
            co_return std::unexpected{error::request_not_found};
        rows_.insert_or_assign(row.id, row);
        co_return row;
    }

    auto remove(std::string_view tenant, const std::uint64_t& id) -> result<bool>
    {
        std::lock_guard guard{mutex_};
        auto it = rows_.find(id);
        if (it == rows_.end() || it->second.tenant_id != tenant) co_return false;
        rows_.erase(it);
        co_return true;
    }
};"""
    CONTROLLER = r"""struct extension final : boot::module<extension, service>
{
    static constexpr std::string_view module_name{"@NAME@"};
    static constexpr bool needs_business_platform = true;
    using dependencies = boot::requires_modules<boot::tenant_module, boot::identity_module>;

    static void bind(boot::module_builder& module)
    {
        module.service<service>().crud();
    }
};"""
    SELF_TEST = r"""        namespace saas = cnetboot::framework::saas;
        cnetmod::application::component_collection overrides;
        auto capsules = std::make_shared<saas::tenant_capsule_store>();
        capsules->put({.tenant_id = "default", .plan = "pro"});
        capsules->put({.tenant_id = "other", .plan = "pro"});
        overrides.instance<saas::tenant_capsule_store>(capsules);
        boot::module_test_context<app_@NAME@::extension> test{std::move(overrides)};
        auto client = test.client({cnetboot::framework::tenant::tenant_middleware()});
        auto created = client.request("POST", "/api/v1/@NAME@", R"({"value":"probe","tenant_id":"other"})",
            {{"Content-Type", "application/json"}});
        if (created.status != 200 || !created.body.contains("probe") || created.body.contains("tenant_id")) return 1;
        if (client.get("/api/v1/@NAME@/1", {{"X-Tenant-ID", "other"}}).status != 404) return 2;
        if (!client.get("/api/v1/@NAME@/1").body.contains("probe")) return 3;
        auto changed = client.request("PATCH", "/api/v1/@NAME@/1", R"({"value":"changed"})",
            {{"Content-Type", "application/json"}});
        if (changed.status != 200 || !client.get("/api/v1/@NAME@?value=changed").body.contains("changed")) return 4;
        if (client.del("/api/v1/@NAME@/1").status != 200 || client.get("/api/v1/@NAME@/1").status != 404) return 5;
        if (test.schema().operations().size() != 5) return 6;
        if (web::wire::enabled() && !test.proto().contains("ResourcePage")) return 7;"""
    IMPORTS = "import cnetboot.framework.web.openapi;\n" + IMPORTS

MAIN = MAIN.replace("@SELF_TEST@", SELF_TEST).replace("@KERNEL_ONLY@", "false" if args.crud else "true")


def render(text):
    return text.replace("@NAME@", name).replace("@TYPE@", name.title().replace("_", ""))


def namespace(body):
    return f"namespace app_{name} {{\n{render(body)}\n}}\n"


if args.out:
    args.out.mkdir(parents=True, exist_ok=False)
    (args.out / "migrations").mkdir()
    package = args.out / "modules" / name
    prefix = f"app_{name}"
    units = {
        "dto": ("import std;", DTO),
        "service": (service_imports + f"import std;\nimport cnetmod.coro.task;\nimport cnetboot.framework.web.api_router;\n"
                    f"import {prefix}.dto.{stem}_dto;\nnamespace web = cnetboot::framework::web;", SERVICE),
        "controller": (f"import {prefix}.service.{stem}_service;\n" + IMPORTS, CONTROLLER),
    }
    for role, (imports, body) in units.items():
        (package / role).mkdir(parents=True)
        (package / role / f"{stem}_{role}.cppm").write_text(
            f"export module {prefix}.{role}.{stem}_{role};\n\n{imports}\n\nexport " + namespace(body), encoding="utf8")
    (args.out / "main.cpp").write_text(
        f"import {prefix}.controller.{stem}_controller;\n" + IMPORTS + render(MAIN), encoding="utf8")
    (args.out / "CMakeLists.txt").write_text(
        ('if(NOT CNETBOOT_SERVER_PROFILE MATCHES "^(saas|full)$")\n'
         '    message(FATAL_ERROR "CRUD modules need the saas or full server profile")\n'
         'endif()\n' if args.crud else '') +
        f"add_executable({name}_server main.cpp)\n"
        f"target_sources({name}_server PRIVATE FILE_SET CXX_MODULES FILES\n"
        + "".join(f"    modules/{name}/{role}/{stem}_{role}.cppm\n" for role in units)
        + ")\n"
        f"target_link_libraries({name}_server PRIVATE cnetmod::runtime cnetboot::bootstrap)\n"
        'cnetboot_configure_profile("${CMAKE_CURRENT_BINARY_DIR}" ' +
        ('"${CNETBOOT_SERVER_PROFILE}"' if args.crud else 'kernel') +
        ' EXTENSION_ROOT "${CMAKE_CURRENT_SOURCE_DIR}")\n'
        'if(BUILD_TESTING)\n'
        f'    target_compile_definitions({name}_server PRIVATE CNETBOOT_MODULE_SELF_TEST)\n'
        f'    add_test(NAME {name}_self_test COMMAND {name}_server --self-test)\n'
        'endif()\n', encoding="utf8")
else:
    sys.stdout.write(service_imports + IMPORTS + namespace("\n\n".join((DTO, SERVICE, CONTROLLER))) + render(MAIN))
