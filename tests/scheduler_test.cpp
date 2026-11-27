#include <chrono>
#include <stdexcept>
#include <string>
#include <variant>

#include "logic/scheduler.hpp"

namespace {
using namespace std::chrono_literals;

void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

c2::Message response(const c2::Message& task, const std::string& session,
                     c2::MessageBody body) {
    return {{1, c2::make_id(), session, task.envelope.session_id,
             task.envelope.dst_id, c2::center_id, task.envelope.trace_id, 1}, std::move(body)};
}

void run() {
    const auto center_session = c2::make_id();
    const auto dog_session = c2::make_id();
    const auto trace = c2::make_id();
    c2::Scheduler scheduler(center_session);
    const c2::Message event{{1, c2::make_id(), dog_session, std::nullopt,
                             c2::dog_id, c2::center_id, trace, 1},
                            c2::Event{"A_BLOCKED", 1, {{"channel", c2::JsonValue{std::string("A")}}}}};
    const auto start = c2::Scheduler::Clock::time_point{};
    const auto first = scheduler.receive(event, 100000, start);
    check(first.outgoing.size() == 3, "one event should produce receipt and two tasks");
    check(std::holds_alternative<c2::Receipt>(first.outgoing[0].body), "missing event receipt");
    const auto& observe = first.outgoing[1];
    const auto& guide = first.outgoing[2];
    const auto& observe_task = std::get<c2::Task>(observe.body);
    const auto& guide_task = std::get<c2::Task>(guide.body);
    check(observe.envelope.dst_id == c2::uav_id && observe_task.action == "OBSERVE", "wrong observe target");
    check(guide.envelope.dst_id == c2::car_id && guide_task.action == "GUIDE", "wrong guide target");
    check(observe_task.task_id != guide_task.task_id && observe.envelope.trace_id == trace &&
          guide.envelope.trace_id == trace, "task identity mismatch");
    check(scheduler.receive(event, 100001, start + 1ms).outgoing.size() == 1,
          "duplicate event must only get a receipt");

    scheduler.mark_send_attempt(guide);
    const auto retry = scheduler.tick(100200, start + 200ms);
    check(retry.outgoing.size() == 2, "pending tasks should retry");
    for (const auto& message : retry.outgoing) {
        if (message.envelope.dst_id == c2::car_id)
            check(message.envelope.msg_id == guide.envelope.msg_id &&
                  std::get<c2::Task>(message.body).task_id == guide_task.task_id,
                  "retry changed task identity");
    }

    const auto car_session = c2::make_id();
    const auto early_result = response(guide, car_session,
        c2::Result{guide_task.task_id, c2::ResultStatus::success, {}});
    const auto done = scheduler.receive(early_result, 100300, start + 300ms);
    check(done.outgoing.size() == 1 && std::holds_alternative<c2::Receipt>(done.outgoing[0].body),
          "RESULT before ACK needs receipt");
    check(scheduler.tasks().at(guide_task.task_id).state == c2::TaskState::success,
          "RESULT before ACK did not finish task");
    check(scheduler.receive(early_result, 100301, start + 301ms).outgoing.size() == 1,
          "duplicate RESULT needs receipt");
    scheduler.receive(response(guide, car_session,
        c2::Ack{guide.envelope.msg_id, guide_task.task_id, true, std::nullopt}),
        100400, start + 400ms);
    check(scheduler.tasks().at(guide_task.task_id).state == c2::TaskState::success,
          "late ACK reverted terminal state");

    const auto uav_session = c2::make_id();
    scheduler.receive(response(observe, uav_session,
        c2::Ack{observe.envelope.msg_id, observe_task.task_id, false, "BUSY"}),
        100400, start + 400ms);
    check(scheduler.tasks().at(observe_task.task_id).state == c2::TaskState::rejected,
          "rejected ACK not recorded independently");

    const auto next_trace = c2::make_id();
    auto second_event = event;
    second_event.envelope.msg_id = c2::make_id();
    second_event.envelope.trace_id = next_trace;
    const auto second = scheduler.receive(second_event, 200000, start + 1s);
    const auto unsent_id = std::get<c2::Task>(second.outgoing[1].body).task_id;
    const auto unknown_id = std::get<c2::Task>(second.outgoing[2].body).task_id;
    scheduler.mark_send_attempt(second.outgoing[2]);
    scheduler.tick(210000, start + 11s);
    check(scheduler.tasks().at(unsent_id).state == c2::TaskState::expired_unsent,
          "unsent deadline should be expired unsent");
    check(scheduler.tasks().at(unknown_id).state == c2::TaskState::delivery_unknown,
          "attempted deadline should be delivery unknown");

    const auto third_trace = c2::make_id();
    auto third_event = event;
    third_event.envelope.msg_id = c2::make_id();
    third_event.envelope.trace_id = third_trace;
    const auto third = scheduler.receive(third_event, 300000, start + 20s);
    const auto& long_task = third.outgoing[1];
    const auto& long_id = std::get<c2::Task>(long_task.body).task_id;
    const auto third_uav_session = c2::make_id();
    scheduler.receive(response(long_task, third_uav_session,
        c2::Ack{long_task.envelope.msg_id, long_id, true, std::nullopt}),
        300100, start + 20100ms);
    scheduler.tick(390000, start + 116s);
    check(scheduler.tasks().at(long_id).state == c2::TaskState::result_unknown,
          "accepted task without result should become result unknown");
    scheduler.receive(response(long_task, third_uav_session,
        c2::Result{long_id, c2::ResultStatus::failed, {}}),
        400000, start + 120s);
    check(scheduler.tasks().at(long_id).state == c2::TaskState::failed,
          "late result should resolve result unknown");
}
}  // namespace

int main() {
    run();
}
