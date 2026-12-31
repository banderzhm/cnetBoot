export module cnetboot.framework.concurrency.published_state;

import std;

export namespace cnetboot::framework::concurrency {

// For read-mostly synchronous APIs. Each reader pins one immutable version.
// A racing writer may retry the edit, so edits must be free of external effects.
template <class T>
class published_state
{
    std::shared_ptr<const T> current_{std::make_shared<const T>()};

public:
    published_state() = default;
    published_state(const published_state&) = delete;
    auto operator=(const published_state&) -> published_state& = delete;

    [[nodiscard]] auto read() const noexcept -> std::shared_ptr<const T>
    {
        return std::atomic_load(&current_);
    }

    void replace(T value)
    {
        std::atomic_store(&current_, std::make_shared<const T>(std::move(value)));
    }

    template <class Edit>
    auto update(Edit edit) -> bool
    {
        auto before = read();
        for (;;)
        {
            auto next = std::make_shared<T>(*before);
            if constexpr (std::same_as<std::invoke_result_t<Edit&, T&>, bool>)
            {
                if (!edit(*next))
                    return false;
            }
            else
                edit(*next);
            if (std::atomic_compare_exchange_weak(
                    &current_,
                    &before,
                    std::shared_ptr<const T>{std::move(next)}))
                return true;
        }
    }
};

} // namespace cnetboot::framework::concurrency
