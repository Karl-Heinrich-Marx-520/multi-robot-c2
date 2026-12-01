#include <chrono>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

#include "io/api/io.hpp"
#include "proto/messages.hpp"

namespace {
using namespace std::chrono_literals;

unsigned parse_integer(const std::string& text, unsigned min, unsigned max) {
    if (text.empty() || text.find_first_not_of("0123456789") != std::string::npos)
        throw std::runtime_error("Invalid integer: " + text);
    const auto value = std::stoul(text);
    if (value < min || value > max) throw std::runtime_error("Out of range: " + text);
    return static_cast<unsigned>(value);
}

int send_event(const c2::Ports& ports, c2::Event event) {
    c2::ReliableUdp dog(c2::dog_id, ports.dog, {{c2::center_id, ports.center}});
    const auto id = c2::make_id();
    c2::Envelope envelope{c2::protocol_version, id, dog.session_id(), std::nullopt,
                          c2::dog_id, c2::center_id, id, c2::monotonic_time_ms()};
    std::cout << "EVENT " << event.event_code << " msg_id=" << id
              << " src=127.0.0.1:" << ports.dog << " dst=127.0.0.1:" << ports.center << std::endl;
    dog.send(c2::Message{envelope, std::move(event)});
    bool delivered = false;
    bool receipted = false;
    const auto deadline = std::chrono::steady_clock::now() + 65s;
    while (std::chrono::steady_clock::now() < deadline) {
        const auto incoming = dog.receive(50ms);
        if (incoming && incoming->envelope.src_id == c2::center_id &&
            incoming->envelope.dst_session_id == dog.session_id() &&
            incoming->envelope.trace_id == id) {
            const auto* receipt = std::get_if<c2::Receipt>(&incoming->body);
            receipted = receipted || (receipt && receipt->ack_for_msg_id == id);
        }
        const auto report = dog.take_report();
        for (const auto& confirmed : report.delivered_msg_ids) {
            if (confirmed == id) {
                delivered = true;
                std::cout << "TRANSPORT_ACK msg_id=" << id << std::endl;
            }
        }
        if (receipted && (delivered || !report.failures.empty())) {
            std::cout << "RECEIPT ack_for_msg_id=" << id << std::endl;
            return 0;
        }
        for (const auto& failure : report.failures) {
            if (failure.msg_id == id)
                throw std::runtime_error(failure.attempted ? "EVENT delivery unconfirmed"
                                                           : "EVENT DATA was never sent");
        }
    }
    if (receipted) {
        std::cout << "RECEIPT ack_for_msg_id=" << id << std::endl;
        return 0;
    }
    throw std::runtime_error("Timed out waiting for the matching business RECEIPT");
}
}  // namespace

int main(int argc, char** argv) {
    try {
        c2::Ports ports;
        std::vector<std::string> args;
        for (int i = 1; i < argc; ++i) {
            const std::string arg = argv[i];
            if (arg == "--help") {
                std::cout << "Usage: dog_send.sh [--dog-port N] [--center-port N]"
                             " event [A|B|C] [ratio 0..1] [severity 0..2]\n";
                return 0;
            }
            if (arg == "--dog-port" || arg == "--center-port") {
                if (++i >= argc) throw std::runtime_error("Missing value for " + arg);
                const auto port = static_cast<std::uint16_t>(parse_integer(argv[i], 1, 65535));
                if (arg == "--dog-port") ports.dog = port;
                else ports.center = port;
            } else {
                args.push_back(arg);
            }
        }
        if (args.empty() || args.front() != "event" || args.size() > 4)
            throw std::runtime_error("Expected event [A|B|C] [ratio] [severity]; see --help");
        const std::string channel = args.size() > 1 ? args[1] : "A";
        if (channel != "A" && channel != "B" && channel != "C")
            throw std::runtime_error("Channel must be A, B or C");
        double ratio = 0.8;
        if (args.size() > 2) {
            std::size_t end = 0;
            ratio = std::stod(args[2], &end);
            if (end != args[2].size() || !std::isfinite(ratio) || ratio < 0 || ratio > 1)
                throw std::runtime_error("Ratio must be in [0, 1]");
        }
        const auto severity = static_cast<std::uint8_t>(args.size() > 3 ? parse_integer(args[3], 0, 2) : 1);
        return send_event(ports, {channel + "_BLOCKED", severity,
                                  {{"channel", c2::JsonValue{channel}}, {"block_ratio", c2::JsonValue{ratio}}}});
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
