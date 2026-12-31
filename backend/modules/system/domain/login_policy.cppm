export module cnetboot.system.domain.login_policy;

import std;

export namespace cnetboot::system {

enum class login_subject
{
    account,
    client
};

struct failure_rule
{
    std::uint32_t limit;
    std::chrono::seconds window;
    std::chrono::seconds lock_duration;
};

} // namespace cnetboot::system
