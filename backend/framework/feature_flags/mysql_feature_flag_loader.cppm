/**
 * @brief MySQL-backed loader that hot-reloads feature_flag_service from sys_feature_flag.
 */
export module cnetboot.framework.feature_flags.mysql;

import std;
import cnetmod.application;
import cnetmod.coro.task;
import cnetboot.framework.feature_flags;

export namespace cnetboot::framework::feature_flags {

class mysql_feature_flag_loader
{
public:
    mysql_feature_flag_loader(
        cnetmod::application::mysql_service& mysql,
        feature_flag_service& flags) noexcept;

    [[nodiscard]] auto sync_once()
        -> cnetmod::task<std::expected<std::size_t, std::string>>;

private:
    cnetmod::application::mysql_service* mysql_;
    feature_flag_service* flags_;
};

} // namespace cnetboot::framework::feature_flags
