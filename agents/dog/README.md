# 机器狗通信示例

所有启动入口、狗端代码及跨机转发均在本目录。中控复用仓库 `app/`、`logic/`、`io/`、`proto/`，从当前检出的源码构建，不读取远端分支或仓库外部署文件。需要完整克隆仓库，CMake >=3.21、C++17 编译器和 Python 3。

## 本机模拟（不需要连接狗）

在仓库根目录，终端一：

```bash
./agents/dog/go2_c2_udp_demo/start_center.sh
```

终端二：

```bash
./agents/dog/dog_go2_c2_udp_demo/dog_send.sh event A 0.8 1
```

狗端应输出匹配的 TRANSPORT_ACK 和 RECEIPT，中控创建 OBSERVE/GUIDE。只有 A_BLOCKED 且 channel=A 自动派单；B/C 只确认收讫。没有模拟车和无人机在线时，不会完成两项任务。Ctrl-C 停止中控。

## 两台机器通信

两端都克隆完整仓库并进入根目录。各自复制 `agents/dog/network/network.example.json` 为 `agents/dog/network/network.json`，将 center_ip 和 dog_ip 改成实际网卡地址；两端配置必须一致。默认端口 19000/19003；修改端口时也须向中控和狗端传入对应 --center-port/--dog-port 参数。

电脑终端一启动转发：

```bash
./agents/dog/go2_c2_udp_demo/start_center_bridge.sh
```

电脑终端二启动上面的中控命令。Jetson 上运行：

```bash
./agents/dog/dog_go2_c2_udp_demo/dog_send.sh --network agents/dog/network/network.json event A 0.8 1
```

狗端脚本自动启动并清理狗端转发；电脑转发用 Ctrl-C 停止。同一机器不要同时启动本机模拟狗和中控侧转发，它们占用相同回环端口。转发保持 UDP v2 数据原样，解决公共传输层固定回环地址的限制。

这只是人工事件通信示例，不调用运动 SDK。跨机真实设备运行须另行验证。
