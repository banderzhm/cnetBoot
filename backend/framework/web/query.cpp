module cnetboot.framework.web.query;

import std;
import cnetmod.protocol.http;
import cnetboot.framework.error;
import cnetboot.framework.pagination;

namespace cnetboot::framework::web::query {

auto parameters::parse(std::string_view raw) -> std::expected<parameters, binding_error>
{
    parameters result;
    while (!raw.empty())
    {
        const auto separator = raw.find('&');
        const auto part = raw.substr(0, separator);
        if (!part.empty())
        {
            const auto equal = part.find('=');
            auto key = cnetmod::http::url_decode(part.substr(0, equal));
            auto text = equal == std::string_view::npos ? std::string{}
                                                        : cnetmod::http::url_decode(part.substr(equal + 1));
            if (key.empty())
                return std::unexpected{binding_error{binding_error_kind::invalid, {}}};
            if (!result.values_.emplace(key, std::move(text)).second)
                return std::unexpected{binding_error{binding_error_kind::duplicate, std::move(key)}};
        }
        if (separator == std::string_view::npos)
            break;
        raw.remove_prefix(separator + 1);
    }
    return result;
}

auto parameters::get(std::string_view key) const -> std::optional<std::string_view>
{
    const auto found = values_.find(std::string{key});
    if (found == values_.end())
        return std::nullopt;
    return found->second;
}

auto parameters::check_keys(std::span<const std::string_view> allowed) const
    -> std::expected<void, binding_error>
{
    for (const auto& [key, val] : values_)
    {
        (void)val;
        if (std::ranges::find(allowed, key) == allowed.end())
            return std::unexpected{binding_error{binding_error_kind::unknown, key}};
    }
    return {};
}

auto decimal(std::string_view query, std::string_view key) -> std::optional<double>
{
    const auto text = value(query, key);
    return text ? detail::scalar<double>(*text) : std::nullopt;
}

auto value(std::string_view query, std::string_view key) -> std::optional<std::string>
{
    const auto parameters = cnetmod::http::parse_query_params(query);
    const auto found = parameters.find(std::string{key});
    if (found == parameters.end())
        return std::nullopt;
    return cnetmod::http::url_decode(found->second);
}

auto integer(std::string_view query, std::string_view key) -> std::optional<int>
{
    const auto text = value(query, key);
    if (!text || text->empty())
        return std::nullopt;
    int result = 0;
    const auto parsed = std::from_chars(text->data(), text->data() + text->size(), result);
    if (parsed.ec != std::errc{} || parsed.ptr != text->data() + text->size())
        return std::nullopt;
    return result;
}

auto integer_list(std::string_view query, std::string_view key) -> std::optional<std::vector<int>>
{
    const auto text = value(query, key);
    std::vector<int> result;
    if (!text || text->empty())
        return result;
    const std::string_view list{*text};
    std::size_t position = 0;
    while (position <= list.size())
    {
        const auto separator = list.find(',', position);
        const auto item = list.substr(
            position,
            separator == std::string_view::npos ? std::string_view::npos : separator - position);
        if (item.empty())
            return std::nullopt;
        int parsed_value = 0;
        const auto parsed = std::from_chars(item.data(), item.data() + item.size(), parsed_value);
        if (parsed.ec != std::errc{} || parsed.ptr != item.data() + item.size())
            return std::nullopt;
        result.push_back(parsed_value);
        if (separator == std::string_view::npos)
            break;
        position = separator + 1;
    }
    return result;
}

auto path_id(std::string_view raw) -> std::optional<std::uint64_t>
{
    if (raw.empty())
        return std::nullopt;
    std::uint64_t result = 0;
    const auto parsed = std::from_chars(raw.data(), raw.data() + raw.size(), result);
    if (parsed.ec != std::errc{} || parsed.ptr != raw.data() + raw.size() || result == 0)
        return std::nullopt;
    return result;
}

auto page(std::string_view query, cnetboot::framework::pagination::page_bounds bounds)
    -> cnetboot::framework::pagination::page_request
{
    namespace pg = cnetboot::framework::pagination;
    pg::page_request req;
    req.page = integer(query, "page").value_or(1);
    if (const auto sz = integer(query, "pageSize"))
        req.page_size = *sz;
    else if (const auto alt = integer(query, "page_size"))
        req.page_size = *alt;
    else
        req.page_size = pg::default_page_size;
    return pg::normalize(req, bounds);
}

auto strict_page(std::string_view query, cnetboot::framework::pagination::page_bounds bounds)
    -> std::expected<cnetboot::framework::pagination::page_request, cnetboot::framework::error::error_code>
{
    namespace pg = cnetboot::framework::pagination;
    using error_code = cnetboot::framework::error::error_code;

    pg::page_request req;
    if (const auto raw_page = value(query, "page"); raw_page && !raw_page->empty())
    {
        const auto parsed = integer(query, "page");
        if (!parsed)
            return std::unexpected{error_code::request_invalid_argument};
        req.page = *parsed;
    }

    const auto raw_size = value(query, "pageSize");
    const auto raw_alt = value(query, "page_size");
    if (raw_size && !raw_size->empty())
    {
        const auto parsed = integer(query, "pageSize");
        if (!parsed)
            return std::unexpected{error_code::request_invalid_argument};
        req.page_size = *parsed;
    }
    else if (raw_alt && !raw_alt->empty())
    {
        const auto parsed = integer(query, "page_size");
        if (!parsed)
            return std::unexpected{error_code::request_invalid_argument};
        req.page_size = *parsed;
    }

    if (const auto checked = pg::validate(req, bounds); !checked)
        return std::unexpected{error_code::request_invalid_argument};
    return req;
}

} // namespace cnetboot::framework::web::query
