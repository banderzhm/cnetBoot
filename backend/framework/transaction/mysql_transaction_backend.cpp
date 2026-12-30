module cnetboot.framework.transaction.mysql;

import std;
import cnetmod.application;
import cnetmod.coro.task;
import cnetmod.protocol.mysql;

namespace cnetboot::framework::transaction {

mysql_transaction_backend::mysql_transaction_backend(
    cnetmod::application::mysql_service& mysql) noexcept
    : mysql_{&mysql}
{
}

auto mysql_transaction_backend::begin()
    -> cnetmod::task<std::expected<void, std::string>>
{
    if (active_conn_) co_return std::unexpected{"Transaction already active"};
    ambiguous_ = false;
    auto conn = co_await mysql_->acquire();
    if (!conn)
        co_return std::unexpected{std::format(
            "failed to acquire mysql connection for transaction: {}",
            conn.error().message())};

    const auto res = co_await (*conn)->execute("START TRANSACTION");
    if (!res.ok())
        co_return std::unexpected{std::format("START TRANSACTION failed: {}", res.error_msg)};

    active_conn_.emplace(std::move(*conn));
    co_return {};
}

auto mysql_transaction_backend::commit()
    -> cnetmod::task<std::expected<void, std::string>>
{
    if (!active_conn_)
        co_return std::unexpected{"no active mysql transaction to commit"};

    ambiguous_ = true;
    const auto res = co_await (*active_conn_)->execute("COMMIT");
    // A server ERR packet is a definite rejection. A lost reply is not.
    ambiguous_ = !res.ok() && res.error_code == 0;
    if (!res.ok())
        co_return std::unexpected{std::format("COMMIT failed: {}", res.error_msg)};

    active_conn_.reset();
    co_return {};
}

auto mysql_transaction_backend::rollback() -> cnetmod::task<void>
{
    if (active_conn_)
    {
        try
        {
            if (ambiguous_) (*active_conn_)->close();
            else if (auto res = co_await (*active_conn_)->execute("ROLLBACK"); !res.ok())
                throw std::runtime_error("ROLLBACK failed");
        }
        catch (...)
        {
            (*active_conn_)->close();
            active_conn_.reset();
            throw;
        }
        active_conn_.reset();
    }
    co_return;
}

auto mysql_transaction_backend::connection() noexcept -> cnetmod::mysql::client*
{
    return active_conn_ ? &active_conn_->get() : nullptr;
}

} // namespace cnetboot::framework::transaction
