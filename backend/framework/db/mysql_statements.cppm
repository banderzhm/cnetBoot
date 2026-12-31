export module cnetboot.framework.db.mysql_statements;

import std;
import cnetmod.coro.task;
import cnetmod.orm;
import cnetmod.protocol.mysql;
import cnetboot.framework.sql_debug;

export namespace cnetboot::framework::db {

/// Immutable XML statements. The caller supplies the exact connection so a
/// transaction, advisory lock or generated ID never crosses pool leases.
class mysql_statements
{
    cnetmod::orm::mapper_registry registry_;

    auto bind(std::string_view id, const cnetmod::orm::param_context& parameters) const
        -> std::expected<cnetmod::orm::parameterized_query, std::string>
    {
        namespace orm = cnetmod::orm;
        const auto* node = registry_.find_statement(id);
        if (!node)
            return std::unexpected{std::format("Unknown mapper statement {}", id)};
        const auto* fragments = registry_.get_fragments(registry_.get_namespace(id));
        static const orm::fragment_map empty;
        orm::dynamic_sql_processor processor{orm::format_options{}};
        try
        {
            auto built = processor.process(*node, parameters, fragments ? *fragments : empty);
            return orm::parameterized_query{std::move(built.sql), std::move(built.params)};
        }
        catch (const std::invalid_argument& error)
        {
            return std::unexpected{std::format("{}: {}", id, error.what())};
        }
    }

public:
    explicit mysql_statements(std::string_view xml)
    {
        if (xml.contains("${"))
            throw std::invalid_argument{"Mapper values must use bound parameters"};
        if (auto loaded = registry_.load_xml(xml); !loaded)
            throw std::invalid_argument{loaded.error()};
    }

    auto execute(
        cnetmod::mysql::client& connection,
        std::string_view id,
        cnetmod::orm::param_context parameters = {}) const -> cnetmod::task<cnetmod::orm::query_result>
    {
        auto query = bind(id, parameters);
        if (!query)
        {
            cnetmod::orm::query_result failure;
            failure.error_msg = std::move(query.error());
            co_return failure;
        }
        auto finish = observe_sql(*query);
        cnetmod::orm::mysql_database_session session{connection};
        auto result = co_await session.execute(std::move(*query));
        if (finish)
            finish();
        co_return result;
    }

    /// Map by alias and reject incomplete results before publishing a snapshot.
    template <cnetmod::orm::Projection T>
    auto select(
        cnetmod::mysql::client& connection,
        std::string_view id,
        cnetmod::orm::param_context parameters = {}) const
        -> cnetmod::task<std::expected<std::vector<T>, std::string>>
    {
        auto result = co_await execute(connection, id, std::move(parameters));
        if (!result.ok())
            co_return std::unexpected{std::move(result.error_msg)};
        const auto fields = cnetmod::orm::result_fields<T>();
        if (result.columns.size() != fields.size() ||
            !std::ranges::all_of(
                fields,
                [&](const auto& field) {
                    return std::ranges::count_if(result.columns, [&](const auto& column) {
                        return column.name == field.col.column_name;
                    }) == 1;
                }) ||
            std::ranges::any_of(result.rows, [&](const auto& row) { return row.size() != fields.size(); }))
            co_return std::unexpected{std::format("Unexpected result columns for {}", id)};
        co_return cnetmod::orm::from_result_set<T>(result);
    }

    /// Used only for explicit offline seed export, never for live execution.
    auto render(std::string_view id, const cnetmod::orm::param_context& parameters) const -> std::string
    {
        auto query = bind(id, parameters);
        if (!query)
            throw std::invalid_argument{query.error()};
        auto sql = cnetmod::mysql::format_sql({}, query->query, query->args);
        if (!sql)
            throw std::invalid_argument{"Cannot render mapper statement"};
        return std::move(*sql);
    }
};

} // namespace cnetboot::framework::db
