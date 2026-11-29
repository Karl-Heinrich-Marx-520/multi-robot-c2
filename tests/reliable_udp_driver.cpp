// A small process controlled by the independent Python UDP test peer.
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <string>

#include "io/api/io.hpp"

int main(int argc, char** argv) {
    try {
        if (argc != 4) throw std::runtime_error("Expected mode, local port, peer port");
        const std::string mode = argv[1];
        c2::ReliabilityOptions options;
        options.retry_interval = std::chrono::milliseconds(40);
        options.delivery_timeout = std::chrono::milliseconds(700);
        c2::ReliableUdp io("c2", static_cast<std::uint16_t>(std::stoul(argv[2])),
                          {{"car_01", static_cast<std::uint16_t>(std::stoul(argv[3]))}}, options);
        std::cout << "SESSION " << io.session_id() << std::endl;
        auto event = [&](std::string code) {
            c2::Envelope envelope{c2::protocol_version, c2::make_id(), io.session_id(), std::nullopt,
                                  "c2", "car_01", c2::make_id(), c2::monotonic_time_ms()};
            return c2::Message{std::move(envelope), c2::Event{std::move(code), 0, {}}};
        };
        if (mode == "send" || mode == "restart") {
            io.send(event("FIRST"));
            io.send(event("SECOND"));
        } else if (mode == "expiry") {
            auto message = event("unused");
            message.body = c2::Task{c2::make_id(), "GUIDE", {}, c2::unix_time_ms() + 250, 0, 1000};
            io.send(message);
            io.send(event("AFTER"));
        } else if (mode == "capacity") {
            auto oversized = event("OVERSIZED");
            std::get<c2::Event>(oversized.body).payload["data"] = c2::JsonValue{std::string(1200, 'x')};
            bool rejected = false;
            try { io.send(oversized); } catch (const std::runtime_error&) { rejected = true; }
            if (!rejected) throw std::runtime_error("Oversized message accepted");
            auto first = event("0");
            io.send(first);
            io.send(first); // Does not allocate a second sequence.
            for (int i = 1; i < 128; ++i) io.send(event(std::to_string(i)));
            rejected = false;
            try { io.send(event("129")); } catch (const std::runtime_error&) { rejected = true; }
            if (!rejected || io.pending_count() != 128) throw std::runtime_error("Queue limit not enforced");
            std::cout << "CAPACITY_OK" << std::endl;
        }
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(mode == "receive" ? 3 : 2);
        bool sent_again = false;
        while (std::chrono::steady_clock::now() < end) {
            auto incoming = io.receive(std::chrono::milliseconds(20));
            if (incoming) {
                const auto* body = std::get_if<c2::Event>(&incoming->body);
                if (!body) throw std::runtime_error("Transport controls leaked to application");
                std::cout << "RECEIVED " << body->event_code << std::endl;
            }
            auto report = io.take_report();
            for (const auto& failure : report.failures) {
                std::cout << "FAILED " << static_cast<int>(failure.reason) << " " << failure.attempted << std::endl;
            }
            if (mode == "restart" && !report.failures.empty() && !sent_again) {
                io.send(event("NEW_STREAM"));
                sent_again = true;
            }
            if ((mode == "send" || mode == "expiry" || mode == "capacity" || (mode == "restart" && sent_again)) &&
                io.pending_count() == 0) break;
        }
        std::cout << "PENDING " << io.pending_count() << std::endl;
    } catch (const std::exception& error) {
        std::cerr << error.what() << std::endl;
        return 1;
    }
}
