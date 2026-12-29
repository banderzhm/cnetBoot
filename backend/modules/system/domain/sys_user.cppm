module;

#include <cnetmod/orm.hpp>

export module cnetboot.system.domain.sys_user;

import std;
import cnetmod.orm;

export namespace cnetboot::system {

/**
 * @brief Persistent system user managed by cnetmod ORM policies.
 */
struct sys_user {
    std::int64_t user_id{};
    std::int64_t dept_id{};
  std::string user_name;
  std::string password_hash;
  std::string nick_name;
  std::string email;
  int email_verified{};
  int status{};
  int deleted{};
  std::int64_t version{};
  cnetmod::orm::calendar_datetime created_at{};
  cnetmod::orm::calendar_datetime updated_at{};
};

[[nodiscard]] inline auto normalize_account_email(std::string_view value) -> std::string
{
    const auto first = value.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos) return {};
    value = value.substr(first, value.find_last_not_of(" \t\r\n") - first + 1);
    std::string result{value};
    for (auto& ch : result)
        if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
    return result;
}

[[nodiscard]] inline auto valid_account_email(std::string_view value) -> bool
{
    if (value.empty() || value.size() > 128) return false;
    const auto at = value.find('@');
    if (at == std::string_view::npos || at == 0 || at > 64 ||
        value.find('@', at + 1) != std::string_view::npos) return false;
    const auto local = value.substr(0, at);
    if (local.front() == '.' || local.back() == '.' || local.contains("..")) return false;
    constexpr std::string_view punctuation{".!#$%&'*+-/=?^_`{|}~"};
    const auto is_alnum = [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
    };
    for (const auto c : local)
        if (!is_alnum(c) && !punctuation.contains(c)) return false;
    auto domain = value.substr(at + 1);
    if (!domain.contains('.')) return false;
    while (!domain.empty())
    {
        const auto dot = domain.find('.');
        const auto label = domain.substr(0, dot);
        if (label.empty() || label.size() > 63 || label.front() == '-' || label.back() == '-')
            return false;
        for (const auto c : label)
            if (!is_alnum(c) && c != '-') return false;
        if (dot == std::string_view::npos) break;
        domain.remove_prefix(dot + 1);
    }
    return true;
}

} // namespace cnetboot::system

CNETMOD_MODEL(cnetboot::system::sys_user, "sys_user",
    CNETMOD_FIELD(user_id, "user_id", bigint, PK | AUTO_INC | DATA_OWNER),
    CNETMOD_FIELD(dept_id, "dept_id", bigint, DATA_PARTITION),
              CNETMOD_FIELD(user_name, "user_name", varchar),
              CNETMOD_FIELD(password_hash, "password_hash", varchar),
              CNETMOD_FIELD(nick_name, "nick_name", varchar),
              CNETMOD_FIELD(email, "email", varchar),
              CNETMOD_FIELD(email_verified, "email_verified", tinyint),
              CNETMOD_FIELD(status, "status", tinyint),
              CNETMOD_FIELD(deleted, "deleted", tinyint, LOGIC_DELETE),
              CNETMOD_FIELD(version, "version", bigint, VERSION),
              CNETMOD_FIELD(created_at, "created_at", datetime, FILL_INSERT),
              CNETMOD_FIELD(updated_at, "updated_at", datetime,
                            FILL_INSERT_UPDATE))
