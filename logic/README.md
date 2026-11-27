# 调度层 · 子延

`Scheduler` 接收已解码消息，生成待发送消息并记录任务状态；`app/` 通过 `io/api/io.hpp` 收发。运行 `c2_center --run` 后，机器狗 `dog_01` 上报 `A_BLOCKED` 且 `payload.channel` 为 `A` 时，会收到 RECEIPT；调度同时给无人机发送 OBSERVE、给四驱车发送 GUIDE。重复事件只重新回复 RECEIPT，不重复派单。其他事件当前只确认收讫。

每项任务独立记录 ACK 和 RESULT。通信层负责 200 ms 传输重试；调度只在尚未尝试传输且仍在投递截止前时重试入队。已尝试发送但未获业务回执标记 `DELIVERY_UNKNOWN`；从未尝试发送且已过期标记 `EXPIRED_UNSENT`。已受理但超过执行时限及 5 s 宽限仍未收到结果标记 `RESULT_UNKNOWN`。迟到 RESULT 仍可更新未知状态。此实现只保存进程内状态，不提供重启恢复、取消或 LINK 查询。

OBSERVE 与 GUIDE 参数目前采用接口协议中的 A 通道示例值。业务字段尚未在 `docs/03-业务消息约定.md` 中确认；接入设备前须与设备负责人确定映射和安全边界。`sim_dog` 和 `sim_uav` 仍是脚手架，可运行 `tests/udp_scheduler_test.py` 用独立 UDP 对端验证完整派单链路。
