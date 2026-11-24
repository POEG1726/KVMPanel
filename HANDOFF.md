# KVMPanel 软件交接

最近五项有实际进展的软件工作，最新一项在顶部。全项目状态见 [软件进度](docs/software-progress.md)。

## USB 上位机与 Dashboard

核对日期 2026-11-24。

- **USB 配置**。Windows 托盘增加原生 USB 配置窗口，复用厂商 HID 双向分片。板端账号和 USB 端点预算沿用现有校验。管理与遥测可分别开关，应用设置收到末片 ACK 后才重新枚举。 [USB 协议](software/app/api/host-agent.md#Windows-上位机-usb-配置)
- **构建与模拟**。Windows x64、ARM 静态 kvmd 和网页已构建。Rust 113 项、Mock 82 项、网页 182 项及 Windows 伪 HID 分片、重复片、超时取消用例通过。
- **Dashboard**。Home、AI、Apps、Media、Settings 横向滑动，FUNC 可切换到设置和返回。原生和 ARM 静态构建通过。同一无屏夹具在原生和 ARM QEMU 覆盖触摸横滑、四方向、离线主页、USB 设置、配额、应用排行及媒体。Rust 114 项和 Mock 82 项通过。 [Dashboard](software/app/dashboard/README.md)
- **Windows 卡片**。Codex App Server 与 Claude Code status line、应用 CPU/内存/I/O/GPU 和 Windows 媒体均接入。Windows x64 全量构建与主机通道自测通过。离线验证配额解析、真零和缺值、同应用进程归组、封面压缩及控制去重。 [Windows 接入](software/app/pc-telemetry/README.md#usb-dashboard-卡片)
- **剩余**。实板测试管理登录、USB 重新枚举、触摸、真实账号和播放器。OCR 等 T113 性能验证后确定实现。 [进度](docs/software-progress.md)

## 正式版归档、手动背光和数字麦克风

核对日期 2026-11-24。

- **归档**。Core 和 Aux 的 PDF、ENET 共四份，与用户提供的文件逐字节一致。已移除 2026-11-22 导出。Core 网表确认 PB12/PB10 接 DMIC，PG11 接 UPDATE_HOLD，RTL8211F-CG 使用 X4 的 25 MHz 无源晶体。 [正式归档](hardware/README.md)
- **代码**。关闭 BH1750，移除自动亮度及光照字段。旧配置保留手动亮度。网页以 10 个百分点步进，FUNC 循环 10% 到 100%，离线息屏仍可配置。DMIC 以 48 kHz 采样双路 PCM，HiFi4 取 Aux 通道送给 UAC2。USB 麦克风默认关闭，默认组合开启后占 5 IN / 1 OUT。STC 工具按正式网表使用 PG11。
- **构建**。Linux 6.18.64 ARM zImage、三份 DTB、ARM 静态 kvmd、Dashboard、STC 工具、C906/HiFi4 ELF 和网页已构建。内核和两份 ELF 在 WSL 的 `~/work/KVMPanel/build/linux-kvmpanel-mic` 与 `~/work/KVMPanel/build/t113-amp-mic`。DTB 已核对 BH1750 节点不存在，组合 DTB 保留触摸节点并启用 DATA1。
- **模拟**。Rust 111 项（含 gadget 脚本全部 512 种端点组合）、Mock 82 项、网页 182 项及可写 GPADC 文件的 FUNC 步进测试通过。STC ISP 模拟通过。
- **实板待测**。测 PDM 时钟和左右通道、HiFi4 吞吐、Windows 枚举和录音、手动背光及息屏恢复。实板复测 FUNC 亮度步进。验证 PG11 的供电与复位保持时序后再尝试 STC 在线升级。 [音频验证入口](docs/linux-6.18.md#双麦克风与-usb-音频) · [STC 更新入口](software/firmware/stc8/README.md#在线升级)

## 机箱物理按键

核对日期 2026-11-23。

- **代码**。E12 阻值已写入引脚分配表。T113 从 GPADC0 的 IIO raw 节点以 20 ms 采样，自动校准并确认七个键态。满量程码 4095 确认为全松开并保留基准。FUNC 以 700 ms 分短长按，接入副屏、远程暂停和 MCP 急停。STC 1.3 的双键窗口为 163–210，全松开窗口为 313–1023，迟滞 6 计数。 [kvmd 入口](software/app/ipkvm/README.md#机箱物理按键) · [STC 入口](software/firmware/stc8/README.md)
- **构建**。STC 1.3 镜像占用程序 Flash 6035 B。ARM 静态 `kvmd` 去符号后为 13,136,808 B，与 `7dbc0d1` 相同。网页构建通过，复核了原生和 ARM 副屏目标。三份 DTB 构建记录对应首次接入。
- **模拟**。Rust 57 项单测和 54 项集成、HTTP 22 个 MCP 工具、Mock 81 项和网页 181 项通过。可写 ADC 文件覆盖 E12 校准、误差、组合、4095 截幅松键和物理急停。无屏副屏、STC 状态机和模拟 ISP 回归通过。
- **实板待测**。用 `KVMD_KEY_ADC_TRACE=1` 记录 E12 板上松开和各组合的原始读数与基准。复核全松开与 AVCC 的余量、两端判定窗口、STC 双键短按开机与强关、FUNC 短长按手感和急停。 [GPADC 与 H7 接线](docs/linux-6.18.md#c906hifi4-与-gpadc)

## MCP 服务

核对日期 2026-11-23。

- **代码**。`/api/mcp/v1` 和 22 个工具已落地，保留 Bearer REST 截图和 HID。分权限密钥、人工接管、电源与介质确认、网页和副屏停止、WS2812 提示及操作日志已接入。Windows 程序用 HID Input 4 和 Output 3 交换请求和回复，剪贴板默认关闭。 [API 契约](software/app/api/README.md#mcp) · [HID 协议](software/app/api/host-agent.md)
- **构建**。网页、原生和 ARM Dashboard、WSL ARM 静态 `kvmd`、Windows x64 构建通过。ARM `kvmd` 去符号后为 13,030,312 字节，较 MCP 前增加 944 KiB。 [板端构建与验证](software/app/ipkvm/README.md#mcp-服务) · [Windows 构建与模拟](software/app/pc-telemetry/README.md#mcp-主机端通道)
- **模拟**。Rust 102 项、Mock 79 项、网页 179 项通过。原生和 ARM Linux 来宾中的 `kvmd --sim` 经 HTTP 覆盖全部 22 个工具，包括可写介质确认和强关途中急停。MCP Inspector 验证了截图、点击、开机守护和进 BIOS。无屏副屏验证了横幅和停止，Unix panel socket 联调取消了正在长按的模拟按键。Windows 验证了 `info`、`clipboard`、`eject` 和默认关闭。
- **人工输入优先更新**。设置页和 `host_status.control` 提供优先开关及 1–60 秒交还等待，默认开启及两秒。原生 Rust 104 项、HTTP 全部 22 个工具、Mock 80 项、网页构建和 181 项测试通过。验证了默认拦截与到期放行、关闭后输入交错和急停。上面的 ARM、Windows、Inspector 和副屏记录适用于 MCP 首版。 [管理接口](software/app/api/README.md#mcp)
- **实板待测**。接手从 [设计 §13](docs/superpowers/specs/2026-11-23-mcp-design.md#13-验证) 开始，核对人工和 MCP 键鼠交错、USB 双向吞吐、真实 LUN 2 弹出、绝对坐标、GPIO 急停、BIOS 连按、启动时间线、WS2812 和实际触摸。物理 FUNC 急停已通过原生模拟，实板待测。

## T113 接口驱动强度

核对日期 2026-11-23。

- SDC0 从 SD 启动的 SPL 起设 Level 3（典型 45 Ω），U-Boot 和 Linux 写入同一档。Linux 的 RGMII PG 引脚设 `drive-strength = <40>`。DDR3 颗粒用 `MR1=0x40` 配置 40 Ω 输出和 120 Ω RTT_NOM，T113 DDR PHY 读端 ODT 已开启。 [启动配置](software/os/u-boot/README.md) · [板级设备树](docs/linux-6.18.md#触摸sd-和-gpio)
- SD/FEL U-Boot 和三份 Linux 板级 DTB 已构建，核对了 SPL 写入 SDC0 档位与 MR1 的指令及 DTB 属性。产物在 WSL 的 `~/work/KVMPanel/build/` 下，目录为 `u-boot-kvmpanel-drive-sd`、`u-boot-kvmpanel-drive-fel` 和 `linux-kvmpanel-drive`。旧镜像使用旧设置。有板后先用 FEL 复测 DDR 训练、容量和读写，再测 SD 冷启动、UHS 和 RGMII 千兆收发。 [首次上板](docs/development.md#首次上板)
- 已反汇编 T113、V853 Tina SPL 和 T113-i DevKit 的 SD/NAND Boot0、FES1，确认 DDR3 参考 `0x7b7bfb` 的低 24 位直写 PHY `0x03103140`。已核对 H3 的六个半字节与三个 ZQDR 的对应关系，以及 T113-i 原厂 DX0、DX1 引脚分组。待同型号寄存器资料或实板电气测量确认两者的对应、输出驱动字段和 Ω 编码后，再选主控 48 Ω、40 Ω 或最强档。 [ZQ 查证与源码位置](software/os/vendor/tina/README.md#主控-zq-编码查证)
- R528 和 D1 的 Tina SPL 走相同 ZQCR 写入路径。D1-H 哪吒配置及 Centauri DDR3 Boot0 用 `0x7b7bfb`，D1s DDR2 配置用 `0x7b7bf9`。R528 V1.8、D1-H V1.0 公开了 240 Ω 参考电阻修调寄存器，ZQCR 引脚映射及档位待确认。 [R528 与 D1 资料](software/os/vendor/tina/README.md#r528-与-d1-的板级配置和寄存器)
