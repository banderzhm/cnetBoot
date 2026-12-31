/**
 * @brief Deep application liveness and readiness probe aggregator.
 */
export module cnetboot.framework.health.readiness_probe;

import std;
import cnetboot.framework.concurrency.published_state;
import cnetmod.coro.task;
import cnetmod.protocol.http;

export namespace cnetboot::framework::health {

struct probe_check_result
{
    std::string name;
    bool healthy{true};
    bool required{true};
    std::int64_t latency_ms{0};
    std::string detail;
};

struct readiness_report
{
    bool ready{true};
    std::vector<probe_check_result> checks;

    [[nodiscard]] auto to_json() const -> std::string;
};

using probe_check_fn =
    std::function<cnetmod::task<probe_check_result>()>;

class readiness_aggregator
{
public:
    void add_check(std::string name, bool required, probe_check_fn check);

    [[nodiscard]] auto evaluate() const -> cnetmod::task<readiness_report>;

private:
    struct entry
    {
        std::string name;
        bool required{true};
        probe_check_fn check;
    };

    cnetboot::framework::concurrency::published_state<std::vector<entry>> checks_;
};

struct runtime_metrics_snapshot
{
    std::size_t in_flight_requests{0};
    bool draining{false};
    std::size_t outbound_idle_connections{0};
};

[[nodiscard]] auto render_runtime_prometheus_metrics(
    const runtime_metrics_snapshot& snapshot) -> std::string;

[[nodiscard]] auto liveness_handler() -> cnetmod::http::handler_fn;

[[nodiscard]] auto readiness_handler(
    std::shared_ptr<readiness_aggregator> aggregator) -> cnetmod::http::handler_fn;

} // namespace cnetboot::framework::health
