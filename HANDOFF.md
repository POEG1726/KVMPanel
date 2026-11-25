# KVMPanel 软件交接

最近五项有实际进展的软件工作，最新一项在顶部。全项目状态见 [软件进度](docs/software-progress.md)。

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
