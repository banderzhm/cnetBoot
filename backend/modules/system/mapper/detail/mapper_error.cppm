export module cnetboot.system.mapper.mapper_error;

import std;
import cnetmod.orm;

export namespace cnetboot::system {

template <class T>
[[nodiscard]] auto failure_of(const cnetmod::orm::model_result<T>& result) -> std::string
{
    if (!result.error_msg.empty())
        return result.error_msg;
    if (result.framework_error)
        return result.framework_error.message();
    return "database operation failed";
}

} // namespace cnetboot::system
