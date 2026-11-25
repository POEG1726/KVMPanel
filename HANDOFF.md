# KVMPanel 软件交接

最近五项有实际进展的软件工作，最新一项在顶部。全项目状态见 [软件进度](docs/software-progress.md)。

## Windows USB 高速更新

核对日期 2026-11-25。

- Windows 托盘与设置使用 Download/COMM；HID 登录后绑定同一物理位置的 WinUSB 维护设备，按实际管道大小确认高速。UI 显示安装与恢复结果。x64 严格构建和两项主机自测通过。实板 WinUSB 绑定与速率待测。 [上位机](software/app/pc-telemetry/README.md#downloadcomm-usb-升级)

## 标准外设时钟与 DDR3-1600

核对日期 2026-11-25。

- 默认 600/1200/800 MHz 外设 PLL、UART0 1.5 Mbaud；DDR3 CK 标称 800 MHz，恢复版为 792 MHz。普通 DTB 的 C906/HiFi4 为 1008/600 MHz，DVFS 测试 DTB 保留独立的 C906 800 MHz。核对了三种 SPL 构建、CCU、四份 DTB、整卡镜像和 QEMU 首次配置。实板待验证训练、时钟和串口收发。 [开发说明](docs/linux-6.18.md#t113-i-时钟与-uart0)

## 默认启用 USB 麦克风

核对日期 2026-11-25。

- 新配置的键鼠、虚拟盘及 UAC2 共用 5 IN / 1 OUT。已保存的开关和缺少旧字段的既有 USB 组合保持原状态。离线回归及 ARM QEMU 首次配置检查通过，需用实板确认 Windows 录音及吞吐。 [USB 音频](docs/linux-6.18.md#双麦克风与-usb-音频)

## 更新页与上位机结果

核对日期 2026-11-25。

- **已验证**。GitHub 和自定义源、可切换的定时检查、离线参考 SHA-256、系统包待重启和 STC 版本结果已接入。网页 186 项、Mock 83 项、Windows 构建及两项上位机自测通过。仓库发布清单待实际发布；CH343K 仍需实板联调。 [更新源与发布清单](software/app/api/README.md#在线更新源)

## 板端更新与 SD 双槽

核对日期 2026-11-25。

- Debian 通过 AUX UART0 和网络安装应用或系统包。两个系统槽各 1.5 GiB，第三分区启动时扩容。每次更新通过自检后读 UART2 对照 STC 版本号；系统包按需附带 MCU 固件。
- ARM QEMU 通过网络写入、读回及试启动确认和失败回退状态测试；串口通过坏块重传、会话恢复和 ARM 应用试运行。QEMU 直接引导内核，实板仍需测 SD/U-Boot/看门狗、现行 1.5 Mbaud 及物理 STC。 [镜像与更新](software/os/debian/README.md#升级包与回滚) · [串口](software/os/debian/serial-update.md)
