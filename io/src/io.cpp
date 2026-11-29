#include "io/api/io.hpp"

#include <array>
#include <map>
#include <stdexcept>

#ifdef _WIN32
#include <windows.h>
#include <bcrypt.h>
#else
#include <fstream>
#endif

namespace c2 {
namespace {
void check_ports(const Ports& ports) {
    const std::array<std::uint16_t, 4> values{ports.center, ports.car, ports.uav, ports.dog};
    for (std::size_t i = 0; i < values.size(); ++i) {
        if (values[i] == 0) throw std::runtime_error("Port must be between 1 and 65535");
        for (std::size_t j = 0; j < i; ++j)
            if (values[i] == values[j]) throw std::runtime_error("Device ports must be distinct");
    }
}
}

std::string make_id() {
    std::array<unsigned char, 16> bytes{};
#ifdef _WIN32
    if (BCryptGenRandom(nullptr, bytes.data(), static_cast<ULONG>(bytes.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
        throw std::runtime_error("Could not generate random ID");
#else
    std::ifstream random("/dev/urandom", std::ios::binary);
    if (!random.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())))
        throw std::runtime_error("Could not generate random ID");
#endif
    constexpr char hex[] = "0123456789abcdef";
    std::string result;
    result.reserve(bytes.size() * 2);
    for (const auto b : bytes) { result.push_back(hex[b >> 4]); result.push_back(hex[b & 15]); }
    return result;
}

std::uint64_t unix_time_ms() {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count());
}
std::uint64_t monotonic_time_ms() {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

struct Io::Impl {
    explicit Impl(Ports input) : socket(center_id, (check_ports(input), input.center),
        std::map<std::string, std::uint16_t>{{car_id, input.car}, {uav_id, input.uav}, {dog_id, input.dog}}) {}
    ReliableUdp socket;
};
Io::Io(Ports ports) : impl_(std::make_unique<Impl>(ports)) {}
Io::~Io() = default;

void Io::send(const Message& message) {
    if (message.envelope.src_id != center_id) throw std::runtime_error("Only c2 can send from the center socket");
    impl_->socket.send(message);
}

std::optional<Message> Io::receive(std::chrono::milliseconds timeout) {
    auto incoming = impl_->socket.receive(timeout);
    if (!incoming) return std::nullopt;
    auto message = std::move(*incoming);
    if (message.envelope.dst_id != center_id || message.envelope.src_id == center_id)
        throw std::runtime_error("Unexpected UDP sender or destination");
    return message;
}

const std::string& Io::session_id() const { return impl_->socket.session_id(); }
std::size_t Io::pending_count() const { return impl_->socket.pending_count(); }
std::vector<DeliveryFailure> Io::take_failures() { return impl_->socket.take_failures(); }
DeliveryReport Io::take_report() { return impl_->socket.take_report(); }

}  // namespace c2
