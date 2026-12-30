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
source = SOURCE.replace("@NAME@", name).replace("@TYPE@", name.title().replace("_", ""))
if args.out:
    args.out.mkdir(parents=True, exist_ok=False)
    (args.out / "main.cpp").write_text(source, encoding="utf8")
    (args.out / "CMakeLists.txt").write_text(
        f"add_executable({name}_server main.cpp)\n"
        f"target_link_libraries({name}_server PRIVATE cnetmod::runtime cnetboot::bootstrap)\n"
        'cnetboot_configure_profile("${CMAKE_CURRENT_BINARY_DIR}" kernel)\n', encoding="utf8")
else:
    sys.stdout.write(source)
