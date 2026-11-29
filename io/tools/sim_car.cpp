// Manual loopback peer: communication example only, never controls a real car.
#include <chrono>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>

#include "io/api/io.hpp"

namespace {
struct Record {
    std::string action_and_params;
    bool accepted;
    std::optional<std::string> reason;
};
std::uint16_t port(const std::string& value) {
    std::size_t used = 0;
    const auto number = std::stoul(value, &used);
    if (used != value.size() || number == 0 || number > 65535) throw std::runtime_error("Invalid port");
    return static_cast<std::uint16_t>(number);
}
}

int main(int argc, char** argv) {
    try {
        std::uint16_t car_port = 19001, center_port = 19000;
        for (int i = 1; i < argc; ++i) {
            const std::string option = argv[i];
            if (i + 1 == argc) throw std::runtime_error("Missing port value");
            const auto value = port(argv[++i]);
            if (option == "--car-port") car_port = value;
            else if (option == "--center-port") center_port = value;
            else throw std::runtime_error("Unknown option: " + option);
        }
        c2::ReliableUdp io(c2::car_id, car_port, {{c2::center_id, center_port}});
        std::map<std::string, Record> tasks;
        std::cout << "Simulated car listening on 127.0.0.1:" << car_port << " (v2)" << std::endl;
        while (true) {
            const auto incoming = io.receive(std::chrono::milliseconds(50));
            for (const auto& failure : io.take_report().failures)
                std::cerr << "Delivery unconfirmed: " << failure.msg_id << std::endl;
            if (!incoming) continue;
            const auto* task = std::get_if<c2::Task>(&incoming->body);
            if (!task) continue;
            // Compare immutable task content, independently of request message/session IDs.
            auto canonical = *incoming;
            canonical.transport.reset();
            canonical.envelope = c2::Envelope{c2::protocol_version, std::string(32, '0'),
                std::string(32, '0'), std::nullopt, c2::center_id, c2::car_id, task->task_id, 0};
            const auto content = c2::encode_json(canonical);
            auto previous = tasks.find(task->task_id);
            bool accepted;
            std::optional<std::string> reason;
            if (previous != tasks.end()) {
                accepted = previous->second.accepted;
                reason = previous->second.reason;
                if (previous->second.action_and_params != content) { accepted = false; reason = "ID_CONFLICT"; }
            } else {
                const auto now = c2::unix_time_ms();
                accepted = true;
                if (now >= task->expire_at_unix_ms || task->expire_at_unix_ms - now <= task->max_clock_skew_ms)
                    reason = "EXPIRED";
                else if (task->action != "GUIDE") reason = "CAPABILITY";
                else if (task->execution_timeout_ms == 0) reason = "BAD_PARAM";
                accepted = !reason;
                tasks.emplace(task->task_id, Record{content, accepted, reason});
                if (accepted) std::cout << "Simulated GUIDE " << task->task_id << ": execute once" << std::endl;
            }
            auto envelope = [&] {
                return c2::Envelope{c2::protocol_version, c2::make_id(), io.session_id(),
                    incoming->envelope.session_id, c2::car_id, c2::center_id,
                    incoming->envelope.trace_id, c2::monotonic_time_ms()};
            };
            io.send({envelope(), c2::Ack{incoming->envelope.msg_id, task->task_id, accepted, reason}});
            if (accepted)
                io.send({envelope(), c2::Result{task->task_id, c2::ResultStatus::success,
                    {{"simulated", c2::JsonValue{true}}}}});
        }
    } catch (const std::exception& error) {
        std::cerr << error.what() << std::endl;
        return 1;
    }
}
