module;

#include <cnetmod/config.hpp>

module cnetboot.framework.mq.message_queue;

import std;
import cnetmod.io.io_context;
import cnetmod.protocol.redis;
import cnetboot.framework.config.saas_settings;
namespace cnetboot::framework::mq {
auto make_message_queue(const cnetboot::framework::config::mq_options& options,
    cnetmod::redis::redis_template* redis, cnetmod::io_context* io)
    -> std::expected<std::shared_ptr<message_queue>, std::string>
{
    if (const auto valid = cnetboot::framework::config::validate_mq_options(options); !valid)
        return std::unexpected{valid.error()};

    if (options.backend == "outbox")
        return std::make_shared<in_memory_message_queue>();

    if (options.backend == "redis_stream")
    {
        if (!redis)
            return std::unexpected{"mq.backend=redis_stream requires an active Redis client"};
        return std::make_shared<redis_stream_message_queue>(*redis, options);
    }

    if (options.backend == "amqp")
    {
#ifdef CNETMOD_HAS_PROTOCOL_AMQP091
        if (!io)
            return std::unexpected{"mq.backend=amqp requires an active io_context"};
        return detail::make_amqp091(*io, options);
#else
        return std::unexpected{
            "mq.backend=amqp requires cnetmod built with -DCNETMOD_ENABLE_AMQP091=ON"};
#endif
    }
    if (options.backend == "amqp10")
    {
#ifdef CNETMOD_HAS_PROTOCOL_AMQP10
        if (!io)
            return std::unexpected{"mq.backend=amqp10 requires an active io_context"};
        return detail::make_amqp10(*io, options);
#else
        return std::unexpected{
            "mq.backend=amqp10 requires cnetmod built with -DCNETMOD_ENABLE_AMQP10=ON"};
#endif
    }
    if (options.backend == "kafka")
    {
#ifdef CNETMOD_HAS_PROTOCOL_KAFKA
        if (!io)
            return std::unexpected{"mq.backend=kafka requires an active io_context"};
        return detail::make_kafka(*io, options);
#else
        return std::unexpected{
            "mq.backend=kafka requires cnetmod built with -DCNETMOD_ENABLE_KAFKA=ON"};
#endif
    }
    if (options.backend == "mqtt")
    {
#ifdef CNETMOD_HAS_PROTOCOL_MQTT
        if (!io)
            return std::unexpected{"mq.backend=mqtt requires an active io_context"};
        return detail::make_mqtt(*io, options);
#else
        return std::unexpected{
            "mq.backend=mqtt requires cnetmod built with -DCNETMOD_ENABLE_MQTT=ON"};
#endif
    }
    return std::unexpected{std::format("unsupported mq.backend '{}'", options.backend)};
}

} // namespace cnetboot::framework::mq
