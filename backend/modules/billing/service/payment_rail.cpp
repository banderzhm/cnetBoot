module cnetboot.billing.service.payment_rail;

import std;

namespace cnetboot::billing {

auto payment_rail::find_header(const header_table& headers, std::string_view target) -> std::string_view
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
    const std::string name{rail->name()};
    auto current = std::atomic_load(&rails_);
    do
    {
        auto next = std::make_shared<rail_table>(*current);
        next->insert_or_assign(name, rail);
        if (std::atomic_compare_exchange_weak(
                &rails_,
                &current,
                std::shared_ptr<const rail_table>{std::move(next)}))
            return;
    } while (true);
}

auto payment_rail_registry::find(std::string_view name) const -> std::shared_ptr<payment_rail>
{
    const auto rails = std::atomic_load(&rails_);
    const auto it = rails->find(name);
    return it != rails->end() ? it->second : nullptr;
}

auto payment_rail_registry::names() const -> std::vector<std::string>
{
    const auto rails = std::atomic_load(&rails_);
    std::vector<std::string> result;
    result.reserve(rails->size());
    for (const auto& [name, _] : *rails)
        result.push_back(name);
    return result;
}

} // namespace cnetboot::billing
