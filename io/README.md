# 通信层

`api/io.hpp` 提供中控和设备使用的可靠 UDP 接口、JSON 编解码和 ID 生成；`src/` 是实现。`send()` 将消息放入有界发送队列，传输层负责握手、重传、去重和按序交付；传输确认只表示消息进入对端进程，不代表设备受理任务。超时、队列上限和会话重启后的处理见[接口协议](../docs/01-接口协议.md)。当前 UDP 地址固定为 `127.0.0.1`。

无设备时可运行 `scripts/sim_car.py`，用另一个 UDP 进程测试；消息格式和端口见[接口协议](../docs/01-接口协议.md)。

## C++ 接口

本仓库的 C++ 模块直接 `#include "io/api/io.hpp"` 并链接 `c2_io`，无需复制通信源码。`json.cpp` 提供 `encode_json()`、`decode_json()`；`udp.cpp` 实现底层 UDP `send()`、`receive()`；`reliable_udp.cpp` 管理握手、序号、重传、去重和顺序恢复；中控可通过 `Io::send()`、`Io::receive()` 调用，设备端使用 `ReliableUdp`。

## 调度调用示例

下面示例发送一个 GUIDE，并等待一条消息。先在另一个终端运行 `python scripts/sim_car.py`；实际调度需要持续接收并关联消息，不能假设第一条一定是本任务的 ACK。完整的单次 GUIDE 处理可参考 `app/main.cpp`。

```cpp
#include <chrono>
#include <iostream>
#include <variant>
#include "io/api/io.hpp"

int main() {
    c2::Io io;  // 默认绑定中控端口 19000
    const auto session_id = io.session_id();
    const auto task_id = c2::make_id();
    const auto msg_id = c2::make_id();
    c2::Envelope envelope{c2::protocol_version, msg_id, session_id, std::nullopt,
                          c2::center_id, c2::car_id, task_id, c2::monotonic_time_ms()};
    c2::Task task{task_id, "GUIDE",
                  {{"channel", c2::JsonValue{std::string("A")}},
                   {"target", c2::JsonValue{std::string("A_exit")}},
                   {"speed_mps", c2::JsonValue{0.5}}},
                  c2::unix_time_ms() + 10000, 0, 10000};
    io.send(c2::Message{envelope, task});

    auto message = io.receive(std::chrono::milliseconds(2000));
    if (!message) {
        std::cout << "No reply yet; task state is unknown\n";
    } else if (const auto* ack = std::get_if<c2::Ack>(&message->body);
               ack && message->envelope.src_id == c2::car_id &&
               message->envelope.dst_session_id == session_id &&
               ack->task_id == task_id && ack->ack_for_msg_id == msg_id) {
        std::cout << "Accepted: " << ack->accepted << '\n';
    }
}
```

调度程序的 CMake 目标链接 `c2_io` 即可使用该接口。`Io::send()` 和 `Io::receive()` 失败时会抛出 `std::runtime_error`；`receive()` 超时返回空值，不能据此判断设备没有执行。`Io` 只供单线程使用，同一中控端口应由一个 `Io` 实例持有，并持续调用 `receive()` 驱动重传和收包。调度还需继续接收 RESULT 并发送 RECEIPT，示例为突出基本调用省略了这一步。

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
