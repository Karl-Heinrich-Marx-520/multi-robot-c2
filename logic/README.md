# 调度层 · 子延

通过 `io/api/io.hpp` 和 `proto/messages.hpp` 实现派单与状态机。当前 `c2_logic` 是空接口目标；可通过 `scripts/sim_car.py` 启动使用公共可靠 UDP 通道的 C++ 模拟小车，联调 `c2_center --guide`。
