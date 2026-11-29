#include "io/api/io.hpp"

#include <algorithm>
#include <deque>
#include <limits>
#include <stdexcept>
#include <unordered_set>

#include "io/src/udp.hpp"

namespace c2 {
namespace {
using Clock = std::chrono::steady_clock;
constexpr std::uint64_t window_size = 32;
constexpr std::size_t queue_limit = 128;
constexpr std::size_t dedup_limit = 4096;

bool control(const MessageBody& body) {
    return std::holds_alternative<TransportOpen>(body) ||
        std::holds_alternative<TransportReady>(body) || std::holds_alternative<TransportAck>(body);
}
std::optional<std::uint64_t> remaining_lifetime(const Message& message) {
    std::uint64_t expiry;
    std::uint32_t skew;
    if (const auto* task = std::get_if<Task>(&message.body)) {
        expiry = task->expire_at_unix_ms; skew = task->max_clock_skew_ms;
    } else if (const auto* cancel = std::get_if<Cancel>(&message.body)) {
        expiry = cancel->expire_at_unix_ms; skew = cancel->max_clock_skew_ms;
    } else return std::nullopt;
    const auto now = unix_time_ms();
    if (now >= expiry || expiry - now <= skew) return 0;
    return expiry - now - skew;
}
struct Pending {
    Message message;
    std::string wire;
    Clock::time_point deadline;
    Clock::time_point last_sent{};
    bool attempted{false};
    bool limited_by_expiry{false};
};
struct Sender {
    std::string stream_id;
    std::optional<std::string> peer_session;
    std::string token;
    std::uint64_t next_seq{1};
    std::uint64_t sent_seq{};
    Clock::time_point last_open{};
    std::string open_nonce;
    std::deque<Pending> pending;
};
struct Challenge {
    std::string session;
    std::string stream_id;
    std::string token;
    Clock::time_point created;
};
struct Receiver {
    std::string session;
    std::string stream_id;
    std::string token;
    std::uint64_t next_seq{1};
    std::map<std::uint64_t, Message> reordered;
};
struct Peer {
    std::uint16_t port{};
    Sender sender;
    Receiver receiver;
    std::deque<Challenge> challenges;
    std::unordered_set<std::string> retired_sessions;
    std::unordered_set<std::string> retired_streams;
    // Kept for this process lifetime, independently of transport stream resets.
    std::unordered_set<std::string> delivered_ids;
    std::deque<std::string> delivered_order;
};
}

struct ReliableUdp::Impl {
    Impl(std::string id, std::uint16_t port, const std::map<std::string, std::uint16_t>& ports,
         ReliabilityOptions input)
        : local_id(std::move(id)), session(make_id()), socket(port), options(input) {
        if (local_id.empty() || port == 0 || ports.empty() || options.retry_interval.count() <= 0 ||
            options.delivery_timeout.count() <= 0)
            throw std::runtime_error("Invalid reliable UDP configuration");
        for (const auto& [peer_id, peer_port] : ports) {
            if (peer_id.empty() || peer_id == local_id || peer_port == 0 || peer_port == port)
                throw std::runtime_error("Invalid reliable UDP peer");
            Peer peer;
            peer.port = peer_port;
            peers.emplace(peer_id, std::move(peer));
        }
    }

    void send_control(const std::string& dst, const std::optional<std::string>& dst_session, MessageBody body) {
        Envelope envelope{protocol_version, make_id(), session, dst_session, local_id, dst,
                          std::nullopt, monotonic_time_ms()};
        socket.send(peers.at(dst).port, encode_json(Message{std::move(envelope), std::move(body)}));
    }

    void abort_stream(const std::string& id, Peer& peer, DeliveryFailureReason reason,
                      const std::string& failed_msg = {}) {
        for (const auto& item : peer.sender.pending) {
            failures.push_back({id, item.message.envelope.msg_id,
                failed_msg.empty() || item.message.envelope.msg_id == failed_msg ? reason :
                    DeliveryFailureReason::stream_aborted, item.attempted});
        }
        peer.sender = Sender{};
    }

    void pump() {
        const auto now = Clock::now();
        for (auto& [id, peer] : peers) {
            auto& tx = peer.sender;
            // Never skip a missing sequence: close the stream and report all outstanding messages.
            auto expired = std::find_if(tx.pending.begin(), tx.pending.end(), [&](const Pending& item) {
                auto lifetime = remaining_lifetime(item.message);
                return now >= item.deadline || (lifetime && *lifetime == 0);
            });
            if (expired != tx.pending.end()) {
                const auto lifetime = remaining_lifetime(expired->message);
                const auto reason = expired->limited_by_expiry || (lifetime && *lifetime == 0) ?
                    DeliveryFailureReason::expired : DeliveryFailureReason::timeout;
                abort_stream(id, peer, reason, expired->message.envelope.msg_id);
                continue;
            }
            if (tx.pending.empty()) continue;
            // OPEN also probes a restarted receiver when DATA is no longer acknowledged.
            if (tx.last_open == Clock::time_point{} || now - tx.last_open >= options.retry_interval) {
                if (tx.open_nonce.empty()) tx.open_nonce = make_id();
                send_control(id, std::nullopt, TransportOpen{tx.stream_id, tx.open_nonce});
                tx.last_open = now;
            }
            if (!tx.peer_session) continue;
            std::size_t count = 0;
            for (auto& item : tx.pending) {
                if (count++ == window_size) break;
                if (item.last_sent != Clock::time_point{} && now - item.last_sent < options.retry_interval) continue;
                auto lifetime = remaining_lifetime(item.message);
                if (lifetime && *lifetime == 0) break;
                if (item.wire.empty()) {
                    auto wire = item.message;
                    wire.envelope.dst_session_id = tx.peer_session;
                    wire.transport->token = tx.token;
                    item.wire = encode_json(wire);
                }
                item.attempted = true;
                tx.sent_seq = std::max(tx.sent_seq, item.message.transport->seq);
                socket.send(peer.port, item.wire);
                item.last_sent = now;
            }
        }
    }

    void on_open(const Message& message, Peer& peer, const TransportOpen& open) {
        const auto stream_key = message.envelope.session_id + open.stream_id;
        if (peer.retired_sessions.count(message.envelope.session_id) || peer.retired_streams.count(stream_key)) return;
        const auto& rx = peer.receiver;
        if (rx.stream_id == open.stream_id && rx.session == message.envelope.session_id) {
            send_control(message.envelope.src_id, rx.session, TransportReady{rx.stream_id, open.nonce, rx.token});
            return;
        }
        const auto now = Clock::now();
        while (!peer.challenges.empty() && now - peer.challenges.front().created >= options.delivery_timeout)
            peer.challenges.pop_front();
        auto candidate = std::find_if(peer.challenges.begin(), peer.challenges.end(), [&](const Challenge& item) {
            return item.stream_id == open.stream_id && item.session == message.envelope.session_id;
        });
        if (candidate == peer.challenges.end()) {
            if (peer.challenges.size() == 4) peer.challenges.pop_front();
            peer.challenges.push_back({message.envelope.session_id, open.stream_id, make_id(), now});
            candidate = std::prev(peer.challenges.end());
        }
        send_control(message.envelope.src_id, candidate->session,
                     TransportReady{candidate->stream_id, open.nonce, candidate->token});
    }

    void on_ready(const Message& message, Peer& peer, const TransportReady& response) {
        auto& tx = peer.sender;
        if (tx.pending.empty() || response.stream_id != tx.stream_id || response.nonce != tx.open_nonce) return;
        if (tx.peer_session && (*tx.peer_session != message.envelope.session_id || tx.token != response.token)) {
            peer.retired_sessions.insert(*tx.peer_session);
            abort_stream(message.envelope.src_id, peer, DeliveryFailureReason::peer_restarted);
            return;
        }
        for (const auto& item : tx.pending) {
            if (item.message.envelope.dst_session_id &&
                *item.message.envelope.dst_session_id != message.envelope.session_id) {
                abort_stream(message.envelope.src_id, peer, DeliveryFailureReason::peer_restarted);
                return;
            }
        }
        tx.peer_session = message.envelope.session_id;
        tx.token = response.token;
        tx.open_nonce.clear();
        tx.last_open = Clock::now();
    }

    void on_ack(const Message& message, Peer& peer, const TransportAck& ack) {
        auto& tx = peer.sender;
        if (message.envelope.session_id != tx.peer_session || ack.stream_id != tx.stream_id ||
            ack.token != tx.token || ack.ack_seq > tx.sent_seq) return;
        while (!tx.pending.empty() && tx.pending.front().message.transport->seq <= ack.ack_seq)
        {
            delivered.push_back(tx.pending.front().message.envelope.msg_id);
            tx.pending.pop_front();
        }
    }

    void on_data(Message message, Peer& peer) {
        const auto transport = *message.transport;
        const auto id = message.envelope.src_id;
        auto& rx = peer.receiver;
        if (peer.retired_sessions.count(message.envelope.session_id)) return;
        if (rx.stream_id != transport.stream_id || rx.session != message.envelope.session_id || rx.token != transport.token) {
            const auto stream_key = message.envelope.session_id + transport.stream_id;
            if (peer.retired_streams.count(stream_key)) return;
            auto challenge = std::find_if(peer.challenges.begin(), peer.challenges.end(), [&](const Challenge& item) {
                return item.stream_id == transport.stream_id && item.session == message.envelope.session_id &&
                    item.token == transport.token && Clock::now() - item.created < options.delivery_timeout;
            });
            if (challenge == peer.challenges.end() || transport.seq > window_size) return;
            // Only proof of a fresh receiver-generated token can replace an active stream.
            if (peer.sender.peer_session && *peer.sender.peer_session != message.envelope.session_id)
                abort_stream(id, peer, DeliveryFailureReason::peer_restarted);
            if (!rx.session.empty()) {
                if (rx.session == message.envelope.session_id)
                    peer.retired_streams.insert(rx.session + rx.stream_id);
                else
                    peer.retired_sessions.insert(rx.session);
            }
            rx = Receiver{};
            rx.session = challenge->session; rx.stream_id = challenge->stream_id; rx.token = challenge->token;
            peer.challenges.clear();
        }
        const auto seq = transport.seq;
        if (seq >= rx.next_seq && seq - rx.next_seq < window_size)
            rx.reordered.emplace(seq, std::move(message));
        drain(peer);
        send_control(id, rx.session, TransportAck{rx.stream_id, rx.token, rx.next_seq - 1});
    }

    bool drain(Peer& peer) {
        auto& rx = peer.receiver;
        const auto before = rx.next_seq;
        while (ready.size() < queue_limit) {
            auto next = rx.reordered.find(rx.next_seq);
            if (next == rx.reordered.end()) break;
            auto ordered = std::move(next->second);
            rx.reordered.erase(next);
            ++rx.next_seq;
            if (peer.delivered_ids.insert(ordered.envelope.msg_id).second) {
                peer.delivered_order.push_back(ordered.envelope.msg_id);
                if (peer.delivered_order.size() > dedup_limit) {
                    peer.delivered_ids.erase(peer.delivered_order.front());
                    peer.delivered_order.pop_front();
                }
                ready.push_back(std::move(ordered));
            }
        }
        return rx.next_seq != before;
    }

    void process(const detail::Datagram& datagram) {
        auto message = decode_json(datagram.data);
        const auto found = peers.find(message.envelope.src_id);
        if (message.envelope.dst_id != local_id || found == peers.end() ||
            datagram.address != 0x7f000001U || datagram.port != found->second.port) return;
        auto& peer = found->second;
        if (const auto* open = std::get_if<TransportOpen>(&message.body)) {
            if (!message.envelope.dst_session_id || message.envelope.dst_session_id == session)
                on_open(message, peer, *open);
            return;
        }
        if (message.envelope.dst_session_id != session) return;
        if (const auto* response = std::get_if<TransportReady>(&message.body)) on_ready(message, peer, *response);
        else if (const auto* ack = std::get_if<TransportAck>(&message.body)) on_ack(message, peer, *ack);
        else if (message.transport) on_data(std::move(message), peer);
    }

    std::string local_id;
    std::string session;
    detail::UdpSocket socket;
    ReliabilityOptions options;
    std::map<std::string, Peer> peers;
    std::deque<Message> ready;
    std::vector<DeliveryFailure> failures;
    std::vector<std::string> delivered;
};

ReliableUdp::ReliableUdp(std::string local_id, std::uint16_t local_port,
                         std::map<std::string, std::uint16_t> peer_ports, ReliabilityOptions options)
    : impl_(std::make_unique<Impl>(std::move(local_id), local_port, peer_ports, options)) {}
ReliableUdp::~ReliableUdp() = default;
const std::string& ReliableUdp::session_id() const { return impl_->session; }

void ReliableUdp::send(const Message& input) {
    if (input.envelope.src_id != impl_->local_id || input.envelope.session_id != impl_->session || control(input.body) || input.transport)
        throw std::runtime_error("Message source/session mismatch or reserved transport fields");
    auto found = impl_->peers.find(input.envelope.dst_id);
    if (found == impl_->peers.end()) throw std::runtime_error("Unknown reliable UDP destination");
    auto& tx = found->second.sender;
    const auto original = encode_json(input);
    for (const auto& item : tx.pending) {
        if (item.message.envelope.msg_id != input.envelope.msg_id) continue;
        auto existing = item.message;
        existing.transport.reset();
        if (encode_json(existing) != original) throw std::runtime_error("msg_id reused with different content");
        return;
    }
    if (tx.pending.size() >= queue_limit) throw std::runtime_error("Reliable UDP queue full; message not queued");
    if (tx.peer_session && input.envelope.dst_session_id && input.envelope.dst_session_id != tx.peer_session)
        throw std::runtime_error("Destination session does not match reliable UDP peer");
    const auto lifetime = remaining_lifetime(input);
    if (lifetime && *lifetime == 0) throw std::runtime_error("Message expired before queueing");
    const auto timeout_ms = static_cast<std::uint64_t>(impl_->options.delivery_timeout.count());
    const auto duration = std::chrono::milliseconds(lifetime ? std::min(timeout_ms, *lifetime) : timeout_ms);
    auto message = input;
    const auto stream_id = tx.stream_id.empty() ? make_id() : tx.stream_id;
    if (tx.next_seq == std::numeric_limits<std::uint64_t>::max()) throw std::runtime_error("Sequence exhausted");
    // Reserve the final token/session size before mutating sequence or queue state.
    message.transport = Transport{stream_id, std::string(32, '0'), tx.next_seq};
    auto sized = message;
    sized.envelope.dst_session_id = std::string(32, '0');
    (void)encode_json(sized);
    Pending item{std::move(message), {}, Clock::now() + duration, {}, false, lifetime && *lifetime <= timeout_ms};
    tx.pending.push_back(std::move(item));
    tx.stream_id = stream_id;
    ++tx.next_seq;
    impl_->pump();
}

std::optional<Message> ReliableUdp::receive(std::chrono::milliseconds timeout) {
    const auto deadline = Clock::now() + std::max(timeout, std::chrono::milliseconds(0));
    bool polled = false;
    while (true) {
        impl_->pump();
        if (!impl_->ready.empty()) {
            auto message = std::move(impl_->ready.front());
            impl_->ready.pop_front();
            for (auto& [id, peer] : impl_->peers) {
                if (impl_->drain(peer) && !peer.receiver.session.empty())
                    impl_->send_control(id, peer.receiver.session,
                        TransportAck{peer.receiver.stream_id, peer.receiver.token, peer.receiver.next_seq - 1});
            }
            return message;
        }
        const auto now = Clock::now();
        if (polled && now >= deadline) return std::nullopt;
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(std::max(deadline - now, Clock::duration::zero()));
        auto wait = std::min(remaining, impl_->options.retry_interval);
        for (const auto& [id, peer] : impl_->peers) {
            (void)id;
            for (const auto& item : peer.sender.pending) {
                const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(std::max(item.deadline - now, Clock::duration::zero()));
                wait = std::min(wait, left);
            }
        }
        auto datagram = impl_->socket.receive(wait);
        polled = true;
        if (datagram) impl_->process(*datagram);
    }
}

std::size_t ReliableUdp::pending_count() const {
    std::size_t count = 0;
    for (const auto& [id, peer] : impl_->peers) { (void)id; count += peer.sender.pending.size(); }
    return count;
}
std::vector<DeliveryFailure> ReliableUdp::take_failures() {
    auto result = std::move(impl_->failures);
    impl_->failures.clear();
    return result;
}
DeliveryReport ReliableUdp::take_report() {
    DeliveryReport report{std::move(impl_->delivered), std::move(impl_->failures)};
    impl_->delivered.clear();
    impl_->failures.clear();
    return report;
}

}  // namespace c2
