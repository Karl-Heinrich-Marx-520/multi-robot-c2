# 通信验证（2026-12-16）

- 从 origin/main 4a3efc8 整合；所有入口位于 agents/dog，不依赖 deployments 或远端分支构建缓存。
- 本机真实 c2_center --run + C++ 狗端：EVENT A_BLOCKED、匹配 TRANSPORT_ACK/RECEIPT 成功，中控创建 OBSERVE 和 GUIDE。
- Python 转发使用独立回环地址和测试端口验证双向字节透传成功。
- 仓库 CTest 7/7 通过，包括可靠 UDP 故障和调度集成测试。
- 未连接 Jetson；真实跨机和硬件执行未验证。两个完整桥不能在同一网络空间启动（回环端口冲突）。
