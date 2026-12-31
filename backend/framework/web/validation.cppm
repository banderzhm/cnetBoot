
export module cnetboot.framework.web.validation;

import std;
import cnetmod.json;

export namespace cnetboot::framework::web {

struct field_error
{
    std::string field;
    std::string rule;
    std::string message;
};

class validation_result
{
public:
    void add(std::string field, std::string rule, std::string message);

    [[nodiscard]] auto ok() const noexcept -> bool;
    [[nodiscard]] auto errors() const noexcept -> std::span<const field_error>;
    [[nodiscard]] auto to_document() const -> cnetmod::json::document;

private:
    std::vector<field_error> errors_;
};

class validator
{
public:
    auto required(std::string_view field, std::string_view value) -> validator&;
    auto length(std::string_view field, std::string_view value, std::size_t min_len, std::size_t max_len)
        -> validator&;
    auto range(std::string_view field, std::int64_t value, std::int64_t min_val, std::int64_t max_val)
        -> validator&;
    auto range(std::string_view field, double value, double min_val, double max_val) -> validator&;
    auto one_of(
        std::string_view field,
        std::string_view value,
        std::initializer_list<std::string_view> allowed) -> validator&;
    auto email(std::string_view field, std::string_view value) -> validator&;
    /// Custom domain rule or cross-field invariant check (fails when condition is false).
    auto check(std::string_view field, std::string_view rule, bool condition, std::string message)
        -> validator&;

    [[nodiscard]] auto finish() -> std::expected<void, validation_result>;

private:
    validation_result result_;
};

} // namespace cnetboot::framework::web
