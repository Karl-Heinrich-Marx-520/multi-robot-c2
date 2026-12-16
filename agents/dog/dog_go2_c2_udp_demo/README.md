# 狗端入口

`./dog_send.sh event A 0.8 1` 人工上报一次堵塞事件并等待 RECEIPT。
跨机使用 `./dog_send.sh --network 配置路径 event A 0.8 1`。
复用仓库公共 C++ 消息和可靠 UDP v2；需要完整仓库。
完整操作见 [上级说明](../README.md)。
