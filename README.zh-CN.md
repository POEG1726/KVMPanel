# KVMPanel

[English](README.md) | **简体中文**

KVMPanel 是一块基于全志 T113-i 的板子，装在电脑机箱上，为这台电脑做两件事：

- **IP KVM**：在浏览器里看画面、操作键鼠，并通过网络控制电源、挂载虚拟介质和管理文件。
- **机箱副屏**：机箱上的一块触摸屏，实时显示电脑上的程序发来的 CPU、GPU、内存和系统状态。

![装在 3D 打印外壳里的 KVMPanel](hardware/enclosure/renders/hero.jpg)

*3D 打印外壳的渲染图，屏幕上是副屏设计稿的画面。更多角度见[外壳说明](hardware/enclosure/README.md#渲染图)。*

它还能按下主板的电源键和复位键、读取电源灯；板上四颗麦克风给电脑当指向性 USB 麦克风。

这套 IP KVM 主要为 AI 控制而设计：AI 代理连接它的 MCP 服务，通过截图、键盘和鼠标操作电脑。T113-i 没有 H.264 或 H.265 编码器，所以视频用 MJPEG。这在这里算不上缺点：AI 代理按单帧看画面，而每一帧 MJPEG 本身就是一张 JPEG 截图。

首个正式硬件版本为 2026-11-24。软件已能构建，并通过了模拟器和 QEMU 测试，实板调试尚未开始。

## 功能

| 方面 | 内容 |
|---|---|
| 远程控制台 | HDMI 采集的 MJPEG 视频（最高 1080p30），USB 键盘及绝对、相对鼠标，粘贴转键入，支持 US、UK、DE 键盘布局 |
| 介质和文件 | 虚拟光盘和磁盘镜像，电脑可读写的共享盘，文件管理，URL 下载 |
| 板子工具 | 网页终端、串口控制台、网络、HTTPS、用户和权限，通过网口或 Download/COMM 的 USB 高速 Bulk 接口更新应用与 A/B 系统 |
| 电脑控制 | 经光 MOS 继电器控制电源和复位，读取电源灯，网络唤醒，连按进入 BIOS 和启动菜单 |
| AI 接入 | 基于 Streamable HTTP 的 MCP，分权限的 API key，危险操作两步确认，操作日志和急停 |
| 副屏 | 1080×1920 触摸屏，滑页查看时钟、AI 配额、应用资源和媒体，四个方向及手动背光 |
| 电脑端程序 | Windows 托盘程序，经 USB HID 配置板子、发布遥测和卡片，并提供可选的主机通道（窗口信息、剪贴板、弹出共享盘） |
| 麦克风 | 四麦克风阵列，在 HiFi4 DSP 上做方向跟踪、MVDR 波束和降噪，电脑看到的是 16 kHz USB 麦克风 |
| 机箱按键 | 上、下、确认三个键共用一条电阻分压网络，电源管理 MCU 和 T113 都会读取；电源键和复位键直连主板 |

## 硬件架构

![硬件架构：Core 主板和 Key 按键板](docs/diagrams/hardware.zh.svg)

| 模块 | 器件和接线 |
|---|---|
| SoC | 全志 T113-i：双核 Cortex-A7、玄铁 C906 RISC-V 核、HiFi4 DSP |
| 内存和存储 | 单颗 DDR3，512 MB；microSD 存放系统、数据和镜像 |
| HDMI 采集 | LT8619C 把 HDMI 转成 8 位并行视频，接入 T113 的 CSI；最高 1080p30 |
| USB | USB0 作为 gadget 接电脑（Type-C 和板内插针），提供键盘、鼠标、存储、网络、串口和遥测 HID。控制器一共只有 5 个 IN 和 5 个 OUT 端点，各项 USB 功能共用这份预算。USB1 是 USB-A 主机口。 |
| 显示 | MIPI DSI 屏（TD4322 驱动）带触摸，SGM3851A 供偏压 |
| 麦克风 | Key 板 4 颗 ICS-41351 PDM 麦克风，接 T113 DMIC 的两条数据线；Core 背面可选一颗参考麦，代替其中一颗。默认向电脑提供 USB Audio 2.0 输入 |
| 网络 | RTL8211F 千兆以太网，RGMII 接口 |
| 电源 | TPS2116 在主板 5 V 和辅助 5 V 之间选择。STC8G1K08A 控制主电源轨和 PD 域，控制 T113 复位，并用双键手势开关板子。它通过 UART2 与 T113 通信。 |
| 电脑前面板 | GAQY212GSX 光 MOS 继电器控制电源和复位；读取电源灯；HDD 灯直通。PCB2 删除了 BCLK± 和安全启动继电器 |
| 其他 | CH343P USB 串口用于调试控制台；四颗 WS2812B 灯珠留有焊盘，不贴 |

原理图、网表和引脚分配见 [hardware/](hardware/README.md)。

## 软件架构

![软件架构：kvmd、副屏和各处固件](docs/diagrams/software.zh.svg)

| 部分 | 语言和职责 |
|---|---|
| [kvmd](software/app/ipkvm/README.md) | Rust（axum、tokio）。负责视频采集和编码、HID、USB gadget 配置、GPIO、介质、文件、终端、配置、升级和 MCP 服务，同时提供网页文件。 |
| [网页](software/app/web/) | React 和 TypeScript。远程控制台，以及管理整块板子的设置窗口。 |
| [接口契约](software/app/api/) | HTTP、WebSocket 和 panel socket 消息的 OpenAPI 与 JSON Schema，附带供前端开发用的 mock 服务。 |
| [副屏](software/app/dashboard/README.md) | C 和 LVGL 9，运行在 Linux framebuffer 上。独立进程，通过本地 Unix socket 与 kvmd 通信。 |
| [电脑端程序](software/app/host/README.md) | C#/.NET 10，设置窗口为 WinUI 3。采集硬件传感器，经厂商 HID 报告发送，同时运行主机通道、副屏卡片、板端和麦克风设置以及 USB 升级。 |
| [STC8 固件](software/firmware/stc8/README.md) | SDCC 下的 C。负责上电时序、电源键手势、关机握手，以及由 T113 发起的在线升级。 |
| [AMP 固件](software/firmware/t113-amp/) | C906 和 HiFi4 核的固件，由 remoteproc 加载，经 RPMsg 通信。HiFi4 运行 [麦克风阵列处理库](software/firmware/micarray/README.md)。 |
| [系统](software/os/README.md) | Linux 6.18 加本板设备树和补丁、U-Boot、Debian 13 armhf SD 镜像，以及用于 USB FEL 诊断的 Buildroot initramfs。 |

网页和副屏共用同一份板子配置，任一处修改都会同步到另一处。`kvmd --sim` 可以在 Linux 电脑或 WSL 上不接板子运行整个后端。

## 指向性收音

![指向性收音：四颗 PDM 麦克风经 HiFi4 处理后作为 USB 麦克风](docs/diagrams/audio.zh.svg)

Key 板上的四颗 PDM 麦克风以 48 kHz 进入 T113 DMIC。kvmd 经 RPMsg 把数据交给 HiFi4 DSP：跟踪人声方向，把 MVDR 波束对准它，再用 Wiener 后滤波或 GTCRN 网络压掉剩下的风扇噪声。结果作为 16 kHz USB 麦克风回到电脑，可直接用于会议、语音输入或 Whisper。关闭指向性时 DSP 只对各路取平均，两条路径交叉淡化，切换没有间断。指向性、强度、麦克风配置和后滤波都在 Windows 上位机里设置。

阵列路径在周期精确模拟器里平均占用 HiFi4 35–37 MHz，还没有在实板上跑过。详见 [阵列处理库](software/firmware/micarray/README.md) 和 [设计文档](docs/superpowers/specs/2026-12-07-mic-array-design.md)。

## 目录

| 路径 | 内容 |
|---|---|
| `hardware/` | EDA 导出、引脚分配和参考资料 |
| `software/app/` | kvmd、网页、接口契约、副屏和电脑端程序 |
| `software/os/` | 内核、U-Boot、Debian 和 Buildroot 的配置、设备树和补丁 |
| `software/firmware/` | STC8 电源管理 MCU 和 T113 AMP 固件 |
| `docs/` | 开发说明、板级适配笔记、设计文档和进度 |
| `sources/` | 上游源码的存放说明；源码本身不在这个仓库里 |

## 文档

- [开发与构建](docs/development.md)
- [Linux 6.18 板级适配笔记](docs/linux-6.18.md)
- [软件进度](docs/software-progress.md)
- [应用设计](docs/superpowers/specs/2026-11-20-kvmpanel-app-design.md)、[MCP 设计](docs/superpowers/specs/2026-11-23-mcp-design.md)、[电脑遥测设计](docs/superpowers/specs/2026-11-23-pc-telemetry-design.md)
- [Debian 镜像](software/os/debian/README.md)
