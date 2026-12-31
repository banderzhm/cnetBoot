/**
 * @brief Real MySQL single-connection transaction backend for unit_of_work.
 *
 * Acquires one pooled MySQL connection on begin(), executes START TRANSACTION,
 * exposes that pinned connection for all writes in the unit of work, and runs
 * COMMIT or ROLLBACK before releasing the connection back to the pool.
 */
export module cnetboot.framework.transaction.mysql;

import std;
import cnetmod.application;
import cnetmod.coro.task;
import cnetmod.protocol.mysql;
import cnetboot.framework.transaction.unit_of_work;

export namespace cnetboot::framework::transaction {

class mysql_transaction_backend final : public transaction_backend
{
public:
    explicit mysql_transaction_backend(cnetmod::application::mysql_service& mysql) noexcept;

    [[nodiscard]] auto begin()
        -> cnetmod::task<std::expected<void, std::string>> override;

    [[nodiscard]] auto commit()
        -> cnetmod::task<std::expected<void, std::string>> override;

    [[nodiscard]] auto ambiguous_commit() const noexcept -> bool override { return ambiguous_; }
    [[nodiscard]] auto rollback()
        -> cnetmod::task<void> override;

    /// Returns the pinned MySQL client for executing statements inside the active transaction.
    [[nodiscard]] auto connection() noexcept -> cnetmod::mysql::client*;

private:
    cnetmod::application::mysql_service* mysql_;
    bool ambiguous_{};
    std::optional<cnetmod::mysql::pooled_connection> active_conn_;
    std::optional<cnetmod::mysql::transaction_guard> transaction_;
};

} // namespace cnetboot::framework::transaction
