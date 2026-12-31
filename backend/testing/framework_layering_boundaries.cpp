import std;
import cnetmod.core.log;

namespace {

struct expectations
{
    int failures{};

    void require(bool value, std::string_view message)
    {
        if (value)
            return;
        ++failures;
        logger::error{"FAILED: {}", message};
    }
};

[[nodiscard]] auto normalized(const std::filesystem::path& path) -> std::string
{
    auto value = path.generic_string();
    std::ranges::transform(value, value.begin(), [](unsigned char ch) {
        return static_cast<char>(std::tolower(ch));
    });
    return value;
}

[[nodiscard]] auto cpp_source(const std::filesystem::path& path) -> bool
{
    static const std::set<std::string> extensions{
        ".c",
        ".h",
        ".hh",
        ".hpp",
        ".hxx",
        ".inl",
        ".inc",
        ".ipp",
        ".tpp",
        ".cc",
        ".cpp",
        ".cxx",
        ".cppm",
        ".cxxm",
        ".ccm",
        ".ixx",
        ".mpp",
        ".mm",
        ".cu",
        ".cuh"
    };
    return extensions.contains(normalized(path.extension()));
}

[[nodiscard]] auto source_file(const std::filesystem::path& path) -> bool
{
    const auto extension = path.extension().string();
    return cpp_source(path) || extension == ".xml" || extension == ".sql" || extension == ".yaml" ||
        extension == ".yml" || extension == ".md" || extension == ".ps1" || extension == ".sh";
}

[[nodiscard]] auto read_text(const std::filesystem::path& path) -> std::string
{
    std::ifstream input{path, std::ios::binary};
    return {std::istreambuf_iterator<char>{input}, std::istreambuf_iterator<char>{}};
}

// Skip comments and literals, preserving line numbers for diagnostics.
[[nodiscard]] auto code_tokens(std::string_view input) -> std::string
{
    std::string code;
    code.reserve(input.size());
    while (!input.empty())
    {
        if (input.starts_with("//") || input.starts_with("/*"))
        {
            const bool line = input[1] == '/';
            const auto end = input.find(line ? "\n" : "*/", 2);
            if (end == input.npos)
                break;
            code.append(std::ranges::count(input.substr(0, end + (line ? 1 : 2)), '\n'), '\n');
            input.remove_prefix(end + (line ? 1 : 2));
            code += ' ';
        }
        else if (input.starts_with("r\"") && input.find('(') <= 18)
        {
            const auto open = input.find('(');
            const auto delimiter = input.substr(2, open - 2);
            const auto suffix = ")" + std::string{delimiter} + "\"";
            const auto end = input.find(suffix, open + 1);
            if (end == input.npos || delimiter.find_first_of(" \t\n\\)") != delimiter.npos)
            {
                code += input.front();
                input.remove_prefix(1);
                continue;
            }
            const auto length = end + suffix.size();
            code.append(std::ranges::count(input.substr(0, length), '\n'), '\n');
            input.remove_prefix(length);
            code += ' ';
        }
        else if (input.front() == '\'' && input.size() >= 3 &&
            (input[2] == '\'' || (input[1] == '\\' && input.size() >= 4 && input[3] == '\'')))
        {
            input.remove_prefix(input[1] == '\\' ? 4 : 3);
            code += ' ';
        }
        else if (input.front() == '"')
        {
            input.remove_prefix(1);
            while (!input.empty())
            {
                const auto ch = input.front();
                input.remove_prefix(1);
                if (ch == '"')
                    break;
                if (ch == '\n')
                    code += '\n';
                if (ch == '\\' && !input.empty())
                    input.remove_prefix(1);
            }
            code += ' ';
        }
        else
        {
            code += input.front();
            input.remove_prefix(1);
        }
    }
    return code;
}

[[nodiscard]] auto is_cjk_lead(std::string_view text, std::size_t offset) noexcept -> bool
{
    const auto first = static_cast<unsigned char>(text[offset]);
    if (first < 0xE3 || first > 0xE9 || offset + 2 >= text.size())
        return false;
    const auto second = static_cast<unsigned char>(text[offset + 1]);
    const auto third = static_cast<unsigned char>(text[offset + 2]);
    if ((second & 0xC0U) != 0x80U || (third & 0xC0U) != 0x80U)
        return false;
    const auto codepoint = ((first & 0x0FU) << 12U) | ((second & 0x3FU) << 6U) | (third & 0x3FU);
    return codepoint >= 0x3400U && codepoint <= 0x9FFFU;
}

[[nodiscard]] auto contains_cjk(std::string_view text) noexcept -> bool
{
    for (std::size_t index = 0; index < text.size(); ++index)
        if (is_cjk_lead(text, index))
            return true;
    return false;
}

} // namespace

auto main() -> int
{
    expectations expect;
    const auto root = std::filesystem::current_path();
    const auto modules = root / "modules";
    const auto repository_instructions = root.parent_path() / "AGENTS.md";
    const auto build_definition = root / "CMakeLists.txt";

    expect.require(std::filesystem::exists(repository_instructions), "repository AGENTS.md must exist");
    if (std::filesystem::exists(repository_instructions))
    {
        const auto instructions = read_text(repository_instructions);
        expect.require(
            instructions.contains("3rdparty/cnetmod/AGENTS.md") &&
                instructions.contains("must read the latest"),
            "AI instructions must require reading the latest cnetmod AGENTS.md in full");
        expect.require(
            instructions.contains("wsl_clang_3rdparty_build.sh") &&
                instructions.contains("windows_3rdparty_build.ps1"),
            "build instructions must require prebuilding cnetmod before the backend");
    }

    const auto repository_root = root.parent_path();
    expect.require(
        std::filesystem::exists(repository_root / "3rdparty/cnetmod/AGENTS.md"),
        "cnetmod must be available as the repository-local 3rdparty submodule");
    for (const auto script :
        {"windows_3rdparty_build.ps1",
            "windows_build.ps1",
            "wsl_clang_3rdparty_build.sh",
            "wsl_clang_build.sh"})
        expect.require(
            std::filesystem::exists(repository_root / "script" / script),
            std::format("required build script is missing: {}", script));
    expect.require(
        std::filesystem::exists(repository_root / ".github/workflows/build.yml"),
        "GitHub push and pull requests must execute the build and architecture gate");
    expect.require(std::filesystem::exists(build_definition), "backend CMakeLists.txt must exist");
    if (std::filesystem::exists(build_definition))
    {
        const auto cmake = read_text(build_definition);
        expect.require(
            cmake.contains("add_custom_target(cnetboot_architecture_gate ALL"),
            "the architecture gate must execute as part of every default build");
    }

    const std::set<std::string> allowed_modules{"ai", "billing", "chat", "system", "tenant"};
    for (const auto& entry : std::filesystem::directory_iterator{modules})
        if (entry.is_directory())
            expect.require(
                allowed_modules.contains(entry.path().filename().string()),
                std::format("unexpected business module: {}", entry.path().string()));

    const std::regex legacy_routes{R"(\bdeclare_\w+_routes\s*\()"};
    const std::regex business_module{R"(\bpublic\s+(?:boot::)?module\s*<)"};
    const std::regex static_bind{R"(\bstatic\s+void\s+bind\s*\(\s*(?:boot::)?module_builder\s*&)"};
    const std::regex inline_sql{
        R"sql("\s*(select\s+|insert\s+(ignore\s+)?into\s+|update\s+[a-z0-9_]+\s+set\s+|delete\s+from\s+|create\s+table\s+))sql"
    };
    // Apply to every owned C++ source, including headers and tests.
    const std::regex forbidden_lock{
        R"(\b(?:(?:std|boost)\s*::\s*)?(?:mutex|scoped_lock|lock_guard|condition_variable|condition_variable_any|timed_mutex|recursive_mutex|recursive_timed_mutex|pthread_mutex_t|unique_lock|shared_lock|shared_mutex|shared_timed_mutex|upgrade_lock|upgrade_mutex|upgrade_to_unique_lock|pthread_rwlock\w*|srwlock|acquiresrwlock\w*)\b)"
    };
    const std::regex sync_bridge{R"(\bsync_wait\b)"};
    const std::regex production_only{
        R"(\b(binary_semaphore|counting_semaphore|async_semaphore|semaphore|pthread_spinlock_t|spinlock|spin_lock|latch|barrier|atomic_flag|critical_section)\b|\b(?:std|boost)\s*::\s*(lock|try_lock)\b)"
    };
    auto reject_lock = [&](const std::string& code, const std::string& file, const std::smatch& hit) {
        const auto line = 1 + std::count(code.cbegin(), hit[0].first, '\n');
        expect.require(
            false,
            std::format(
                "{}:{}: '{}' is forbidden. Use only a coroutine lock "
                "(cnetmod::async_mutex / async_shared_mutex) or a Channel (cnetmod::channel<T>).",
                file,
                line,
                hit.str()));
    };
    const std::regex mapper_name{R"(^[a-z][a-z0-9]*(_[a-z0-9]+)*_mapper$)"};
    std::set<std::string> mapper_interfaces;
    const std::regex misplaced_domain{
        R"(\b(virtual|co_await|co_return|managed_repository|mapper_registry)\b|cnetmod\s*::\s*task\b|\b(class|struct|using)\s+\w*_(repository|mapper|reader|writer|store|persistence|dto|controller|service|response)\b)"
    };
    const std::regex domain_file{
        R"((^|_)(repository|mapper|store|persistence|queries|dto|controller|service|response)(_|$))"
    };
    expect.require(
        std::regex_search(code_tokens("using cnetmod :: sync_wait;"), sync_bridge) &&
            std::regex_search(code_tokens("sync_wait(read());"), sync_bridge) &&
            !std::regex_search(code_tokens("co_await read(); // sync_wait"), sync_bridge) &&
            std::regex_search(code_tokens("std::mutex m;"), forbidden_lock) &&
            std::regex_search(code_tokens("scoped_lock guard{m};"), forbidden_lock) &&
            std::regex_search(code_tokens("using std::lock_guard;"), forbidden_lock) &&
            std::regex_search(code_tokens("std :: unique_lock lock{m};"), forbidden_lock) &&
            std::regex_search(code_tokens("using std::shared_mutex;"), forbidden_lock) &&
            std::regex_search(code_tokens("shared_lock guard{m};"), forbidden_lock) &&
            !std::regex_search(
                code_tokens("co_await m.lock_shared(); cnetmod::async_shared_mutex m;"),
                forbidden_lock) &&
            std::regex_search(code_tokens("std::shared_lock read{m};"), forbidden_lock) &&
            std::regex_search(code_tokens("std::lock_guard guard{m};"), forbidden_lock) &&
            std::regex_search(code_tokens("cnetmod::async_semaphore gate;"), production_only) &&
            !std::regex_search(
                code_tokens("cnetmod::channel<int> queue{8}; cnetmod::async_mutex guard;"),
                production_only) &&
            std::regex_match("user_mapper", mapper_name) &&
            !std::regex_match("user_mapper_contract", mapper_name) &&
            !std::regex_search(code_tokens("// std::mutex\nco_await guard.lock();"), forbidden_lock) &&
            std::regex_search("class order_repository {};", misplaced_domain) &&
            std::regex_search("struct order_dto {};", misplaced_domain) &&
            !std::regex_search("struct order_record {};", misplaced_domain),
        "blocking lock and domain boundary rule regression");
    const std::regex business_file{
        R"(^backend/modules/([a-z0-9_]+)/(controller|service|domain|mapper|dto)/(?:(providers|settlement|detail)/)?([a-z][a-z0-9_]+)[.]cppm?$)"
    };
    const std::set<std::string> roles{"controller", "service", "domain", "mapper", "dto"};
    std::map<std::string, std::set<std::string>> context_roles;
    const std::array forbidden_business{
        std::string{"zhou"} + "yi",
        std::string{"xuan"} + "xue",
        std::string{"ba"} + "zi",
        std::string{"liu_"} + "yao",
        std::string{"qi_"} + "men",
        std::string{"zi_"} + "wei",
        std::string{"mei_"} + "hua",
        std::string{"da_liu_"} + "ren",
        std::string{"chart"} + "context",
        std::string{"cnet"} + "nexus"
    };

    auto entries = std::filesystem::recursive_directory_iterator{repository_root};
    const auto end = std::filesystem::recursive_directory_iterator{};
    for (; entries != end; ++entries)
    {
        const auto path = normalized(std::filesystem::relative(entries->path(), repository_root));
        if (entries->is_directory() &&
            (path == ".git" || path == "3rdparty" || path == "backend/build" ||
                path.starts_with("backend/build-") || path.starts_with(".tmp-")))
        {
            entries.disable_recursion_pending();
            continue;
        }
        const auto& entry = *entries;
        if (!entry.is_regular_file() || (!source_file(entry.path()) && path != "script/new_module.py"))
            continue;
        auto text = read_text(entry.path());
        if (path != "readme.zh-cn.md")
        {
            expect.require(
                !contains_cjk(text),
                std::format("repository-owned text must be English-only: {}", path));
        }
        std::ranges::transform(text, text.begin(), [](unsigned char ch) {
            return static_cast<char>(std::tolower(ch));
        });
        for (const auto& term : forbidden_business)
            expect.require(
                text.find(term) == std::string::npos,
                std::format("vertical-business term '{}' leaked into {}", term, path));

        if ((path.starts_with("backend/framework/") || path.starts_with("backend/modules/") ||
                path.starts_with("backend/platform/") || path.starts_with("backend/bootstrap/")) &&
            (path.ends_with(".cpp") || path.ends_with(".cppm") || path.ends_with(".hpp")))
            expect.require(
                !std::regex_search(text, inline_sql) && !text.contains("cnetmod::mysql::with_params("),
                "move inline SQL to a typed repository, XML mapper or migration: " + path);

        if (path.starts_with("backend/bootstrap/") && path.ends_with("_bootstrap.cppm") &&
            !path.ends_with("/kernel_bootstrap.cppm"))
        {
            expect.require(
                std::regex_search(text, business_module) && std::regex_search(text, static_bind) &&
                    text.contains("module_name") && !text.contains("declare_offline_contract(") &&
                    !text.contains("register_components("),
                "business modules must use module<Derived, ...> with module_name and static bind: " + path);
        }
        if (path == "script/new_module.py")
            expect.require(
                text.contains("boot::module<") && std::regex_search(text, static_bind) &&
                    !text.contains("service_module<") && !text.contains("binding_module<"),
                "generate all business modules with module<Derived, ...> and static bind");
        if (path.starts_with("backend/bootstrap/") && path.ends_with("_module.cpp") &&
            !path.ends_with("/platform_module.cpp"))
        {
            expect.require(
                !std::regex_search(text, legacy_routes) && !text.contains("::register_components(") &&
                    !text.contains("runtime_dependencies("),
                "bind controllers directly through the module builder: " + path);
            const auto begin = text.find("::bind(");
            if (begin != std::string::npos)
            {
                const auto end = text.find("\n}", begin);
                const auto binding = std::string_view{text}.substr(begin, end - begin);
                expect.require(
                    !binding.contains("middleware.") && !binding.contains("make_shared<") &&
                        !binding.contains(".singleton<") && !binding.contains(".instance("),
                    "configure components at registration and middleware in prepare, never in bind: " +
                        path);
            }
        }
        if (path.starts_with("backend/modules/") && path.contains("/controller/") &&
            (path.ends_with(".cpp") || path.ends_with(".cppm")))
            expect.require(
                !text.contains("route_mode::contract") && !text.contains("bool contract") &&
                    !text.contains("::offline(") && !text.contains("declare_offline_contract("),
                "controllers must delegate contract handling to the binding layer: " + path);

        if (path.starts_with("backend/framework/feature_flags/") &&
            (path.ends_with(".cpp") || path.ends_with(".cppm")))
            expect.require(
                !text.contains("cnetmod.protocol.mysql") && !text.contains("mysql_service") &&
                    !text.contains("->execute(") && !text.contains(".execute(") &&
                    !text.contains(".rows") && !text.contains("\"select "),
                "feature flag loading must use typed repository records: " + path);

        const bool cpp = cpp_source(entry.path());
        const auto code = cpp ? code_tokens(text) : std::string{};
        if (cpp && (code.contains("lock") || code.contains("mutex") || code.contains("condition_variable")))
        {
            for (std::sregex_iterator it(code.begin(), code.end(), forbidden_lock), last; it != last; ++it)
            {
                // A module import names the coroutine primitive, not std::shared_mutex.
                if ((it->str() == "shared_mutex" || it->str() == "mutex") &&
                    std::string_view{code}.substr(0, it->position()).ends_with("cnetmod.coro."))
                    continue;
                reject_lock(code, path, *it);
            }
        }
        if (!path.starts_with("backend/"))
            continue;
        if (cpp && !path.starts_with("backend/testing/"))
        {
            if (code.contains("sync_wait"))
            {
                for (std::sregex_iterator it(code.begin(), code.end(), sync_bridge), last; it != last; ++it)
                {
                    const auto line = 1 + std::count(code.cbegin(), (*it)[0].first, '\n');
                    logger::warn{
                        "{}:{}: warning: Is sync_wait necessary here? Does a third-party "
                        "framework require a synchronous return with no async alternative? "
                        "Prefer co_await. Never block an event-loop thread.",
                        path,
                        line
                    };
                }
            }
            for (std::sregex_iterator it(code.begin(), code.end(), production_only), last; it != last; ++it)
            {
                reject_lock(code, path, *it);
            }
        }
        if (!path.starts_with("backend/modules/"))
            continue;
        if (path.ends_with(".xml"))
        {
            expect.require(
                std::ranges::count(path, '/') == 4 && entry.path().parent_path().filename() == "mapper" &&
                    path.ends_with("mapper.xml"),
                "place Mapper.xml in mapper/: " + path);
            continue;
        }
        if (!cpp)
            continue;
        std::smatch parts;
        if (!std::regex_match(path, parts, business_file) || roles.contains(parts[4].str()))
        {
            expect.require(false, "expected modules/<context>/<layer>/<business_name>.cpp[m]: " + path);
            continue;
        }
        const auto role = parts[2].str();
        if (role == "domain")
            expect.require(
                !std::regex_search(parts[4].str(), domain_file) &&
                    !std::regex_search(code, misplaced_domain),
                "domain is for entities, values and rules. Move data access to mapper and wire types to "
                "dto: " +
                    path);
        const auto stem = parts[4].str();
        const bool detail = parts[3] == "detail";
        if (parts[3].matched)
            expect.require(
                detail ? role == "mapper" : (parts[1] == "billing" && role == "service"),
                "only mapper/detail and billing service implementation groups are supported: " + path);
        if (role == "mapper")
        {
            if (detail)
                expect.require(
                    !std::regex_search(code, std::regex{R"(\b(class|struct)\s+\w+_mapper\b)"}) &&
                        !stem.ends_with("_mapper") && !stem.ends_with("_contract"),
                    "put data access types in mapper/<business>_mapper.cppm: " + path);
            else
            {
                expect.require(
                    std::regex_match(stem, mapper_name),
                    "name mapper files <business>_mapper.cpp[m]: " + path);
                if (path.ends_with(".cppm"))
                {
                    expect.require(
                        std::regex_search(code, std::regex{"\\b(class|struct)\\s+" + stem + "\\b"}),
                        "mapper type must match <business>_mapper filename: " + path);
                    // A service can import a driver-independent interface, never an adapter.
                    if (!code.contains("import cnetmod.application") &&
                        !code.contains("import cnetmod.orm") &&
                        !code.contains("import cnetmod.protocol.") &&
                        !code.contains("managed_repository") && !stem.starts_with("mysql_") &&
                        !stem.starts_with("redis_"))
                        mapper_interfaces.insert(
                            std::format("cnetboot.{}.mapper.{}", parts[1].str(), stem));
                }
            }
        }
        context_roles[parts[1].str()].insert(role);
        if (role != "mapper")
            expect.require(
                !text.contains("cnetmod::redis::") && !text.contains("cnetmod::mysql::"),
                "keep Redis and MySQL driver types inside persistence adapters: " + path);
        expect.require(
            role == "domain" || !text.contains("cnetmod_model("),
            "ORM records must live in domain/: " + path);
        if (role == "service")
            expect.require(
                !text.contains(".select_xml") && !text.contains("->select_xml") &&
                    !text.contains(".execute_xml") && !text.contains("->execute_xml"),
                "XML statements belong to persistence adapters: " + path);
        if (role == "controller")
        {
            for (const auto call :
                {".get_json(",
                    ".post_json",
                    ".del_json(",
                    ".put_json",
                    ".patch_json",
                    ".bind_unary",
                    "jwt_session_store",
                    ".with_sse(",
                    ".parse_form(",
                    "api_key_store::prepare_issue(",
                    "workspace_directory::prepare_create_invite(",
                    "->revoke_user(",
                    "clawback_policy::",
                    "create_subscription_checkout(",
                    "request_refund(",
                    "->ingest_webhook(",
                    "refundable_minor(",
                    "to_permission_tree(",
                    "to_permissions(",
                    "to_audit_page(",
                    "dto::to_command(",
                    ".send_message(",
                    ".stream_events(",
                    ".find_session(",
                    "api_key_store>",
                    ".permissions.push_back("})
                expect.require(
                    !text.contains(call),
                    std::format(
                        "controller must delegate '{}' to a service or web adapter: {}",
                        call,
                        path));
            expect.require(
                path.find("_dto.") == std::string::npos,
                std::format("DTO must live in dto/: {}", path));
            expect.require(
                text.find("_status_str(") == std::string::npos &&
                    text.find("_status_name(") == std::string::npos,
                std::format(
                    "enum to_string must live beside the enum definition, not in controller: {}",
                    path));
            const std::regex inline_dto_pattern{R"(\bstruct\s+[a-z0-9_]+_(body|request|response)\b)"};
            expect.require(
                !std::regex_search(text, inline_dto_pattern),
                std::format(
                    "request/response DTO structs must live in a DTO module, not inline in controller: {}",
                    path));
            expect.require(
                text.find("cnetmod::json::object(") == std::string::npos,
                std::format(
                    "controllers must return typed DTOs, not hand-build cnetmod::json::object: {}",
                    path));
        }
        if (role == "dto")
        {
            expect.require(
                text.find("cnetmod::json::object(") == std::string::npos,
                std::format(
                    "DTOs must use compile-time reflection (cnetmod::json::to_document), not manual "
                    "cnetmod::json::object: {}",
                    path));
        }
        if (role == "mapper")
        {
            expect.require(
                path.find("_record.cppm") == std::string::npos,
                std::format("database entities must live in domain: {}", path));
            expect.require(
                text.find("_status_str(") == std::string::npos &&
                    text.find("_status_name(") == std::string::npos,
                std::format(
                    "enum to_string must live beside the enum definition, not in mapper: {}",
                    path));
        }
        if (role == "service")
        {
            const auto name = entry.path().filename().string();
            expect.require(
                name != "batch_service.cpp" && name != "batch_service.cppm" &&
                    name != "common_service.cpp" && name != "common_service.cppm",
                std::format("service must be named after a concrete capability: {}", path));
            expect.require(
                name.find("_repository.") == std::string::npos,
                std::format("ORM repositories/mappers must live in mapper/: {}", path));
        }
    }

    for (const auto& ctx : allowed_modules)
        for (const auto& role : roles)
            if (ctx != "ai" || role != "mapper")
                expect.require(
                    context_roles[ctx].contains(role),
                    std::format("context '{}' is missing its '{}' role", ctx, role));
    expect.require(
        std::filesystem::exists(modules / "ai" / "service" / "provider_dialect.cppm"),
        "AI dialects belong in the AI service layer");

    // -------------------------------------------------------------------------
    // C++23 Module Import Dependency Graph Gate (real architectural invariants)
    // -------------------------------------------------------------------------
    const std::regex module_decl_re{R"(^\s*(?:export\s+)?module\s+([a-z0-9_.]+)\s*;)"};
    const std::regex import_decl_re{R"(^\s*(?:export\s+)?import\s+([a-z0-9_.]+)\s*;)"};
    std::map<std::string, std::set<std::string>> module_graph;

    auto extract_bounded_context = [&](std::string_view mod_name) -> std::string {
        constexpr std::string_view prefix = "cnetboot.";
        if (!mod_name.starts_with(prefix))
            return {};
        const auto rest = mod_name.substr(prefix.size());
        const auto dot = rest.find('.');
        const auto first = std::string{dot == std::string_view::npos ? rest : rest.substr(0, dot)};
        if (allowed_modules.contains(first))
            return first;
        return {};
    };

    // Collect all modules owned by backend/platform so we can enforce that
    // the technical kernel (backend/framework) never imports platform modules.
    std::set<std::string> platform_owned_modules;
    if (std::filesystem::exists(root / "platform"))
    {
        for (const auto& entry : std::filesystem::recursive_directory_iterator{root / "platform"})
        {
            if (!entry.is_regular_file() || entry.path().extension() != ".cppm")
                continue;
            std::ifstream in{entry.path()};
            std::string line;
            while (std::getline(in, line))
            {
                std::smatch m;
                if (std::regex_search(line, m, module_decl_re))
                {
                    platform_owned_modules.insert(m[1].str());
                    break;
                }
            }
        }
    }

    for (const auto& scan_dir :
        {root / "framework", root / "platform", root / "modules", root / "bootstrap"})
    {
        if (!std::filesystem::exists(scan_dir))
            continue;
        for (const auto& entry : std::filesystem::recursive_directory_iterator{scan_dir})
        {
            if (!entry.is_regular_file())
                continue;
            const auto ext = entry.path().extension().string();
            if (ext != ".cpp" && ext != ".cppm")
                continue;

            const auto rel = normalized(std::filesystem::relative(entry.path(), repository_root));
            std::ifstream in{entry.path()};
            std::string line;
            std::string current_module;
            std::vector<std::string> imports;
            while (std::getline(in, line))
            {
                std::smatch m;
                if (rel.starts_with("backend/modules/") && line.contains("application_runtime"))
                    expect.require(
                        false,
                        rel + ": inject narrow dependencies instead of application_runtime");
                if (current_module.empty() && std::regex_search(line, m, module_decl_re))
                    current_module = m[1].str();
                else if (std::regex_search(line, m, import_decl_re))
                    imports.push_back(m[1].str());
            }

            const auto src_ctx = extract_bounded_context(current_module);
            const bool is_in_kernel_dir = rel.starts_with("backend/framework/");
            const bool is_framework = current_module.starts_with("cnetboot.framework.") ||
                current_module.starts_with("cnetboot.security.");
            std::smatch parts;
            const bool business = std::regex_match(rel, parts, business_file);
            if (business)
            {
                const auto prefix = std::format("cnetboot.{}.{}.", parts[1].str(), parts[2].str());
                expect.require(
                    current_module.starts_with(prefix) &&
                        (ext == ".cpp" || current_module == prefix + parts[4].str()),
                    std::format("{} declares a module outside its package: {}", rel, current_module));
                if (parts[1] == "billing" && parts[2] == "service")
                {
                    const auto group = parts[3].str();
                    const auto expected_group = current_module == prefix + "payment_rails" ? "providers"
                        : current_module == prefix + "settlement_engine"                   ? "settlement"
                                                                                           : "";
                    expect.require(
                        group == expected_group,
                        "group billing implementation units with their module interface: " + rel);
                    if (group == "settlement")
                        expect.require(
                            !std::ranges::contains(imports, prefix + "payment_rails"),
                            "settlement must depend on the payment interface, not provider "
                            "implementations: " +
                                rel);
                }
            }
            const bool is_mapper = business && parts[2] == "mapper";
            const bool is_domain = business && parts[2] == "domain";
            const bool is_controller = business && parts[2] == "controller";
            const bool is_platform_kernel = current_module == "cnetboot.bootstrap.kernel";

            for (const auto& imp : imports)
            {
                const auto dst_ctx = extract_bounded_context(imp);
                if (!rel.starts_with("backend/bootstrap/"))
                    expect.require(
                        !imp.starts_with("cnetboot.bootstrap."),
                        std::format("{} imports the composition root '{}'", rel, imp));
                if (rel.starts_with("backend/platform/") || is_in_kernel_dir)
                    expect.require(
                        dst_ctx.empty(),
                        std::format(
                            "infrastructure '{}' imports business module '{}' ({})",
                            current_module,
                            imp,
                            rel));
                if (business && imp == "cnetmod.coro.wait_group")
                    expect.require(
                        false,
                        rel + ": use only a coroutine lock or a Channel for synchronization");
                if (business && parts[2] == "service")
                {
                    if (imp.contains(".mapper.") || imp.ends_with(".mapper"))
                        expect.require(
                            imp.starts_with(std::format("cnetboot.{}.mapper.", src_ctx)) &&
                                mapper_interfaces.contains(imp),
                            std::format(
                                "service '{}' must import its own mapper contract, got '{}'",
                                current_module,
                                imp));
                    if (parts[1] == "chat")
                        expect.require(
                            imp != "cnetmod.application" && imp != "cnetmod.orm",
                            std::format("service '{}' cannot import '{}'", current_module, imp));
                }
                if (business && !is_mapper)
                    expect.require(
                        imp != "cnetmod.protocol.redis" && !imp.starts_with("cnetmod.protocol.redis.") &&
                            imp != "cnetmod.protocol.mysql" && !imp.starts_with("cnetmod.protocol.mysql."),
                        std::format("{} imports driver '{}' outside the mapper layer", rel, imp));
                if (!src_ctx.empty() && !dst_ctx.empty() && src_ctx != dst_ctx)
                    expect.require(
                        !imp.contains(".mapper.") && !imp.contains(".controller."),
                        std::format("{} depends on another context's adapter '{}'", rel, imp));
                if (is_in_kernel_dir)
                {
                    expect.require(
                        !platform_owned_modules.contains(imp),
                        std::format(
                            "technical kernel '{}' must not import SaaS platform module '{}' ({})",
                            current_module,
                            imp,
                            rel));
                }
                if (is_framework && !is_in_kernel_dir)
                {
                    expect.require(
                        dst_ctx.empty(),
                        std::format(
                            "framework module '{}' must not import business module '{}' ({})",
                            current_module,
                            imp,
                            rel));
                }
                if (is_platform_kernel)
                {
                    expect.require(
                        dst_ctx.empty(),
                        std::format(
                            "kernel platform_module must not import business module '{}' ({})",
                            imp,
                            rel));
                }
                if (business && parts[2] == "service")
                    expect.require(
                        !imp.contains(".controller.") && !imp.ends_with(".controller") &&
                            !imp.starts_with("cnetboot.framework.web.") &&
                            !imp.starts_with("cnetmod.protocol.http"),
                        std::format("service '{}' imports transport '{}' ({})", current_module, imp, rel));
                if (business && parts[2] == "dto")
                    expect.require(
                        !imp.contains(".service.") && !imp.contains(".mapper.") &&
                            !imp.contains(".controller."),
                        std::format("DTO '{}' imports implementation '{}' ({})", current_module, imp, rel));
                if (is_mapper || is_domain)
                {
                    expect.require(
                        !imp.contains(".dto.") && !imp.contains(".service.") &&
                            !imp.ends_with(".service") && !imp.contains(".controller.") &&
                            !imp.ends_with(".controller") && !imp.starts_with("cnetboot.framework.web."),
                        std::format(
                            "mapper/domain '{}' imports an upper layer '{}' ({})",
                            current_module,
                            imp,
                            rel));
                }
                if (is_mapper && mapper_interfaces.contains(current_module) && imp.contains(".mapper."))
                    expect.require(
                        mapper_interfaces.contains(imp),
                        std::format(
                            "mapper contract '{}' imports implementation '{}'",
                            current_module,
                            imp));
                if (is_domain)
                    expect.require(
                        !imp.contains(".dto.") && !imp.starts_with("cnetmod.coro.") &&
                            !imp.starts_with("cnetmod.protocol.") && imp != "cnetmod.application" &&
                            !imp.starts_with("cnetmod.json") &&
                            !imp.starts_with("cnetboot.framework.transaction."),
                        std::format(
                            "domain '{}' imports transport or infrastructure '{}'",
                            current_module,
                            imp));
                if (is_domain || is_controller)
                {
                    expect.require(
                        !imp.contains(".mapper.") && !imp.ends_with(".mapper"),
                        std::format(
                            "domain/controller '{}' imports mapper '{}' directly ({})",
                            current_module,
                            imp,
                            rel));
                }
                if (is_controller)
                {
                    expect.require(
                        !imp.starts_with("cnetboot.framework.storage.") &&
                            imp != "cnetboot.framework.saas.tenant_lifecycle",
                        std::format(
                            "controller '{}' imports infrastructure '{}' directly ({})",
                            current_module,
                            imp,
                            rel));
                }
                // Fully qualified module names and short context names form
                // disjoint graphs. Include implementation units in both.
                if (current_module.starts_with("cnetboot.") && imp.starts_with("cnetboot."))
                    module_graph[current_module].insert(imp);
                if (!src_ctx.empty() && !dst_ctx.empty() && src_ctx != dst_ctx)
                {
                    module_graph[src_ctx].insert(dst_ctx);
                }
            }
        }
    }

    std::map<std::string, int> color;
    std::vector<std::string> path;
    auto visit = [&](auto&& self, const std::string& node) -> void {
        color[node] = 1;
        path.push_back(node);
        if (const auto it = module_graph.find(node); it != module_graph.end())
        {
            for (const auto& next : it->second)
            {
                if (color[next] == 1)
                {
                    std::string cycle;
                    for (auto p = std::ranges::find(path, next); p != path.end(); ++p)
                        cycle += *p + " -> ";
                    expect.require(false, "circular dependency: " + cycle + next);
                }
                else if (color[next] == 0)
                    self(self, next);
            }
        }
        path.pop_back();
        color[node] = 2;
    };
    for (const auto& [node, dependencies] : module_graph)
        if (color[node] == 0)
            visit(visit, node);

    return expect.failures == 0 ? 0 : 1;
}
