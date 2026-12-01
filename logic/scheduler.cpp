#include "logic/scheduler.hpp"

#include <stdexcept>
#include <variant>

namespace c2 {
namespace {
using namespace std::chrono_literals;

constexpr auto retry_interval = 200ms;
constexpr auto result_grace = 5s;
constexpr std::uint64_t delivery_window_ms = 10000;

bool terminal(TaskState state) {
    return state == TaskState::rejected || state == TaskState::success ||
           state == TaskState::failed || state == TaskState::aborted ||
           state == TaskState::expired_unsent;
}

TaskState result_state(ResultStatus status) {
    switch (status) {
        case ResultStatus::success: return TaskState::success;
        case ResultStatus::failed: return TaskState::failed;
        case ResultStatus::aborted: return TaskState::aborted;
    }
    throw std::runtime_error("Unknown result status");
}

std::string task_id_of(const Message& message) {
    if (const auto* task = std::get_if<Task>(&message.body)) return task->task_id;
    return {};
}

bool same_result(const TaskRecord& record, const Result& result) {
    const auto& envelope = record.request.envelope;
    return encode_json({envelope, *record.result}) == encode_json({envelope, result});
}
}  // namespace

Scheduler::Scheduler(std::string session_id) : session_id_(std::move(session_id)) {
    if (session_id_.empty()) throw std::invalid_argument("Scheduler needs a session ID");
}

Message Scheduler::make_reply(const Message& incoming, MessageBody body) const {
    const auto& source = incoming.envelope;
    Envelope envelope{protocol_version, make_id(), session_id_, source.session_id,
                      center_id, source.src_id, source.trace_id, monotonic_time_ms()};
    return {std::move(envelope), std::move(body)};
}

Message Scheduler::make_task(const std::string& destination, const std::string& trace_id,
                             const std::string& action, JsonObject params,
                             std::uint64_t unix_ms, std::uint32_t execution_timeout_ms) const {
    const auto task_id = make_id();
    Envelope envelope{protocol_version, make_id(), session_id_, std::nullopt,
                      center_id, destination, trace_id, monotonic_time_ms()};
    Task task{task_id, action, std::move(params), unix_ms + delivery_window_ms,
              0, execution_timeout_ms};
    return {std::move(envelope), std::move(task)};
}

SchedulerOutput Scheduler::receive(const Message& message, std::uint64_t unix_ms,
                                    Clock::time_point now) {
    SchedulerOutput output;
    const auto& envelope = message.envelope;
    if (envelope.dst_id != center_id ||
        (envelope.dst_session_id && envelope.dst_session_id != session_id_)) return output;

    if (const auto* event = std::get_if<Event>(&message.body)) {
        if (envelope.src_id != dog_id || !envelope.trace_id) return output;
        output.outgoing.push_back(make_reply(message, Receipt{envelope.msg_id}));
        if (event->event_code != "A_BLOCKED") return output;
        const auto channel = event->payload.find("channel");
        if (channel == event->payload.end() ||
            std::get_if<std::string>(&channel->second.value) == nullptr ||
            std::get<std::string>(channel->second.value) != "A") {
            output.notices.push_back("Ignored A_BLOCKED with missing or mismatched channel");
            return output;
        }
        if (!seen_events_.emplace(envelope.src_id, *envelope.trace_id).second) return output;

        auto observe = make_task(uav_id, *envelope.trace_id, "OBSERVE",
            {{"area", JsonValue{std::string("A")}}, {"alt_m", JsonValue{std::uint64_t{15}}},
             {"loiter_s", JsonValue{std::uint64_t{60}}}}, unix_ms, 90000);
        auto guide = make_task(car_id, *envelope.trace_id, "GUIDE",
            {{"channel", JsonValue{std::string("A")}}, {"target", JsonValue{std::string("A_exit")}},
             {"speed_mps", JsonValue{0.5}}}, unix_ms, 10000);
        std::vector<Message> new_tasks;
        new_tasks.push_back(std::move(observe));
        new_tasks.push_back(std::move(guide));
        for (auto& task : new_tasks) {
            const auto id = task_id_of(task);
            next_send_[id] = now + retry_interval;
            tasks_.emplace(id, TaskRecord{task, TaskState::pending, false, false, false,
                                          std::nullopt, std::nullopt, std::nullopt});
            output.notices.push_back("Created " + std::get<Task>(task.body).action + " task_id=" + id);
            output.outgoing.push_back(std::move(task));
        }
        return output;
    }

    if (const auto* ack = std::get_if<Ack>(&message.body)) {
        auto entry = tasks_.find(ack->task_id);
        if (entry == tasks_.end()) return output;
        auto& record = entry->second;
        const auto& request = record.request.envelope;
        if (envelope.src_id != request.dst_id || envelope.trace_id != request.trace_id ||
            envelope.dst_session_id != session_id_ || ack->ack_for_msg_id != request.msg_id ||
            (record.device_session && record.device_session != envelope.session_id)) return output;
        if (terminal(record.state) || record.state == TaskState::result_unknown) return output;
        if (record.state == TaskState::accepted) {
            if (!ack->accepted) output.notices.push_back("Conflicting ACK task_id=" + ack->task_id);
            return output;
        }
        record.device_session = envelope.session_id;
        record.reject_reason = ack->reject_reason;
        record.state = ack->accepted ? TaskState::accepted : TaskState::rejected;
        if (ack->accepted) {
            const auto& task = std::get<Task>(record.request.body);
            result_deadline_[ack->task_id] = now +
                std::chrono::milliseconds(task.execution_timeout_ms) + result_grace;
        }
        output.notices.push_back("Task " + ack->task_id + " " + task_state_name(record.state) +
                                 (ack->reject_reason ? " reason=" + *ack->reject_reason : ""));
        return output;
    }

    if (const auto* result = std::get_if<Result>(&message.body)) {
        auto entry = tasks_.find(result->task_id);
        if (entry == tasks_.end()) return output;
        auto& record = entry->second;
        const auto& request = record.request.envelope;
        if (envelope.src_id != request.dst_id || envelope.trace_id != request.trace_id ||
            envelope.dst_session_id != session_id_ ||
            (record.device_session && record.device_session != envelope.session_id)) return output;
        output.outgoing.push_back(make_reply(message, Receipt{envelope.msg_id}));
        if (record.result) {
            if (!same_result(record, *result))
                output.notices.push_back("Conflicting RESULT task_id=" + result->task_id);
            return output;
        }
        if (record.state == TaskState::rejected || record.state == TaskState::expired_unsent) {
            output.notices.push_back("Unexpected RESULT task_id=" + result->task_id);
            return output;
        }
        record.device_session = envelope.session_id;
        record.result = *result;
        record.state = result_state(result->status);
        output.notices.push_back("Task " + result->task_id + " " + task_state_name(record.state));
    }
    return output;
}

SchedulerOutput Scheduler::tick(std::uint64_t unix_ms, Clock::time_point now) {
    SchedulerOutput output;
    for (auto& [id, record] : tasks_) {
        if (record.state == TaskState::pending) {
            const auto& task = std::get<Task>(record.request.body);
            if (unix_ms >= task.expire_at_unix_ms) {
                // A queued message may still be in flight. Wait for Io's transport report.
                if (record.queued) continue;
                record.state = record.transport_attempted || record.transport_delivered ?
                    TaskState::delivery_unknown : TaskState::expired_unsent;
                output.notices.push_back("Task " + id + " " + task_state_name(record.state));
            } else if (!record.queued && !record.transport_delivered && now >= next_send_.at(id)) {
                output.outgoing.push_back(record.request);  // Retry queueing, not transport delivery.
                next_send_[id] = now + retry_interval;
            }
        } else if (record.state == TaskState::accepted && now >= result_deadline_.at(id)) {
            record.state = TaskState::result_unknown;
            output.notices.push_back("Task " + id + " " + task_state_name(record.state));
        }
    }
    return output;
}

SchedulerOutput Scheduler::delivery_report(const DeliveryReport& report, std::uint64_t unix_ms,
                                           Clock::time_point now) {
    SchedulerOutput output;
    for (const auto& msg_id : report.delivered_msg_ids) {
        for (auto& [id, record] : tasks_) {
            (void)id;
            if (record.request.envelope.msg_id != msg_id) continue;
            record.queued = false;
            record.transport_attempted = true;
            record.transport_delivered = true;
            break;
        }
    }
    for (const auto& failure : report.failures) {
        for (auto& [id, record] : tasks_) {
            if (record.request.envelope.msg_id != failure.msg_id ||
                record.request.envelope.dst_id != failure.dst_id) continue;
            record.queued = false;
            record.transport_attempted |= failure.attempted;
            if (record.state != TaskState::pending) break;
            if (record.transport_attempted) {
                record.state = TaskState::delivery_unknown;
                output.notices.push_back("Task " + id + " " + task_state_name(record.state));
            } else if (unix_ms >= std::get<Task>(record.request.body).expire_at_unix_ms) {
                record.state = TaskState::expired_unsent;
                output.notices.push_back("Task " + id + " " + task_state_name(record.state));
            } else {
                next_send_[id] = now + retry_interval;
            }
            break;
        }
    }
    return output;
}

void Scheduler::mark_queued(const Message& message) {
    const auto id = task_id_of(message);
    if (auto entry = tasks_.find(id); entry != tasks_.end() &&
        entry->second.request.envelope.msg_id == message.envelope.msg_id &&
        entry->second.state == TaskState::pending) entry->second.queued = true;
}

const char* task_state_name(TaskState state) {
    switch (state) {
        case TaskState::pending: return "PENDING";
        case TaskState::accepted: return "ACCEPTED";
        case TaskState::rejected: return "REJECTED";
        case TaskState::success: return "SUCCESS";
        case TaskState::failed: return "FAILED";
        case TaskState::aborted: return "ABORTED";
        case TaskState::expired_unsent: return "EXPIRED_UNSENT";
        case TaskState::delivery_unknown: return "DELIVERY_UNKNOWN";
        case TaskState::result_unknown: return "RESULT_UNKNOWN";
    }
    return "UNKNOWN";
}
}  // namespace c2
