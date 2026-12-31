module cnetboot.billing.service.payment_rail;

import std;

namespace cnetboot::billing {

auto payment_rail::find_header(const header_table& headers, std::string_view target)
    -> std::string_view
{
    for (const auto& [k, v] : headers)
    {
        if (k.size() != target.size())
            continue;
        bool eq = true;
        for (std::size_t i = 0; i < k.size(); ++i)
        {
            if (std::tolower(static_cast<unsigned char>(k[i])) !=
                std::tolower(static_cast<unsigned char>(target[i])))
            {
                eq = false;
                break;
            }
        }
        if (eq)
            return v;
    }
    return {};
}

void payment_rail_registry::register_rail(std::shared_ptr<payment_rail> rail)
{
    if (!rail || rail->name().empty())
        return;
    std::unique_lock lock{mutex_};
    rails_[std::string{rail->name()}] = std::move(rail);
}

auto payment_rail_registry::find(std::string_view name) const
    -> std::shared_ptr<payment_rail>
{
    std::shared_lock lock{mutex_};
    const auto it = rails_.find(name);
    return it != rails_.end() ? it->second : nullptr;
}

auto payment_rail_registry::names() const -> std::vector<std::string>
{
    std::shared_lock lock{mutex_};
    std::vector<std::string> result;
    result.reserve(rails_.size());
    for (const auto& [name, _] : rails_)
        result.push_back(name);
    return result;
}

} // namespace cnetboot::billing
