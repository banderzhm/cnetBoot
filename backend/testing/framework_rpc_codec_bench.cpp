import std;
import cnetboot.framework.web.wire;
import cnetboot.system.dto.auth_dto;
import cnetboot.chat.dto.chat_session_dto;
import cnetboot.chat.dto.chat_message_dto;

namespace wire = cnetboot::framework::web::wire;
template <class T>
void run(std::string_view label, const T& input, int iterations)
{
    wire::message<T> codec;
    std::vector<double> samples;
    std::size_t count{};
    auto initial = codec.serialize(input);
    for (int pass = 0; pass < 8; ++pass)
    {
        auto start = std::chrono::steady_clock::now();
        for (int i = 0; i < iterations; ++i)
        {
            auto data = codec.serialize(input);
            auto result = codec.parse(data);
            if (!result)
                throw std::logic_error("codec failure");
            count += data.size();
        }
        auto time = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start);
        if (pass)
            samples.push_back(time.count() / iterations);
    }
    std::ranges::sort(samples);
    if (count != initial.size() * iterations * 8)
        throw std::logic_error("unstable length");
    std::println("{} {} bytes {:.1f} ns/roundtrip", label, initial.size(), samples[3]);
}

int main(int argc, char**)
{
    if (!wire::enabled())
        return 0;
    int n = argc > 1 ? 50000 : 100;
    run("login", cnetboot::system::login_request{"client@example.org", "test-only-credential"}, n);
    run("tokens",
        cnetboot::system::token_response{
            .access_token = std::string(512, 'a'),
            .refresh_token = std::string(128, 'r'),
            .expires_in = 3600
        },
        n);
    using namespace cnetboot::chat::dto;
    chat_page_response<chat_message_response> page;
    page.items.resize(20);
    for (auto& item : page.items)
        item.content.assign(256, 'x');
    run("chat-page", page, n / 20);
}
