#pragma once

#include <chrono>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "io/api/io.hpp"

namespace c2 {

enum class TaskState {
    pending, accepted, rejected, success, failed, aborted,
    expired_unsent, delivery_unknown, result_unknown
};

struct TaskRecord {
    Message request;
    TaskState state{TaskState::pending};
    bool queued{};
    bool transport_attempted{};
    bool transport_delivered{};
    std::optional<std::string> device_session;
    std::optional<std::string> reject_reason;
    std::optional<Result> result;
};

struct SchedulerOutput {
    std::vector<Message> outgoing;
    std::vector<std::string> notices;
};

class Scheduler {
public:
    using Clock = std::chrono::steady_clock;

    explicit Scheduler(std::string session_id);
    SchedulerOutput receive(const Message& message, std::uint64_t unix_ms, Clock::time_point now);
    SchedulerOutput delivery_report(const DeliveryReport& report, std::uint64_t unix_ms,
                                    Clock::time_point now);
    SchedulerOutput tick(std::uint64_t unix_ms, Clock::time_point now);
    void mark_queued(const Message& message);
    const std::map<std::string, TaskRecord>& tasks() const { return tasks_; }

private:
    Message make_reply(const Message& incoming, MessageBody body) const;
    Message make_task(const std::string& destination, const std::string& trace_id,
                      const std::string& action, JsonObject params,
                      std::uint64_t unix_ms, std::uint32_t execution_timeout_ms) const;

    std::string session_id_;
    std::set<std::pair<std::string, std::string>> seen_events_;
    std::map<std::string, TaskRecord> tasks_;
    std::map<std::string, Clock::time_point> next_send_;
    std::map<std::string, Clock::time_point> result_deadline_;
};

const char* task_state_name(TaskState state);

}  // namespace c2
