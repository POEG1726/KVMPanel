# KVMPanel 软件交接

最近五项有实际进展的软件工作，最新一项在顶部。全项目状态见 [软件进度](docs/software-progress.md)。

## UART0 4 Mbaud 与 SoC 时钟

核对日期 2026-11-25。

- 已构建 SD/FEL U-Boot、115200 恢复配置和四份 Linux DTB，检查了 64 MHz APB1 和 UART 除数。待实板测量 UART、USB、SD 和共享 PLL 外设。 [时钟树与测点](docs/linux-6.18.md#t113-i-时钟与-uart0)

## Windows AUX 串口升级

核对日期 2026-11-25。

- **进展**。托盘设置接入 CH343K COM 和 4 Mbaud 协议，支持应用和系统包。MSVC x64 构建、伪串口 CRC 重传和异常断线通过。实板待验，接手从 [上位机说明](software/app/pc-telemetry/README.md) 开始。

## Debian SSH

核对日期 2026-11-25。

- **镜像验证**。Debian ARM 镜像加入 OpenSSH 客户端，沿用受设备设置控制的 Dropbear 服务。QEMU 中使用首次设置的 root 密码从宿主登录，再用来宾客户端通过密钥连接回环地址。实板网口登录待测。 [镜像与登录](software/os/debian/README.md#ssh-登录)

## T113-i CPU DVFS

核对日期 2026-11-24。

- **代码**。独立 DTB 接入 Tina 六档 OPP、SID 分档和 PE16 的 PWM7。200 kHz 波形先配置再接管引脚，启动目标 1.05 V，等待 8 ms。默认 governor 为 `userspace`，验证后可切 `schedutil`。
- **构建与离线验证**。ARM zImage、模块和四份 DTB 已生成。相关 DT 绑定、四个驱动对象的 `W=1` 检查、81 个分档用例和三份常规 DTB 的禁用状态已核对。产物在 WSL 的 `~/work/KVMPanel/build/linux-kvmpanel-dvfs/`。
- **实板待测**。先测 PE16 接管前的冷启动电压，再核对 SID 分档、波形、换档和各档负载。 [构建与测量入口](docs/linux-6.18.md#cpu-dvfs)

## USB 上位机与 Dashboard

核对日期 2026-11-24。

- **USB 配置**。Windows 托盘增加原生 USB 配置窗口，复用厂商 HID 双向分片。板端账号和 USB 端点预算沿用现有校验。管理与遥测可分别开关，应用设置收到末片 ACK 后才重新枚举。 [USB 协议](software/app/api/host-agent.md#Windows-上位机-usb-配置)
- **构建与模拟**。Windows x64、ARM 静态 kvmd 和网页已构建。Rust 113 项、Mock 82 项、网页 182 项及 Windows 伪 HID 分片、重复片、超时取消用例通过。
- **Dashboard**。Home、AI、Apps、Media、Settings 横向滑动，FUNC 可切换到设置和返回。原生和 ARM 静态构建通过。同一无屏夹具在原生和 ARM QEMU 覆盖触摸横滑、四方向、离线主页、USB 设置、配额、应用排行及媒体。Rust 114 项和 Mock 82 项通过。 [Dashboard](software/app/dashboard/README.md)
- **Windows 卡片**。Codex App Server 与 Claude Code status line、应用 CPU/内存/I/O/GPU 和 Windows 媒体均接入。Windows x64 全量构建与主机通道自测通过。离线验证配额解析、真零和缺值、同应用进程归组、封面压缩及控制去重。 [Windows 接入](software/app/pc-telemetry/README.md#usb-dashboard-卡片)
- **剩余**。实板测试管理登录、USB 重新枚举、触摸、真实账号和播放器。OCR 等 T113 性能验证后确定实现。 [进度](docs/software-progress.md)
