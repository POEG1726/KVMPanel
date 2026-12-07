# KVMPanel 软件进度

最近更新 2026-12-07。实板验证以实际测试记录为准。最近五项软件工作的接手入口见 [HANDOFF.md](../HANDOFF.md)。

## 已完成

- **SiTime BCLK 调频停用**。2026-12-07 起不再使用。代码保留，由 `KVMPANEL_BCLK_CONTROL` 控制，默认关闭。默认构建不启动 SiTime 监视，不声明 `bclk` 能力，网页隐藏 PC BCLK 状态卡。FCH `cpu.bclk` 读数保留。MSVC 默认构建和 `test.cmd` 夹具通过，开关打开的构建可编译，网页 settings 44 项通过。 [BCLK 说明](../software/app/pc-telemetry/README.md#ms-7e92-rev-2-bclk)

- **四麦克风采集**。Key 板 4 颗 ICS-41351 经 DATA0（PB11）和 DATA1（PB10）接入，ALSA 采集 4 通道。`kvmd` 每包发 30 帧给 HiFi4，HiFi4 四路平均后送 UAC2。Core U6 按不贴处理。DTB 反编译比对、HiFi4 交叉构建、主机混音测试和 `kvmd` 全部测试通过。通道顺序和录音效果待实板。 [音频验证入口](linux-6.18.md#麦克风与-usb-音频)

- **PCB2 7628 驱动档位**。按 [7628 仿真](../hardware/si-pcb2.md)，SD 启动的 SPL、U-Boot 和 Linux 将 SDC0 改为 Level 2（约 60 Ω），RGMII 保持 `<40>`，DDR 保持 40 Ω。SD/FEL U-Boot 和四份 DTB 构建通过，DTB 比对只有 SDC0 驱动变化。网表中 TX 串联电阻均为 33R，未采用 TXC 27R 的建议，千兆压力测试后再定。实板待测。 [启动配置](../software/os/u-boot/README.md)

- **2026-12-07 PCB2 网表适配**。归档 Core 和 Key 板原理图与网表。电源键、复位键改为 PE3、PE13（GPIO 131、141）。SGM3851A 的 CTRL、EN_VO3 改回 PD12、PD13，修正旧设备树的对调。位号和接线说明已同步。四份 DTB 比对只有 SGM3851A 引脚变化。实板待测。 [硬件归档](../hardware/README.md#2026-12-07-pcb2-版本)

- **MS-7E92 Rev 2 Direct OC 读回修正**。实板 CLI 在 BIOS 102 MHz 时两次读到 `SELECT=0xC8`、分频图像 `32000000`。Windows 在已知 Direct OC 状态留空 CPU 外频并拒绝软件写入，HID 公布原因。MSVC x64 构建、假端口和 HID 夹具通过。 [BCLK 控制](../software/app/pc-telemetry/README.md#ms-7e92-rev-2-bclk)

- **MS-7E92 Rev 2 SiTime 控制核心**。实现 SMBIOS 与 eCLK1 门槛、Nuvoton EC 间接访问、CPU 分频编码、读回及回滚。MSVC x64 严格构建和假端口测试通过。目标 PC 与实际输出待授权验证。 [BCLK 控制](../software/app/pc-telemetry/README.md#ms-7e92-rev-2-bclk)

- **Windows BCLK 设置与自动模式**。托盘和设置支持手动目标、快捷加减、会话授权、渐变及三档自动切换。MSVC x64 严格构建，模拟 EC、自动策略和独立 HID/WinUSB 夹具已通过。界面运行、实机读写及自动回退待用户授权。 [操作入口](../software/app/pc-telemetry/README.md#ms-7e92-rev-2-bclk)

- **BCLK 板端只读状态**。Windows 通过原有 HID 公布缓存，网页按 `panel` 权限手动读取，MCP `host_info` 按 `observe` 权限返回同一结构。Windows HID 分片、板端 HTTP 权限与离线响应、MCP、Mock 84 项及网页 187 项通过。全量 Rust 133 项通过，现有 MJPEG 帧率用例 1 项失败，在接入前的基线复现。实体 USB 待联调。 [主机端协议](../software/app/api/host-agent.md)

- **升级期间独占 USB0**。USB0 在普通组合和两端点 WinUSB 维护接口之间切换，网口安装时解绑整个控制器。可写虚拟盘阻止切换；中断、校验失败和成功退出后恢复原组合及只读介质。ARM QEMU 已验证高速枚举、USB 进程终止后的恢复、网络应用升级和系统新槽确认前后的 USB 状态。 [板端维护模式](../software/os/debian/usb-update.md)

- **Windows 高速 USB 更新入口**。Download/COMM 经 HID 认证后重新枚举为 WinUSB，上位机确认物理端口、高速链路和双向 512 字节端点，发送 256 KiB 块并校验 CRC32、SHA-256。MSVC x64 严格构建、协议自测和上位机自测通过。Windows 实板绑定及吞吐待测。 [上位机说明](../software/app/pc-telemetry/README.md#downloadcomm-usb-升级)

- **标准外设 PLL 与 DDR3-1600**。改用 600/1200/800 MHz 外设 PLL、200/100 MHz AHB/APB0、1.5 Mbaud UART0，普通组合 DTB 的 C906/HiFi4 目标 1008/600 MHz。SD/FEL、独立 792 MHz 恢复 SPL、Linux zImage 与四份 DTB 已构建；ARM QEMU 中新镜像服务和默认 USB 配置通过。时钟、训练和物理远端核吞吐待实板。 [时钟树](linux-6.18.md#t113-i-时钟与-uart0)

- **USB 麦克风默认开启**。首次启动用 5 IN / 1 OUT；迁移保留既有 USB 设置。ARM 镜像、Rust 129 项、Mock 83 项、网页 186 项通过，QEMU 核对首次配置和已应用配置。实际录音待测。 [音频入口](../software/app/ipkvm/README.md)

- **更新源、自动检查和结果显示**。网页默认取本项目 GitHub Release，支持更换源、手动检查、可关的 1–168 小时自动检查和可选的参考 SHA-256。网页及 Windows 显示更新结果与 STC 版本状态。网页 186 项、Mock 83 项、MSVC 构建与串口模拟通过。 [更新设置](../software/app/api/README.md#在线更新源)

- **板端更新与 SD 双槽**。网络和 USB 更新共用安装程序。系统写入备用槽后完整读回。ARM QEMU 验证扩容、SSH、错误摘要拒收、系统包安装和试启动状态。STC 配套版本随系统记录，固件按发布需要选装。 [升级包与验证](../software/os/debian/README.md#升级包与回滚)

- **原 UART0 4 Mbaud 启动配置（已被标准 PLL 方案取代）**。核对 SPL 分频、SD/FEL U-Boot、四份 DTB 和 Buildroot 串口配置，另建 115200 恢复配置。共享 PLL 和整板外设待实板复测。 [时钟树](linux-6.18.md#t113-i-时钟与-uart0)

- **原 Windows AUX 串口升级入口（已由 WinUSB 取代）**。托盘可选 CH343K 串口与本地包，初版使用 4 Mbaud 和分块 CRC32，现行调试配置为 1.5 Mbaud，校验整包 SHA-256。MSVC x64 构建与伪串口登录、重传和断线测试通过。 [上位机](../software/app/pc-telemetry/README.md)

- **Debian SSH**。镜像包含 Dropbear 服务端和 OpenSSH 客户端。在 ARM QEMU 中已验证电脑使用密码登录模拟板，以及模拟板使用密钥登录 SSH 服务器。 [入口](../software/os/debian/README.md#ssh-登录)

- **T113-i CPU DVFS 离线实现**。独立 DTB 接入 Tina 六个 OPP、SID 分档、PE16 PWM7 和调压接管，按标注阻值配置 200 kHz、1.05 V 启动目标和 8 ms 调压等待。ARM 内核、模块、四份 DTB、相关绑定和 81 个分档逻辑用例通过。常规 DTB 的 PWM 控制器继续禁用。 [DVFS 配置与验证](linux-6.18.md#cpu-dvfs)

- **Windows 上位机卡片数据**。通过共用 USB HID 发布 Codex 和 Claude Code 配额、应用资源、系统媒体及封面，处理副屏播放操作。Windows x64 全量构建和主机通道自测通过，配额和媒体使用合成样本验证，应用资源用本机进程夹具验证。实板 USB、订阅账户与播放器待联调。 [上位机卡片](../software/app/pc-telemetry/README.md#usb-dashboard-卡片)

- **Dashboard 滑页与卡片**。主页显示本地时间和 PC 状态，新增 AI 配额、应用占用、媒体页及顺序固定在末尾的设置入口。原生和 ARM 构建以及无屏手势和卡片模拟通过。板端接收 USB 卡片快照并向 Windows 发送媒体操作。 [Dashboard](../software/app/dashboard/README.md)

- **Windows 上位机 USB 配置**。复用双向厂商 HID 管理板端设置，支持初次登录改密、待应用 USB 预算和重新枚举后回读。固件保留独立的管理开关，管理与采集共用端点。Rust 113 项、Mock 82 项、网页 182 项、Windows x64 构建与伪 HID 分片验证通过。真机 USB 待测。 [USB 契约](../software/app/api/host-agent.md#Windows-上位机-usb-配置)

- **首个正式版归档、背光与数字麦克风**。归档 2026-11-24 Core 和 Aux 的两份原理图及两份网表，移除旧导出。禁用 BH1750，移除自动亮度和光照接口，迁移时保留已有手动亮度。网页和 FUNC 每档相差 10 个百分点。双 ICS-41351 接入 PB12/PB10、ALSA、HiFi4 和 UAC2。正式网表确认 UPDATE_HOLD 改用 PG11。ARM 内核、三份 DTB、kvmd、Dashboard、STC 工具、AMP 固件及网页已构建。Rust 111 项、Mock 82 项、网页 182 项以及 FUNC 模拟通过。 [硬件归档](../hardware/README.md) · [音频验证入口](linux-6.18.md#麦克风与-usb-音频)

- **机箱物理按键**。E12 阻值已同步到硬件分配表、STC 1.3 窗口和 `kvmd` 比例窗口。GPADC 满量程码可确认松开，保留已学基准。SDCC、WSL ARM 静态 `kvmd` 及网页构建通过。模拟通过 Rust 57 项单测及 54 项集成、Mock 81 项、网页 181 项、HTTP 22 个 MCP 工具、可写 ADC 文件截幅与急停、无屏副屏，以及 STC 状态机和 ISP 回归。实板待测新阻值对应的 ADC 读数、窗口余量、STC 手势、FUNC 短长按手感和急停。 [T113 说明](../software/app/ipkvm/README.md#机箱物理按键) · [STC 说明](../software/firmware/stc8/README.md)

- **MCP 服务离线实现**。板端提供标准 Streamable HTTP、22 个工具、分权限密钥、审计和网页及副屏急停。Windows 上位机通过厂商 HID 提供窗口和显示器信息、受限剪贴板和共享盘安全弹出。Rust、Mock、网页测试与 Windows x64、WSL ARM 构建通过。全部工具通过原生及 ARM Linux 来宾 HTTP 模拟。MCP Inspector 和无屏副屏验证通过。 [板端验证](../software/app/ipkvm/README.md#mcp-服务) · [上位机验证](../software/app/pc-telemetry/README.md#mcp-主机端通道)
- **MCP 人工输入优先设置**。网页可设置优先开关及 1–60 秒交还等待，默认开启及两秒。原生模拟验证默认拦截与到期放行、关闭后输入交错、急停仍生效和 `host_status` 返回设置。Rust 104 项、Mock 80 项、网页构建及 181 项测试通过。实板键鼠交错待测。 [接口与默认值](../software/app/api/README.md#mcp)
- **全志 DDR PHY ZQ 寄存器对照**。离线核对 R528、D1、V853 与 T113 Tina SPL 的 ZQ 写入，复核 D1 板级配置、Centauri Boot0 的 ZQ 参数和全志公开手册。已追出 H3 六个半字节到三个 ZQDR 的校准路径，并核对 T113-i 的 DX0/DX1 引脚和 240 Ω ZQ 参考。 [ZQ 查证](../software/os/vendor/tina/README.md#主控-zq-编码查证)
- **SDC0、RGMII 与 DDR3 颗粒驱动配置**。SD 启动的 SPL、U-Boot 和 Linux 将 SDC0 设为 Level 3（典型 45 Ω，PCB2 已改 Level 2，见上），RGMII 的 PG 引脚设为 `drive-strength = <40>`。SD/FEL SPL 启用主控读端 ODT，三星 DDR3 用 `MR1=0x40` 选 40 Ω 输出和 120 Ω RTT_NOM。SD/FEL U-Boot 与三份板级 DTB 构建通过，核对了 SPL 指令和 DTB 属性。实板待复测。 [启动配置](../software/os/u-boot/README.md) · [板级设备树](linux-6.18.md#触摸sd-和-gpio)
- **Windows 遥测缺值保留**。已知指标缺测时上报 `null`，副屏保留行并显示 `—`。Windows x64 构建、本机 BCLK 和 DRAM 有无读取组件的探测、HID 编码模拟及板端缺值恢复测试通过。实板 USB 待测。 [遥测协议](../software/app/pc-telemetry/README.md#usb-与-panel)
- **Windows Ryzen DRAM 带宽**。通过已有 SMU 表独立采集实际读写流量，Panel 使用 B/s。Windows x64 构建、板端 Panel 测试及 9950X3D 顺序读写负载验证通过，实板 USB、9800X3D 和 5600X 待复测。 [带宽来源与验证](../software/app/pc-telemetry/README.md#cpu-和-dimm-硬件读数)
- **Windows Ryzen BCLK**。从 FCH 内部 PLL 读取超频参考频率。Windows x64 构建及 9950X3D 实测通过，读到 100 MHz。板端 Panel 测试通过，实板 USB、其它主板和非默认频率待测。 [BCLK 采集](../software/app/pc-telemetry/README.md#cpu-和-dimm-硬件读数)
- **板端 Dashboard 与指标选择**。LVGL framebuffer 程序接入 `kvmd` 的 `board`、`telemetry` 和指标清单。主机离线时显示板子状态，支持 PE12 检查后的短按开机、四方向旋转、逐项显隐和息屏唤醒。通过 Rust、Mock、网页测试、ARM 静态构建和原生及 ARM/QEMU 无屏测试。Debian 镜像已加入 Dashboard 服务和 WS2812 内核。 [Dashboard](../software/app/dashboard/README.md) · [镜像](../software/os/debian/README.md)
- **Windows CPU 与 DIMM 硬件读数**。支持指定 Ryzen SMU 表的核心温度、时钟域、供电读数、功耗限值和物理核心倍频。DDR5 SPD5118 温度及支持的 PMIC 告警、功率和六路电压接入 SMBus。Windows x64 构建通过，9950X3D 与两条 DIMM 实测，并核对 PMIC ADC 恢复。 [采集器与支持范围](../software/app/pc-telemetry/README.md#cpu-和-dimm-硬件读数)
- **WS2812 板级驱动**。组合 DTB 接入 PG13 的硬件 LEDC 和四颗独立 RGB 灯，按 WS2812B-2020-V6 手册设定 GRB 和发送时序。通过 ARM zImage 构建、驱动链接和 LEDC 绑定检查。实板波形及点灯待测。 [WS2812](linux-6.18.md#ws2812)
- **Windows PC 遥测基础采集**。原生 C 设置窗口和托盘支持调整采样间隔及指标组。Windows x64 构建和本机只读探测通过，验证基础 CPU、内存、磁盘、逐网卡及 GPU 指标。RTX 5090 管理员探测实测核心热点 31.1875 °C、显存结温 40 °C。`kvmd` 批量 HID 遥测接收已通过离线测试和 ARM 静态构建。 [采集器与验证范围](../software/app/pc-telemetry/README.md)
- **T113 硬件 MJPEG 接入**。组合 DTB 启用 VE 和 IOMMU，`kvmd` 使用 Cedrus JPEG 编码并提供软件回退。ARM 内核、DTB、静态应用已构建，VE 和 IOMMU 绑定通过检查。已打包 Debian 镜像并通过 QEMU 用户态冒烟。 [编码说明](linux-6.18.md#jpegmjpeg-编码)
- **电脑电源灯状态**。板端 `kvmd` 只读 PE12，REST 和 WebSocket 电源状态只包含 `on`。Mock、类型和网页均已同步。通过 `kvmd` 和 Mock 测试、网页构建及测试，实板电源灯读数待测。 [主板控制接线](../software/app/ipkvm/README.md#板端接口)
- **接口与 Mock**。OpenAPI、WebSocket、panel socket 和本机 Mock 已合入 `main`。Mock 源码和测试已涵盖关闭绝对鼠标时遥测占用独立 IN 端点的规则。 [接口与运行说明](../software/app/api/README.md)
- **Linux 基础系统与板级驱动的离线验证**。Linux 6.18.64、板级 DTB、FEL 用 U-Boot 和 Buildroot initramfs 已有构建结果。已有 QEMU 用户态、USB gadget 及 LT8619C、CSIC、TD4322 模块装卸记录，以及 C906/HiFi4 回环固件构建和打包记录。 [构建说明](development.md) · [板级验证范围](linux-6.18.md)
- **Debian 13 armhf SD 镜像**。已构建板用镜像并预装 Vim。QEMU 验证首次密码设置、数据分区、KVM 网页、USB gadget、网络设置及模拟 STC8 关机。已测启动和空闲峰值，并对照旧 Buildroot，实板负载待测。 [镜像说明](../software/os/debian/README.md) · [内存对照](../software/os/buildroot/README.md#qemu-内存占用)
- **PHY、SGM3851A 与 LT8619C 软件**。RTL8211F-CG 启用本地无源晶体方案、PC1 复位和 PC7 中断。SGM3851A 加入有符号微伏接口，编码测试覆盖手册全部 53 个电压命令。LT8619C 加入 PC3 复位、GPIO15 中断和 GPIO13 的 HDMI 5 V 查询。ARM 内核和三份板级 DTB 已构建，相关 DT 绑定检查通过。SGM3851A 与 LT8619C 也分别通过模块编译和链接。 [驱动验证范围](linux-6.18.md)
- **KVM 网页**。登录、远程控制台、设置、文件和终端工作台已合入 `main`。已有 Chrome 对 Mock 的双语走查，以及 `kvmd --sim` 静态页面、路由和文件往返验证。 [前端验证记录](../software/app/web/README.md)
- **副屏原型**。LVGL 9、Slint、Qt 6 Quick 的竖屏原型分别在 `feat/panel-proto`、`feat/panel-slint`、`feat/panel-qt`，各带 PC 端帧率和 CPU 记录。 [原型计划](superpowers/plans/2026-11-20-04-panel-prototypes.md)
- **`kvmd` 后端**。模拟模式、板端服务、Buildroot 打包和新版应用启动失败后的回滚逻辑已实现。已有 ARM 镜像在 QEMU 的 `/api/health` 与 dummy_hcd 冒烟记录。 [后端说明](../software/app/ipkvm/README.md) · [镜像验证](development.md#构建-kvmd-与验证镜像)

## In Progress

- **升级和调试实板联调**。用 Windows 实测 Download/COMM 的 WinUSB 绑定、升级用时和含麦克风配置的恢复；在实体 SD 上验证试启动、断电、看门狗回退及 UART2 的真实 STC 版本。AUX 用 CH343P 单独测 1.5 Mbaud 调试收发。 [板端更新](../software/os/debian/README.md#升级包与回滚)

- **USB 上位机与 Dashboard 实板联调**。验证宿主登录改配、USB 重新枚举、实体触屏、真实配额和媒体设备的状态与操作。 [接手入口](../HANDOFF.md)

- **四麦克风实板验证**。验证 3.072 MHz PDM 时钟、四路 PCM 的通道顺序、HiFi4 持续传输和 Windows 录音。外壳装好后录制四路样本，再定滤波和降噪。需要参考麦克风时启用 Core U6，它与 Key U1 同在 DATA1 右时隙，需改 SELECT 或拆掉 U1。 [音频验证入口](linux-6.18.md#麦克风与-usb-音频)
- **四麦克风阵列处理库**。按 [实现计划](superpowers/plans/2026-12-07-mic-array.md) 进行，Task 1–3 已完成（截至 6ee28ac）：原始路径、方向跟踪与 MVDR、后滤波、参考麦、自适应强度、指向性交叉淡化。电脑端仿真 16 项测试通过，种子 2–5 同样通过。2026-12-07 用 XCC 在 `xt-run` 上验证：纯 C 版 test_raw、test_array 共 8 项通过（test_postfilter 太慢未跑完）；逐周期测得约 70 MHz，FFT 换 NatureDSP、开方换 VFPU 后约 61 MHz（`MICARRAY_NDSP=1`，默认关闭，电脑端 16 项不变）。A7 构建和实板未做。接入、优化和实板工作见 TODO 的麦克风阵列各项。 [库说明](../software/firmware/micarray/README.md)
- **Windows PC 遥测补充与实测**。Intel GPU 深度读数待接入。有其它 Ryzen 主机时，用 `--once` 交叉验证 BCLK 和 DRAM 带宽。有板子时验证 USB 与 Panel 显示。 [采集计划](superpowers/specs/2026-11-23-pc-telemetry-design.md)
- **板级适配**。2026-12-07 Core 网表确认 RTL8211F-CG 使用 X3 本地 25 MHz 无源晶体，RGMII 串联电阻均为 33R。待实板验证 PHY 起振和链路、SGM3851A 的 SWIRE 波形和三路输出、LT8619C 的 IRQ 清除及 HDMI 采集，以及 microSD Level 2 下的电压和速率。千兆压力测试同时确认 TXC 33R 的余量。 [板级适配](linux-6.18.md) · [网口时序](development.md#单独验证本板网口)
- **STC8 电源管理集成**。固件 1.1 加入 STC 本机硬件看门狗，已通过 SDCC 构建、状态机测试及模拟 ISP 回归。固件 1.3 已启用 E12 版双键窗口并通过状态机和模拟 ISP 回归。实板待验证 ADC 判定窗口、UART 电平和收发、供电与复位波形、看门狗恢复，以及正式版 PG11 的 UPDATE_HOLD 保持时序。 [STC8 说明与验证](../software/firmware/stc8/README.md)

## TODO

- **MCP OCR**。板上跑 PP-OCR，版本（PP-OCRv 几）和模型大小（tiny/small/medium）未定。先在 T113 上实测局部与整帧识别的延迟、峰值内存及对 MJPEG 的影响，再另起设计接入 MCP 的 `screen_text`。当前版本按设计不留任何 OCR 代码或占位。 [OCR 设计边界](superpowers/specs/2026-11-23-mcp-design.md#2-目标非目标反目标)

- **麦克风阵列接入（计划 Task 4–7）**。XCC 已可用，HiFi4 上整个阵列路径约 61 MHz（上限 600 MHz），倾向放 HiFi4，待用户最终确认。依次做 HiFi4 固件新协议（`KVA2`/`KVC1`，XCC 构建完整路径，GCC 构建只编原始路径、能力位 0）、`kvmd` 的 `microphone` 配置段与 16 kHz UAC2、上位机「启用指向性」「自适应降噪」「降噪强度」「麦克风配置」、文档和整体复核。浮点状态块约 100 KB，放不下本地 RAM 时放 DDR，见下条内存核实。 [实现计划](superpowers/plans/2026-12-07-mic-array.md) · [库说明](../software/firmware/micarray/README.md)

- **麦克风阵列实板验证**。确认通道顺序（暂定 U2、U3、U1、U13）、Windows 枚举和录音；贴 U6 后核对参考麦的 PCB 坐标和低频导向是否让人声受损；用 Whisper 比较原始、指向性和各强度的识别率；在实际显卡噪声下复核方向跟踪不被拉向显卡。

- **阵列库 HiFi4 优化**。XCC（`xt-clang`、`xt-run`）和 NatureDSP 5.10 已可用，入口 `software/firmware/micarray/hifi4/xcc.sh`。剩余热点：`mvdr_update` 约 32%（除法改乘倒数，两个频点一组用 2 路浮点），两条抽取约 21%（逐样本改成整块，浮点用 `firdecf`，原始路径用 `firdec32x16`），exp/log 约 6%（向量版本）。每步先跑电脑端 16 项，再用 `xcc.sh bench` 量周期。纯 C 点积对比要用 `-O3` 加 `restrict` 重测。模拟器测试太慢：改为电脑上生成场景存文件，模拟器只跑处理并与电脑输出比对。 [HiFi4 说明](../software/firmware/micarray/README.md#hifi4xcc)

- **HiFi4 本地内存核实**。数据手册 V1.4 写 64 KB I-RAM 和 64 KB D-RAM，核心配置写 IRAM0、DRAM0、DRAM1 各 128 KB。上板写读探测各段实际大小。如只有 64 KB，阵列状态（约 100 KB）和以后的 GTCRN 权重放 DDR 保留区经 32 KB 数据缓存访问；先用 `xt-run` 的存储时序模型估算缓存未命中的代价。 [已下载源码](../sources/README.md)

- **GTCRN 降噪模块**。仓库已在 WSL `~/work/KVMPanel/upstream/gtcrn`（502ebfa）。先做算力实测：按各层形状在 `xt-run` 上量 NNLib（需 XCC，已可用）的卷积、矩阵乘向量和 GRU 周期，估整模型占用（论文约 3300 万次乘加/秒，待核对）和内存（浮点权重约 190 KB）。权重和状态放 DDR，HiFi4 保留区从 64 KB 扩到约 1 MB 并开数据缓存，改 DTS 前核对 FEL 镜像和其他保留区地址。阵列路径接入固件、实板录到显卡噪声后再做 C 移植（作为 mask 估计和后滤波，接口与 SPP 相同）和微调。算力或内存不够时放 A7 用 NEON。

- **WSL 空间整理**。`~/work/KVMPanel/build` 111 GB，`upstream` 45 GB，其中约 10 份 2 GB 的内核功能分支副本。列出旧计划的构建目录和副本，用户确认后再删。

- **SiTime BCLK 调频（已停用）**。需要时再用 `KVMPANEL_BCLK_CONTROL=1` 构建。重新启用前先在 MS-7E92 实机核对 Direct OC 提示、HID 空值和拒写，以及分频模式单步、渐变、HWiNFO 并发和自动模式。板端设频还需与主机会话绑定的调频任务、取消确认和断连回退，再接网页权限与 MCP 两步确认。 [BCLK 说明](../software/app/pc-telemetry/README.md#ms-7e92-rev-2-bclk) [HID 主机端协议](../software/app/api/host-agent.md)

- **CPU DVFS 实板验证**。待有可用板卡时核对 PE16 接管前的 `VDD_CPU`，确认 eFuse 分档，再测 PWM 波形、调压稳定时间和各档负载稳定性。 [DVFS 实测入口](linux-6.18.md#cpu-dvfs)

- **MCP 实板验证**。待可用板卡和授权硬件操作时，测绝对鼠标与采集画面的映射、BIOS 连按与启动时间线、实板 HID 吞吐、Windows 真实 LUN 2 弹出、GPIO 脉冲急停、WS2812 和实际触摸停止。FUNC 已接入急停入口，实板待核对采样及操作响应。 [验证范围](superpowers/specs/2026-11-23-mcp-design.md#13-验证)
- **T113 DDR PHY 输出阻抗**。SD/FEL SPL 当前使用 DDR3 参考编码 `0x7b7bfb`。待同型号 PHY 字段表及输出阻抗表，或实板电气测量，确认各字节对应引脚及 48 Ω、40 Ω 或最强档后调整。 [ZQ 查证](../software/os/vendor/tina/README.md#主控-zq-编码查证)
- **基础系统实板 bring-up**。按授权范围先核对供电和 UART0，再用 FEL 进 RAM 验证 DDR 训练、容量和 Linux 启动。随后验证 USB、网口、Debian SD High Speed 冷启动，以及实板断电后的文件系统。完成 3.3 V 读写测试后，再验证 UHS。 [首次上板](development.md#首次上板) · [写卡与启动](../software/os/debian/README.md)
- **板端功能联调**。基础系统跑通后验证 LT8619C/CSI、VE 真实 JPEG 帧及 MJPEG 吞吐、USB 键鼠与存储、Windows 遥测、C906/HiFi4 RPMsg、实体键 ADC 读数与手势、温度和看门狗。确认实际面板与触摸型号后验证 DSI、供电、背光和触摸。 [板级适配清单](linux-6.18.md#结果)
- **副屏实板验证与排版**。确认面板、触摸设备和实际分辨率后，测四个方向的触摸坐标、内存峰值、息屏恢复、帧率和 CPU 占用。横屏方案 B 与原型曲线排版仍待移植。 [当前应用设计](superpowers/specs/2026-11-20-kvmpanel-app-design.md) · [Dashboard](../software/app/dashboard/README.md)
