module cnetboot.framework.transaction.mysql;

import std;
import cnetmod.application;
import cnetmod.coro.task;
import cnetmod.protocol.mysql;
import cnetmod.orm;

namespace cnetboot::framework::transaction {

mysql_transaction_backend::mysql_transaction_backend(cnetmod::application::mysql_service& mysql) noexcept
    : mysql_{&mysql}
{}

auto mysql_transaction_backend::begin() -> cnetmod::task<std::expected<void, std::string>>
{
    if (active_conn_)
        co_return std::unexpected{"Transaction already active"};
    ambiguous_ = false;
    auto conn = co_await mysql_->acquire();
    if (!conn)
        co_return std::unexpected{
            std::format("failed to acquire mysql connection for transaction: {}", conn.error().message())
        };

    auto tx = co_await cnetmod::mysql::transaction::begin(conn->get());
    if (!tx)
        co_return std::unexpected{tx.error()};
    active_conn_.emplace(std::move(*conn));
    transaction_.emplace(std::move(*tx));
    co_return {};
}

auto mysql_transaction_backend::commit() -> cnetmod::task<std::expected<void, std::string>>
{
    if (!active_conn_ || !transaction_ || transaction_->is_committed())
        co_return std::unexpected{"no active mysql transaction to commit"};

    ambiguous_ = true;
    const auto res = co_await transaction_->commit();
    // A server ERR packet is a definite rejection. A lost reply is not.
    ambiguous_ = !res.ok() && res.error_code == 0;
    if (!res.ok())
        co_return std::unexpected{std::format("COMMIT failed: {}", res.error_msg)};

    transaction_.reset();
    active_conn_.reset();
    co_return {};
}

auto mysql_transaction_backend::rollback() -> cnetmod::task<void>
{
    if (active_conn_)
    {
        try
        {
            if (ambiguous_)
                (*active_conn_)->close();
            else
            {
                // A rejected commit consumes the SDK guard. Roll back on the
                // pinned session even when the guard cannot be reused.
                cnetmod::orm::mysql_database_session session{active_conn_->get()};
                if (auto rolled = co_await session.rollback_transaction(); !rolled)
                    throw std::runtime_error{rolled.error()};
            }
        }
        catch (...)
        {
            (*active_conn_)->close();
            transaction_.reset();
            active_conn_.reset();
            throw;
        }
        transaction_.reset();
        active_conn_.reset();
    }
    co_return;
}

auto mysql_transaction_backend::connection() noexcept -> cnetmod::mysql::client*
{
    return active_conn_ ? &active_conn_->get() : nullptr;
}

} // namespace cnetboot::framework::transaction
