"""Generate a standalone cnetBoot module consumer without changing framework sources."""
import argparse
from pathlib import Path
import re
import sys

SOURCE = r"""
import std;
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

namespace app_@NAME@ {
struct @TYPE@Request { std::string value; };
struct @TYPE@Reply { std::string value; };

struct service
{
    auto echo(const @TYPE@Request& request) -> cnetmod::task<web::typed_api_result<@TYPE@Reply>>
    {
        co_return @TYPE@Reply{request.value};
    }
};

struct extension final : boot::service_module<extension, service>
{
    static constexpr std::string_view module_name{"@NAME@"};
    using dependencies = boot::requires_modules<boot::platform_module>;

    static void bind(boot::service_routes<service>& routes)
    {
        routes.post({.path = "/@NAME@/echo", .operation_id = "Echo@TYPE@",
            .tag = "@NAME@", .is_anonymous = true}, &service::echo);
    }
};
}

int main(int argc, char** argv)
{
    cnetmod::net_init network;
#ifdef CNETBOOT_MODULE_SELF_TEST
    if (argc == 2 && std::string_view{argv[1]} == "--self-test")
    {
        boot::module_test_context<app_@NAME@::extension> test;
        auto client = test.client();
        auto response = client.request("POST", "/@NAME@/echo", R"({"value":"probe"})",
            {{"Content-Type", "application/json"}});
        if (response.status != 200 || !response.body.contains("probe")) return 1;
        if (web::wire::enabled() && !test.proto().contains("rpc Echo@TYPE@(")) return 2;
        std::println("PASS @NAME@ isolated module");
        return 0;
    }
#endif
    boot::bootstrap_options options;
    options.app_name = "@NAME@";
    options.api_title = "@TYPE@ API";
    options.kernel_only = true;
    options.extra_modules = [] {
        return std::vector<std::shared_ptr<boot::cnetboot_module>>{
            std::make_shared<app_@NAME@::extension>()};
    };
    return boot::dispatch_cli(argc, argv, options);
}
"""

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("name")
parser.add_argument("--out", type=Path, help="New directory for a CMake subproject")
args = parser.parse_args()
if not re.fullmatch(r"[a-z][a-z0-9]*(?:_[a-z][a-z0-9]*)*", args.name):
    parser.error("Use lower_snake_case starting with a letter")
name = args.name
if name in {"platform", "rpc_stream_registry", "cnetboot"}:
    parser.error("Choose a name distinct from framework-owned modules and targets")
source = SOURCE.replace("@NAME@", name).replace("@TYPE@", name.title().replace("_", ""))
if args.out:
    args.out.mkdir(parents=True, exist_ok=False)
    for directory in ("migrations", "mapper"):
        (args.out / directory).mkdir()
    (args.out / "main.cpp").write_text(source, encoding="utf8")
    (args.out / "CMakeLists.txt").write_text(
        f"add_executable({name}_server main.cpp)\n"
        f"target_link_libraries({name}_server PRIVATE cnetmod::runtime cnetboot::bootstrap)\n"
        'cnetboot_configure_profile("${CMAKE_CURRENT_BINARY_DIR}" kernel EXTENSION_ROOT "${CMAKE_CURRENT_SOURCE_DIR}")\n'
        'if(BUILD_TESTING)\n'
        f'    target_compile_definitions({name}_server PRIVATE CNETBOOT_MODULE_SELF_TEST)\n'
        f'    add_test(NAME {name}_self_test COMMAND {name}_server --self-test)\n'
        'endif()\n', encoding="utf8")
else:
    sys.stdout.write(source)
