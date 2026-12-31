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
    std::ranges::transform(value, value.begin(), [](unsigned char ch)
    {
        return static_cast<char>(std::tolower(ch));
    });
    return value;
}

[[nodiscard]] auto source_file(const std::filesystem::path& path) -> bool
{
    const auto extension = path.extension().string();
    return extension == ".cpp" || extension == ".cppm" || extension == ".xml" ||
        extension == ".sql" || extension == ".yaml" || extension == ".yml" ||
        extension == ".md" || extension == ".ps1" || extension == ".sh";
}

[[nodiscard]] auto read_text(const std::filesystem::path& path) -> std::string
{
    std::ifstream input{path, std::ios::binary};
    return {std::istreambuf_iterator<char>{input}, std::istreambuf_iterator<char>{}};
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
    const auto codepoint = ((first & 0x0FU) << 12U) |
        ((second & 0x3FU) << 6U) | (third & 0x3FU);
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

    expect.require(std::filesystem::exists(repository_instructions),
        "repository AGENTS.md must exist");
    if (std::filesystem::exists(repository_instructions))
    {
        const auto instructions = read_text(repository_instructions);
        expect.require(instructions.contains("3rdparty/cnetmod/AGENTS.md") &&
                instructions.contains("must read the latest"),
            "AI instructions must require reading the latest cnetmod AGENTS.md in full");
        expect.require(instructions.contains("wsl_clang_3rdparty_build.sh") &&
                instructions.contains("windows_3rdparty_build.ps1"),
            "build instructions must require prebuilding cnetmod before the backend");
    }

    const auto repository_root = root.parent_path();
    expect.require(std::filesystem::exists(repository_root / "3rdparty/cnetmod/AGENTS.md"),
        "cnetmod must be available as the repository-local 3rdparty submodule");
    for (const auto script : {"windows_3rdparty_build.ps1", "windows_build.ps1",
             "wsl_clang_3rdparty_build.sh", "wsl_clang_build.sh"})
        expect.require(std::filesystem::exists(repository_root / "script" / script),
            std::format("required build script is missing: {}", script));
    expect.require(std::filesystem::exists(repository_root / ".github/workflows/build.yml"),
        "GitHub push and pull requests must execute the build and architecture gate");
    expect.require(std::filesystem::exists(build_definition),
        "backend CMakeLists.txt must exist");
    if (std::filesystem::exists(build_definition))
    {
        const auto cmake = read_text(build_definition);
        expect.require(cmake.contains("add_custom_target(cnetboot_architecture_gate ALL"),
            "the architecture gate must execute as part of every default build");
    }

    const std::set<std::string> allowed_modules{"ai", "billing", "chat", "system", "tenant"};
    for (const auto& entry : std::filesystem::directory_iterator{modules})
        if (entry.is_directory())
            expect.require(allowed_modules.contains(entry.path().filename().string()),
                std::format("unexpected business module: {}", entry.path().string()));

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
        std::string{"cnet"} + "nexus"};

    auto entries = std::filesystem::recursive_directory_iterator{repository_root};
    const auto end = std::filesystem::recursive_directory_iterator{};
    for (; entries != end; ++entries)
    {
        const auto path = normalized(std::filesystem::relative(entries->path(), repository_root));
        if (entries->is_directory() &&
            (path == ".git" || path == "3rdparty" || path.starts_with("backend/build") ||
                path.starts_with(".tmp-")))
        {
            entries.disable_recursion_pending();
            continue;
        }
        const auto& entry = *entries;
        if (!entry.is_regular_file() || !source_file(entry.path()))
            continue;
        auto text = read_text(entry.path());
        if (path != "readme.zh-cn.md")
        {
            expect.require(!contains_cjk(text),
                std::format("repository-owned text must be English-only: {}", path));
        }
        std::ranges::transform(text, text.begin(), [](unsigned char ch)
        {
            return static_cast<char>(std::tolower(ch));
        });
        for (const auto& term : forbidden_business)
            expect.require(text.find(term) == std::string::npos,
                std::format("vertical-business term '{}' leaked into {}", term, path));

        if (path.find("backend/modules/") == std::string::npos)
            continue;
        if (path.find("/controller/") != std::string::npos)
        {
            expect.require(path.find("_dto.") == std::string::npos,
                std::format("DTO must live in the sibling dto directory: {}", path));
            expect.require(text.find("_status_str(") == std::string::npos &&
                    text.find("_status_name(") == std::string::npos,
                std::format("enum to_string must live beside the enum definition, not in controller: {}", path));
            const std::regex inline_dto_pattern{R"(\bstruct\s+[a-z0-9_]+_(body|request|response)\b)"};
            expect.require(!std::regex_search(text, inline_dto_pattern),
                std::format("request/response DTO structs must live in dto/, not inline in controller: {}", path));
            expect.require(text.find("cnetmod::json::object(") == std::string::npos,
                std::format("controllers must return typed DTOs, not hand-build cnetmod::json::object: {}", path));
        }
        if (path.find("/dto/") != std::string::npos)
        {
            expect.require(text.find("cnetmod::json::object(") == std::string::npos,
                std::format("DTOs must use compile-time reflection (cnetmod::json::to_document), not manual cnetmod::json::object: {}", path));
        }
        if (path.find("/mapper/") != std::string::npos)
        {
            expect.require(path.find("_record.cppm") == std::string::npos,
                std::format("database entities must live in domain: {}", path));
            expect.require(text.find("_status_str(") == std::string::npos &&
                    text.find("_status_name(") == std::string::npos,
                std::format("enum to_string must live beside the enum definition, not in mapper: {}", path));
        }
        if (path.find("/service/") != std::string::npos)
        {
            const auto name = entry.path().filename().string();
            expect.require(name != "batch_service.cpp" && name != "batch_service.cppm" &&
                    name != "common_service.cpp" && name != "common_service.cppm",
                std::format("service must be named after a concrete capability: {}", path));
            expect.require(name.find("_repository.") == std::string::npos,
                std::format("ORM repositories/mappers must live in the sibling mapper directory: {}", path));
        }
    }

    for (const auto mod : {"system", "chat", "billing", "tenant"})
    {
        for (const auto layer : {"controller", "dto", "domain", "mapper", "service"})
        {
            expect.require(std::filesystem::exists(modules / mod / layer),
                std::format("module '{}' must maintain sibling '{}' directory", mod, layer));
        }
    }
    expect.require(std::filesystem::exists(modules / "ai" / "service" / "model"),
        "AI provider integration must stay behind the ai service/model boundary");

    // -------------------------------------------------------------------------
    // C++23 Module Import Dependency Graph Gate (real architectural invariants)
    // -------------------------------------------------------------------------
    const std::regex module_decl_re{R"(^\s*(?:export\s+)?module\s+([a-z0-9_.]+)\s*;)"};
    const std::regex import_decl_re{R"(^\s*(?:export\s+)?import\s+([a-z0-9_.]+)\s*;)"};
    std::map<std::string, std::set<std::string>> module_graph;

    auto extract_bounded_context = [&](std::string_view mod_name) -> std::string
    {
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

    for (const auto& scan_dir : {root / "framework", root / "platform", root / "modules", root / "bootstrap"})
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
                    expect.require(false, rel + ": inject narrow dependencies instead of application_runtime");
                if (current_module.empty() && std::regex_search(line, m, module_decl_re))
                    current_module = m[1].str();
                else if (std::regex_search(line, m, import_decl_re))
                    imports.push_back(m[1].str());
            }

            const auto src_ctx = extract_bounded_context(current_module);
            const bool is_in_kernel_dir = rel.starts_with("backend/framework/");
            const bool is_framework = current_module.starts_with("cnetboot.framework.") ||
                current_module.starts_with("cnetboot.security.");
            const bool is_domain = !src_ctx.empty() && current_module.contains(".domain.");
            const bool is_controller = !src_ctx.empty() && current_module.contains(".controller.");
            const bool is_platform_kernel = rel.ends_with("bootstrap/platform_module.cpp");

            for (const auto& imp : imports)
            {
                const auto dst_ctx = extract_bounded_context(imp);
                if (is_in_kernel_dir)
                {
                    expect.require(!platform_owned_modules.contains(imp),
                        std::format("technical kernel '{}' must not import SaaS platform module '{}' ({})",
                            current_module, imp, rel));
                }
                if (is_framework)
                {
                    expect.require(dst_ctx.empty(),
                        std::format("framework module '{}' must not import business module '{}' ({})",
                            current_module, imp, rel));
                }
                if (is_platform_kernel)
                {
                    expect.require(dst_ctx.empty(),
                        std::format("kernel platform_module must not import business module '{}' ({})",
                            imp, rel));
                }
                if (is_domain)
                {
                    expect.require(!imp.starts_with("cnetboot.framework.web.") &&
                            !imp.contains(".controller."),
                        std::format("domain module '{}' must not import web/controller '{}' ({})",
                            current_module, imp, rel));
                }
                if (is_controller)
                {
                    expect.require(!imp.contains(".mapper."),
                        std::format("controller module '{}' must not import mapper '{}' directly ({})",
                            current_module, imp, rel));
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
    auto visit = [&](auto&& self, const std::string& node) -> void
    {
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
        if (color[node] == 0) visit(visit, node);

    return expect.failures == 0 ? 0 : 1;
}
