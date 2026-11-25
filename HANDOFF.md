# KVMPanel 软件交接

最近五项有实际进展的软件工作，最新一项在顶部。全项目状态见 [软件进度](docs/software-progress.md)。

## 更新页与上位机结果

核对日期 2026-11-25。

- **已验证**。GitHub 和自定义源、可切换的定时检查、离线参考 SHA-256、系统包待重启和 STC 版本结果已接入。网页 186 项、Mock 83 项、Windows 构建及两项上位机自测通过。仓库发布清单待实际发布；CH343K 仍需实板联调。 [更新源与发布清单](software/app/api/README.md#在线更新源)

## 板端更新与 SD 双槽

核对日期 2026-11-25。

- Debian 通过 AUX UART0 和网络安装应用或系统包。两个系统槽各 1.5 GiB，第三分区启动时扩容。每次更新通过自检后读 UART2 对照 STC 版本号；系统包按需附带 MCU 固件。
- ARM QEMU 通过网络写入、读回及试启动确认和失败回退状态测试；串口通过坏块重传、会话恢复和 ARM 应用试运行。QEMU 直接引导内核，实板仍需测 SD/U-Boot/看门狗、4 Mbaud 及物理 STC。 [镜像与更新](software/os/debian/README.md#升级包与回滚) · [串口](software/os/debian/serial-update.md)

## UART0 4 Mbaud 与 SoC 时钟

核对日期 2026-11-25。

- 已构建 SD/FEL U-Boot、115200 恢复配置和四份 Linux DTB，检查了 64 MHz APB1 和 UART 除数。待实板测量 UART、USB、SD 和共享 PLL 外设。 [时钟树与测点](docs/linux-6.18.md#t113-i-时钟与-uart0)

## Windows AUX 串口升级

核对日期 2026-11-25。

- **进展**。托盘设置接入 CH343K COM 和 4 Mbaud 协议，支持应用和系统包。MSVC x64 构建、伪串口 CRC 重传和异常断线通过。实板待验，接手从 [上位机说明](software/app/pc-telemetry/README.md) 开始。

## Debian SSH

核对日期 2026-11-25。

- **镜像验证**。Debian ARM 镜像加入 OpenSSH 客户端，沿用受设备设置控制的 Dropbear 服务。QEMU 中使用首次设置的 root 密码从宿主登录，再用来宾客户端通过密钥连接回环地址。实板网口登录待测。 [镜像与登录](software/os/debian/README.md#ssh-登录)
