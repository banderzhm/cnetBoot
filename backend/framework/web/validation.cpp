
module cnetboot.framework.web.validation;

import std;
import cnetmod.json;

namespace cnetboot::framework::web {

void validation_result::add(std::string field, std::string rule, std::string message)
{
    errors_.push_back(
        field_error{
            .field = std::move(field),
            .rule = std::move(rule),
            .message = std::move(message),
        });
}

auto validation_result::ok() const noexcept -> bool
{
    return errors_.empty();
}

auto validation_result::errors() const noexcept -> std::span<const field_error>
{
    return errors_;
}

auto validation_result::to_document() const -> cnetmod::json::document
{
    auto items = cnetmod::json::array();
    for (const auto& err : errors_)
    {
        items.get_array().push_back(
            cnetmod::json::object({
                {"field", err.field},
                {"rule", err.rule},
                {"message", err.message},
            }));
    }
    return cnetmod::json::object({{"errors", std::move(items)}});
}

auto validator::required(std::string_view field, std::string_view value) -> validator&
{
    const auto first = value.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos)
        result_.add(std::string{field}, "required", std::format("{} must not be empty", field));
    return *this;
}

auto validator::length(
    std::string_view field,
    std::string_view value,
    std::size_t min_len,
    std::size_t max_len) -> validator&
{
    if (value.size() < min_len || value.size() > max_len)
        result_.add(
            std::string{field},
            "length",
            std::format("{} length must be within {}..{}", field, min_len, max_len));
    return *this;
}

auto validator::range(
    std::string_view field,
    std::int64_t value,
    std::int64_t min_val,
    std::int64_t max_val) -> validator&
{
    if (value < min_val || value > max_val)
        result_.add(
            std::string{field},
            "range",
            std::format("{} must be within {}..{}", field, min_val, max_val));
    return *this;
}

auto validator::range(std::string_view field, double value, double min_val, double max_val) -> validator&
{
    if (std::isnan(value) || value < min_val || value > max_val)
        result_.add(
            std::string{field},
            "range",
            std::format("{} must be within {}..{}", field, min_val, max_val));
    return *this;
}

auto validator::one_of(
    std::string_view field,
    std::string_view value,
    std::initializer_list<std::string_view> allowed) -> validator&
{
    if (!std::ranges::contains(allowed, value))
        result_.add(
            std::string{field},
            "one_of",
            std::format("{} has unsupported value '{}'", field, value));
    return *this;
}

auto validator::email(std::string_view field, std::string_view value) -> validator&
{
    const auto at = value.find('@');
    const bool valid = at != std::string_view::npos && at > 0 && at + 3 <= value.size() &&
        value.find('.', at + 1) != std::string_view::npos && value.find(' ') == std::string_view::npos;
    if (!valid)
        result_.add(std::string{field}, "email", std::format("{} must be a valid email address", field));
    return *this;
}

auto validator::check(std::string_view field, std::string_view rule, bool condition, std::string message)
    -> validator&
{
    if (!condition)
        result_.add(std::string{field}, std::string{rule}, std::move(message));
    return *this;
}

auto validator::finish() -> std::expected<void, validation_result>
{
    if (!result_.ok())
        return std::unexpected{std::move(result_)};
    return {};
}

} // namespace cnetboot::framework::web
