#pragma once

#include <chrono>
#include <cstdint>
#include <memory>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "proto/messages.hpp"

namespace c2 {

inline constexpr const char* center_id = "c2";
inline constexpr const char* car_id = "car_01";
inline constexpr const char* uav_id = "uav_01";
inline constexpr const char* dog_id = "dog_01";

struct Ports {
    std::uint16_t center{19000};
    std::uint16_t car{19001};
    std::uint16_t uav{19002};
    std::uint16_t dog{19003};
};

struct ReliabilityOptions {
    std::chrono::milliseconds retry_interval{200};
    std::chrono::milliseconds delivery_timeout{60000};
};
enum class DeliveryFailureReason { timeout, expired, peer_restarted, stream_aborted };
struct DeliveryFailure {
    std::string dst_id;
    std::string msg_id;
    DeliveryFailureReason reason;
    bool attempted; // A data send was attempted; execution may have happened.
};
struct DeliveryReport {
    std::vector<std::string> delivered_msg_ids;
    std::vector<DeliveryFailure> failures;
};

// Single-threaded. Call receive() continuously to drive handshakes, ACKs and retries.
class ReliableUdp {
public:
    ReliableUdp(std::string local_id, std::uint16_t local_port,
                std::map<std::string, std::uint16_t> peer_ports,
                ReliabilityOptions options = {});
    ~ReliableUdp();
    ReliableUdp(const ReliableUdp&) = delete;
    ReliableUdp& operator=(const ReliableUdp&) = delete;

    const std::string& session_id() const;
    void send(const Message& message);
    std::optional<Message> receive(std::chrono::milliseconds timeout);
    std::size_t pending_count() const;
    std::vector<DeliveryFailure> take_failures();
    DeliveryReport take_report();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// One UTF-8 JSON object per datagram. Throws std::runtime_error on invalid input.
std::string encode_json(const Message& message);
Message decode_json(const std::string& json);
std::string make_id();
std::uint64_t unix_time_ms();
std::uint64_t monotonic_time_ms();

// Single-threaded; the socket closes when this object is destroyed.
class Io {
public:
    explicit Io(Ports ports = {});
    ~Io();
    Io(const Io&) = delete;
    Io& operator=(const Io&) = delete;

    // Queues for reliable delivery; does not mean device acceptance.
    void send(const Message& message);
    // Pumps transport and returns one ordered business/LINK message, or nullopt.
    std::optional<Message> receive(std::chrono::milliseconds timeout);
    const std::string& session_id() const;
    std::size_t pending_count() const;
    std::vector<DeliveryFailure> take_failures();
    DeliveryReport take_report();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace c2
