# KVMPanel 软件交接

最近五项有实际进展的软件工作，最新一项在顶部。全项目状态见 [软件进度](docs/software-progress.md)。

## Windows MSI SiTime BCLK

核对日期 2026-11-29。

- 实板 CLI 的 BIOS 102 MHz 快照两次读到 `SELECT=0xC8`、步进字 `0x0348`、分频字 `32000000`。Windows 已知 Direct OC 状态返回 `not_divider_mode` 和空频率，并拒绝手动和自动调节。MSVC x64 构建、假端口和独立 HID 夹具通过。新版 Windows 界面和实体 HID 待实板核对。 [读回及写入入口](software/app/pc-telemetry/README.md#ms-7e92-rev-2-bclk)

- MS-7E92 Rev 2 / 5.A12 的控制核心、Windows 设置、托盘快捷操作与自动模式已接入。MSVC x64 严格构建，假端口、自动模式策略和独立 HID/WinUSB 自测通过。新版 KVMPanel 的实机只读、分频模式单步、渐变、HWiNFO 并发和自动模式待授权。 [操作与验证入口](software/app/pc-telemetry/README.md#ms-7e92-rev-2-bclk)
- 网页和 MCP 已用原有 HID 读取缓存状态，模拟验证通过。实体 USB 双向状态待联调。远程写入待验证 Windows 调频后接入跨端取消和急停。 [主机端协议](software/app/api/host-agent.md) · [远程调频待办](docs/software-progress.md#todo)

## 升级期间独占 USB0

核对日期 2026-11-25。

- Download/COMM 升级期间只枚举 WinUSB Bulk；网口安装期间完全解绑 USB0。若电脑仍挂着可写虚拟盘，先安全弹出。更新退出后恢复原 USB 配置和只读介质，系统槽试启动确认后再开放普通 USB。
- ARM QEMU 通过 HID 登录后切换到高速 Bulk，实际传输了应用包和系统包并重传坏块，核对了应用试运行、备用槽写入读回，以及新槽确认后重新枚举。网口取消和校验失败时已验证普通 USB 恢复。需用实体 Windows 和 T113-i 测包含麦克风的配置、实际耗时、断电与看门狗回退。 [更新接口](software/os/debian/usb-update.md) · [镜像与双槽](software/os/debian/README.md#升级包与回滚)

## Windows USB 高速更新

核对日期 2026-11-25。

- Windows 托盘与设置使用 Download/COMM；HID 登录后绑定同一物理位置的 WinUSB 维护设备，按实际管道大小确认高速。UI 显示安装与恢复结果。x64 严格构建和两项主机自测通过。实板 WinUSB 绑定与速率待测。 [上位机](software/app/pc-telemetry/README.md#downloadcomm-usb-升级)

## 标准外设时钟与 DDR3-1600

核对日期 2026-11-25。

- 默认 600/1200/800 MHz 外设 PLL、UART0 1.5 Mbaud；DDR3 CK 标称 800 MHz，恢复版为 792 MHz。普通 DTB 的 C906/HiFi4 为 1008/600 MHz，DVFS 测试 DTB 保留独立的 C906 800 MHz。核对了三种 SPL 构建、CCU、四份 DTB、整卡镜像和 QEMU 首次配置。实板待验证训练、时钟和串口收发。 [开发说明](docs/linux-6.18.md#t113-i-时钟与-uart0)

## 默认启用 USB 麦克风

核对日期 2026-11-25。

- 新配置的键鼠、虚拟盘及 UAC2 共用 5 IN / 1 OUT。已保存的开关和缺少旧字段的既有 USB 组合保持原状态。离线回归及 ARM QEMU 首次配置检查通过，需用实板确认 Windows 录音及吞吐。 [USB 音频](docs/linux-6.18.md#双麦克风与-usb-音频)
