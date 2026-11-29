# 通信层

`api/io.hpp` 提供中控和设备使用的可靠 UDP 接口、JSON 编解码和 ID 生成；`src/` 是实现。`send()` 将消息放入有界发送队列，传输层负责握手、重传、去重和按序交付；传输确认只表示消息进入对端进程，不代表设备受理任务。超时、队列上限和会话重启后的处理见[接口协议](../docs/01-接口协议.md)。当前 UDP 地址固定为 `127.0.0.1`。

无设备时可运行 `scripts/sim_car.py`，用另一个 UDP 进程测试；消息格式和端口见[接口协议](../docs/01-接口协议.md)。

## C++ 接口

本仓库的 C++ 模块直接 `#include "io/api/io.hpp"` 并链接 `c2_io`，无需复制通信源码。`json.cpp` 提供 `encode_json()`、`decode_json()`；`udp.cpp` 实现底层 UDP `send()`、`receive()`；`reliable_udp.cpp` 管理握手、序号、重传、去重和顺序恢复；中控可通过 `Io::send()`、`Io::receive()` 调用，设备端使用 `ReliableUdp`。

## 调度调用示例

调度侧创建一条 `Message` 后，把目标设备 ID 写入 `Envelope.dst_id`：`c2::car_id`、`c2::uav_id` 或 `c2::dog_id`。`Io` 根据该 ID 选择已配置端口；端口默认是 19001、19002、19003，也可通过构造 `Io` 时传入 `Ports` 修改。下面示例走完一次 GUIDE：发送 TASK，持续接收并匹配 ACK/RESULT，收到 RESULT 后发送 RECEIPT。

```cpp
#include <chrono>
#include <iostream>
#include <variant>
#include "io/api/io.hpp"

int main() {
    c2::Io io;  // 中控绑定 19000；目标由 Envelope.dst_id 选择
    const auto center_session = io.session_id();
    const auto task_id = c2::make_id();
    const auto task_msg_id = c2::make_id();
    const auto trace_id = task_id;  // 主动创建、没有上游 EVENT 的任务
    c2::Envelope envelope{c2::protocol_version, task_msg_id, center_session, std::nullopt,
                          c2::center_id, c2::car_id, trace_id, c2::monotonic_time_ms()};
    c2::Task task{task_id, "GUIDE",
                  {{"channel", c2::JsonValue{std::string("A")}},
                   {"target", c2::JsonValue{std::string("A_exit")}},
                   {"speed_mps", c2::JsonValue{0.5}}},
                  c2::unix_time_ms() + 10000, 0, 10000};
    io.send(c2::Message{envelope, task});

    bool accepted = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    while (std::chrono::steady_clock::now() < deadline) {
        auto message = io.receive(std::chrono::milliseconds(200));
        for (const auto& failure : io.take_report().failures) {
            // attempted=true means the device may have received or executed the message.
            std::cerr << "Unconfirmed " << failure.msg_id << '\n';
        }
        if (!message || message->envelope.src_id != c2::car_id ||
            message->envelope.dst_session_id != center_session ||
            message->envelope.trace_id != trace_id) continue;

        if (const auto* ack = std::get_if<c2::Ack>(&message->body)) {
            if (ack->task_id != task_id || ack->ack_for_msg_id != task_msg_id) continue;
            if (!ack->accepted) {
                std::cerr << "Task rejected: " << ack->reject_reason.value_or("unknown") << '\n';
                return 2;
            }
            accepted = true;
        } else if (const auto* result = std::get_if<c2::Result>(&message->body)) {
            if (result->task_id != task_id) continue;
            c2::Envelope receipt{c2::protocol_version, c2::make_id(), center_session,
                message->envelope.session_id, c2::center_id, c2::car_id,
                trace_id, c2::monotonic_time_ms()};
            io.send(c2::Message{receipt, c2::Receipt{message->envelope.msg_id}});
            const auto flush_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (io.pending_count() && std::chrono::steady_clock::now() < flush_deadline)
                io.receive(std::chrono::milliseconds(100));
            // Record result->status in the scheduler's task state here.
            return accepted ? 0 : 3;  // RESULT can arrive before ACK.
        }
    }
    // Timeout means the outcome is unknown; do not blindly create a replacement task.
    return 4;
}
```

调度程序的 CMake 目标链接 `c2_io` 即可使用该接口；仓库内可参考 `logic/CMakeLists.txt` 的链接方式。`Io::send()` 表示消息进入发送队列，不代表设备收到或接受。调度循环持续调用 `Io::receive()`，通信层便会处理握手、重传、去重和顺序恢复；返回 `nullopt` 只表示本次等待超时。ACK 表示是否受理，RESULT 表示任务终态，RECEIPT 确认中控已收到 RESULT。`take_report()` 报告传输交付或失败，不能代替 ACK/RESULT 的业务状态；发送失败且 `attempted=true` 时结果可能未知。`Io` 单线程使用，同一中控端口由一个 `Io` 实例持有。完整联调入口见 `app/main.cpp`。

## 机器人侧同学复用

机器人程序不需要复制通信源码，直接包含声明并链接 `c2_io`。设备侧使用 `ReliableUdp`，不需要自己拼传输控制包：

```cpp
#include "io/api/io.hpp"   // Message、ReliableUdp、make_id() 等
```

例如小车绑定自己的端口并配置中控端口：

```cpp
c2::ReliableUdp io(c2::car_id, 19001, {{c2::center_id, 19000}});
while (true) {
    auto message = io.receive(std::chrono::milliseconds(50));
    if (!message) continue;
    if (const auto* task = std::get_if<c2::Task>(&message->body)) {
        c2::Envelope reply{c2::protocol_version, c2::make_id(), io.session_id(),
                           message->envelope.session_id, c2::car_id, c2::center_id,
                           message->envelope.trace_id, c2::monotonic_time_ms()};
        io.send(c2::Message{reply, c2::Ack{message->envelope.msg_id,
                                           task->task_id, true, std::nullopt}});
    }
}
```

设备把 `receive()` 返回的业务消息交给自己的任务逻辑，再用 `send()` 发送 ACK、RESULT 或 EVENT。通信层自动填写传输序号和目标会话；业务层仍须按 `task_id` 防止同一任务重复执行，并定期读取 `take_report()` 处理投递结果。`ReliableUdp` 只供单线程使用；设备执行耗时任务时须继续调用 `receive()`。`io.cpp` 中面向中控固定设备集合的 `Io` 不需要由机器人直接调用。
