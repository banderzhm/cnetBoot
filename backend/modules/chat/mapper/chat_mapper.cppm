/**
 * @brief Mapper interface for chat sessions and messages.
 *        Decouples chat_service from concrete MySQL/ORM mapper implementations.
 */
export module cnetboot.chat.mapper.chat_mapper;

import std;
import cnetmod.coro.task;
import cnetboot.chat.domain.chat_domain;
import cnetboot.framework.error;
import cnetboot.framework.pagination;

export namespace cnetboot::chat {

struct chat_session_filter
{
    std::string category;
    cnetboot::framework::pagination::page_request page;
};

class chat_mapper
{
public:
    virtual ~chat_mapper() = default;

    [[nodiscard]] virtual auto create_session(const chat_session& value)
        -> cnetmod::task<std::expected<chat_session, cnetboot::framework::error::error_code>> = 0;

    [[nodiscard]] virtual auto find_session(std::uint64_t id) -> cnetmod::task<
        std::expected<std::optional<chat_session>, cnetboot::framework::error::error_code>> = 0;

    [[nodiscard]] virtual auto update_session(const chat_session& value)
        -> cnetmod::task<std::expected<chat_session, cnetboot::framework::error::error_code>> = 0;

    [[nodiscard]] virtual auto remove_session(std::uint64_t id)
        -> cnetmod::task<std::expected<void, cnetboot::framework::error::error_code>> = 0;

    [[nodiscard]] virtual auto find_session_page(const chat_session_filter& value)
        -> cnetmod::task<std::expected<
            cnetboot::framework::pagination::page_result<chat_session>,
            cnetboot::framework::error::error_code>> = 0;

    [[nodiscard]] virtual auto append_message(const chat_message& value)
        -> cnetmod::task<std::expected<chat_message, cnetboot::framework::error::error_code>> = 0;

    [[nodiscard]] virtual auto find_message_page(
        std::uint64_t session_id,
        const cnetboot::framework::pagination::page_request& page)
        -> cnetmod::task<std::expected<
            cnetboot::framework::pagination::page_result<chat_message>,
            cnetboot::framework::error::error_code>> = 0;

    [[nodiscard]] virtual auto find_recent_messages(std::uint64_t session_id, std::size_t limit)
        -> cnetmod::task<
            std::expected<std::vector<chat_message>, cnetboot::framework::error::error_code>> = 0;
};

} // namespace cnetboot::chat
