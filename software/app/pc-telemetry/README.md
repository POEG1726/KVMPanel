# KVMPanel Windows 遥测采集器

原生 C/Win32 x64 应用。设置窗口可调整采样间隔（默认 1000 毫秒，范围 250–60000 毫秒）和采集内容。关闭窗口后在托盘继续采样。双击托盘恢复设置，右键可退出。应用设置保存在当前用户注册表。采样线程与 USB 发送独立，USB 带宽不足时发送最新的完整采样结果。

## 构建与运行

在 Visual Studio 的 **x64 Native Tools Command Prompt** 运行。

```bat
software\app\pc-telemetry\build.cmd
build\pc-telemetry\KVMPanelTelemetry.exe
```

`--tray` 从托盘启动。使用 PowerShell 执行只读探测，可查看本机实际获得的字段及两种 GPU 结温的可用性。

```powershell
Start-Process .\build\pc-telemetry\KVMPanelTelemetry.exe -ArgumentList '--once' -Wait -RedirectStandardOutput .\build\pc-telemetry\probe.json
Get-Content .\build\pc-telemetry\probe.json -Raw | ConvertFrom-Json
```

## USB 配置 KVMPanel

在托盘菜单打开 KVMPanel USB 设置。用板端账号登录，初始账号可从这里更换密码。亮度、方向、息屏、告警阈值、指标、FUNC、KVM 和 USB 功能使用板端同一套设置。USB 页面保存后显示待应用状态，应用完成后自动重连和读取生效配置。遥测采集可以单独关闭，管理仍走 USB。 [板端契约](../api/host-agent.md#Windows-上位机-usb-配置)

设置窗口下方的麦克风阵列分组有 **启用指向性**、**自适应降噪**、**降噪强度** 滑条（0–100，拖动按 5 对齐，旁边显示当前数值）、**麦克风配置** 下拉框（**4 颗 Key 麦** 或 **3 颗 Key 麦 + 参考麦**）和 **后滤波** 下拉框（**Wiener（默认）** 或 **GTCRN 神经网络**）。未启用指向性时降噪选项和后滤波不可用，启用自适应降噪时强度滑条不可用并把数值显示为 **自动 NN**，此时 NN 取板端 `microphone_report` 回报的实际生效强度。板端 DSP 固件无法运行阵列音频路径时只输出原始音频，并在 `microphone_report` 里回报 `raw_only`，分组旁显示 **板端仅支持原始音频**。板端固件不含 GTCRN 时 `microphone_report` 的 `postfilter_supported` 为 `false`，后滤波下拉框不可用，旁边显示 **板端固件不含 GTCRN**。GTCRN 在合成场景里保留的语音更多，但 DSP 负载约为 Wiener 的 3 倍，真实噪声下的效果待实板比较。保存只提交改动过的麦克风字段。**麦克风配置** 必须和板上实际贴的件一致：Key 板 U1 和 Core 板 U6（参考麦）共用一个时隙，只贴一颗。贴 U1 选 **4 颗 Key 麦**，贴 U6 选 **3 颗 Key 麦 + 参考麦**。选错时指向性会对错麦克风的位置，效果明显变差；某一路没有信号时，指向性输出几乎没声音（原始音频不受影响）。

## Download/COMM USB 升级

把 Windows PC 接到板上的 **Download/COMM** 数据口，在托盘菜单或遥测设置窗口打开 **USB 升级**。保持板端 USB 管理开启，输入有更新权限的 KVMPanel 账号和密码，再选择升级包。应用包使用 `.tar`，最大 256 MiB。系统包使用 `.kvs`，最大 1536 MiB。AUX-PWR / DBG 用于供电和调试。 [Debian 镜像](../../os/debian/README.md)

点击 **开始升级** 后，上位机经 HID 登录并申请一次性凭证。板端会暂时断开键鼠、音频、虚拟介质及其它普通 USB 功能，并在同一个物理接口重新枚举为 WinUSB 升级设备。若共享盘或虚拟介质仍在使用，先安全弹出并从 KVMPanel 收回再重试。Windows 核对连接达到 USB 2.0 High-Speed 且 Bulk IN、OUT 最大包均为 512 字节后开始传输。 [WinUSB 接口](https://learn.microsoft.com/en-us/windows-hardware/drivers/usbcon/using-winusb-api-to-communicate-with-a-usb-device)

窗口显示板端已确认的传输进度。数据分成 256 KiB 的块，每块校验 CRC32，坏块可重传，收完再核对整包 SHA-256。应用升级成功表示板端已验证新版本启动。若板端同时返回 STC 版本比较，窗口会显示系统预期版本和 STC 实际版本。系统升级成功后需另行重启以切换系统。

关闭窗口后可以从托盘返回查看进度。完成、取消或中断后，板端恢复普通 USB 功能，窗口等待同一 USB 接口的普通设备重新枚举。传输中断需重新开始。最后一块发出后若断开或停止等待，先核对板端升级结果再重试。

Windows x64 MSVC 构建和协议自测通过。模拟覆盖 HID 授权、虚拟介质占用、整包 SHA-256、数据块 CRC32 与重传、短尾块、STC 状态和传输中断。实际 WinUSB 绑定、High-Speed 吞吐及普通 USB 恢复待实板验证。

离线自测走下文的独立 `test.cmd`。 [自测入口](#ms-7e92-rev-2-bclk)

## USB Dashboard 卡片

上位机识别新版 USB 管理接口后发送卡片快照。配置事务优先，采集线程独立运行。副屏的播放操作经 kvmd 从同一 USB HID 通道交给上位机。

- **Codex**。用已登录的本机 Windows Codex 与 App Server 的 `account/rateLimits/read` 读取额度和 Unix 重置时间。默认查找本机安装，若有多个版本可设置 `KVMPANEL_CODEX_EXE` 为目标可执行文件绝对路径。 [Codex App Server](https://learn.chatgpt.com/docs/app-server#6-rate-limits-chatgpt)
- **Claude Code**。把官方 status line 收到的 JSON 转发给 `KVMPanelTelemetry.exe --claude-statusline`。这个入口只缓存额度字段到 `%LOCALAPPDATA%\KVMPanel\claude-quota.json`，无状态栏文本输出。有原有状态栏时把同一份输入再传给原命令，保留原显示。额度到期或取不到时显示缺值。[Claude Code status line](https://code.claude.com/docs/en/statusline#display-rate-limit-usage)
- **应用资源**。每秒按可执行文件归组，最多挑选 12 个应用覆盖各项排行。CPU 使用整机百分比，内存使用私有驻留字节，GPU 在可用时用进程 GPU Engine 计数器。I/O 是 Windows 进程读写总量的变化率，可能包含网络和设备 I/O。缺测保留空值，实际零照常展示。
- **本地 LLM**。每秒读本机 Basalt 的 `/health`，模型在线时再读 `/metrics` 和 `/slots`。地址默认 `http://127.0.0.1:8080`，可用 `KVMPANEL_LLM_URL` 改。区分服务离线、在线但没加载模型、加载中、休眠和模型在线。解码速度在生成时取实时值，否则取最近一次请求；预填速度在读提示时取实时值，否则取最近一次新读至少 512 个 token 的请求，和 Basalt 网页的算法一致。另带 60 秒解码曲线、单槽生成时的阶段文字（如 `writing a tool call: shell`）、历史最快解码、前 4 个 slot 的状态、解码速度（不在解码时取该 slot 上次请求）和上下文，以及专家驻留：显存、副卡、CPU 内存、SSD 各层占比，和每个专家所在的层与近期热度。加载耗时由上位机自己计时，从第一次看到加载中到第一次看到模型在线，精度约 1 秒；Basalt 不提供卸载进度，所以不做。服务离线时约 2 秒后才判为离线（Windows 连接被拒的重试）。设置窗口的 **Basalt 启动命令** 填副屏「Start Basalt」要运行的命令行。**浏览** 选 `.ps1` 时写成 `pwsh -NoProfile -ExecutionPolicy Bypass -File "…"`，选的是 `basalt-ctl.ps1` 时自动补 ` start`（该脚本用了 `??`，要 PowerShell 7）；`.cmd`、`.bat` 用 `cmd /c`。命令存在 `HKCU\Software\KVMPanel\Telemetry` 的 `BasaltStart`，无控制台窗口运行，30 秒内不重复；留空时副屏不显示启动按钮。Basalt 在线时上位机每秒另读 `/v1/models`，记住它配置的模型（最多 16 个，Basalt 不在线时保留上次的列表）。设置窗口的 **默认模型** 列出这些模型，每次展开时重读；第一项「Basalt 自己的默认模型」表示不指定。选择存在同一键的 `BasaltModel`。「Load model」向 Basalt 发 `POST /v1/load`，带 `{"model":默认模型}`；没选或 Basalt 列出的模型里没有它时发 `{}`，由 Basalt 加载它当前显示的模型。请求在单独线程里等待，不拖慢轮询。「Start Basalt」跑完启动命令后，上位机在 15 分钟内等 Basalt 应答且不在加载中，若这时显示的不是默认模型（或还没加载），就补发一次带默认模型的加载。非 lazy 的 Basalt 启动时会先自动加载配置里的第一个模型，所以默认模型不是第一个时会先加载第一个、再换成默认模型；想一步到位，把默认模型排在 Basalt 配置的第一位或让 Basalt 以 lazy 方式启动。卡片的 `next_model` 是按钮会拉起的模型：默认模型有效时为它，否则为 Basalt `/health` 显示的模型。两个按钮都只在上位机看到的状态仍是离线或未加载时执行。
- **媒体**。Windows 系统媒体会话提供标题、艺术家、进度、封面和控制。封面为小型 PNG，仅在曲目或封面变化及重连时传输。 [Windows 媒体会话](https://learn.microsoft.com/en-us/uwp/api/windows.media.control.globalsystemmediatransportcontrolssession)

Windows x64 的 MSVC 严格构建及现有主机通道自测通过。`test.cmd` 的 `local_llm_test.exe` 用夹具覆盖本地 LLM 各状态，`local_llm_test.exe --live` 打印当前 Basalt 生成的卡片（2026-12-08 本机实测 generating 和 idle，含专家驻留、阶段文字和 4 个 slot；端口不通时为 offline），`--action start` 在离线时启动了测试命令、在 Basalt 运行时不执行（改为读注册表 `BasaltStart` 后用临时测试命令复测了离线启动）。默认模型在 WSL 里的假 Basalt（两个模型、可模拟启动时先加载第一个）上验证：`--action load` 在默认模型为列出的 B 时发 `{"model":"Model B"}`，为未列出的模型或未设置时发 `{}`；`--action start 12` 先看到 Basalt 加载 A 约 3 秒，加载完后补发 `{"model":"Model B"}`，默认就是 A 时不再补发。`--action` 的第三个参数是发出请求后再观察的秒数。设置窗口里列表来自本机真实 Basalt，展开时会重读；真实 Basalt 上的多模型切换未测（本机只配了一个模型）。模拟测试覆盖 Codex RPC、Claude 状态行、进程合并、媒体缩略图、USB 分片和媒体指令去重。本机进程夹具确认 CPU、私有内存和 I/O 合并，PDH 返回 GPU 读数。物理 USB、真实订阅配额和播放器操作待联调。

## 直接采集的读数

| 来源 | 当前实现 |
| --- | --- |
| Windows | CPU 总负载与逻辑处理器负载、Windows 报告的频率、物理内存已用和总量、每张网卡链路及收发速率、磁盘读写与支持时的 NVMe 温度 |
| NVIDIA 驱动 NVAPI / NVML | 每张卡的核心温度、显存结温、频率、占用、显存用量、整卡功耗与生效功耗限制，以驱动返回的字段为准 |
| AMD 驱动 ADL | 每张 Radeon 的温度、核心热点、显存温度、时钟、占用、电压或板级功耗，以 ADL 实际支持的字段为准 |
| 已安装的 PawnIO 与官方签名 NVIDIA 模块 | Blackwell 核心热点，要求有权限访问驱动 |
| 已安装的 PawnIO 与官方签名 Ryzen 模块 | 已识别的 SMU 表提供时钟域、核心温度、电压、功耗与限值，以及 DRAM 实际读写带宽。读取硬件 P-state 状态得到每个物理核心的倍频 |
| 已运行的 InpOutx64 驱动与可选的 InpOutx64.dll | 支持的 Ryzen 桌面平台上，从 FCH 内部 PLL 读取 BCLK 设置 |
| 已安装的 PawnIO 与官方签名 SMBus 模块 | AMD PIIX4 / Intel I801 可访问的 SPD5118 温度、匹配 DDR5 PMIC 的告警、总功率及六路电压 |

采集器通过 Windows 和本机驱动获取读数。本轮读不到已识别或已上报的指标时，保留其 ID 并上报 `null`，副屏显示 `—`，恢复后自动更新。已确认移除的动态设备会从上报中退出。Intel GPU 深度指标仍待实现。 [采集范围](../../../docs/superpowers/specs/2026-11-23-pc-telemetry-design.md)

## CPU 和 DIMM 硬件读数

- 将官方 `RyzenSMU.bin`、`AMDFamily17.bin` 和对应芯片组的 `SmbusPIIX4.bin` 或 `SmbusI801.bin` 放在 EXE 同目录。用有权访问 PawnIO 的用户运行。AM5 的 PM 表按处理器及固件表版本识别，当前支持 9950X3D、9800X3D，并为 5600X 提供部分全局指标。9950X3D 本机探测通过，另两种 Ryzen 及 Intel SMBus 路径需要对应机器复测。 [PawnIO 官方模块](https://github.com/namazso/PawnIO.Modules/releases/tag/0.2.12) · [Granite Ridge 与 Vermeer 表](https://github.com/Kyworn/gnr-smu/blob/master/gnr_smu/profiles.py) · [倍频与供电数据参考](https://github.com/irusanov/ZenStates-Core/tree/master/Hardware)
- 9950X3D 实测 FCLK 2000 MHz、UCLK/MCLK 3000 MHz，读到 16 个物理核心的倍频、PPT 限值 200 W、TDC/EDC 限值 160/225 A，以及 VDD、SoC 和 Misc 电流。DDR5 Hub `0x51`、`0x53` 实测 40.75 °C、38.50 °C，两条 PMIC 的告警位均清零。DIMM 按 SMBus 地址标识。 [SPD5118 手册与实现](https://github.com/torvalds/linux/blob/v6.18/drivers/hwmon/spd5118.c) · [PMIC 状态寄存器](https://datasheet.lcsc.com/lcsc/2501201522_Richtek-Tech-RTQ5132GQWF-00W-220_C3249964.pdf)
- **BCLK** 随超频指标上报。将 Highrez 发行的 `InpOutx64.dll` 放在 EXE 同目录。采集器先检查已有的 `inpoutx64` 设备能否打开，再调用 DLL 读取 FCH 寄存器。支持 Vermeer、Raphael、Granite Ridge 桌面平台的内部时钟模式。每五秒刷新 PLL 设置。外部时钟、eCLK1 路由或驱动读数不可用时，BCLK 上报 `null`。9950X3D 搭配 B850M AORUS ELITE WIFI6E ICE 实测 100 MHz。其它主板与非默认频率待复测。 [寄存器解码参考](https://github.com/irusanov/ZenStates-Core/blob/869b7e82572337e5a673e92230edc92bddf0e44b/Hardware/Mmio.cs) · [Highrez DLL](https://www.highrez.co.uk/downloads/inpout32/)
- **DRAM 带宽**归入内存采集组。固件在 SMU PM 表里提供两个平均流量值，采集器将 GB/s 转换为 B/s 上报。对本机 HWiNFO 8.54-6090 的程序副本作静态反汇编，确认 `0x620105`、`0x620205` 表的读写偏移为 `0x180`、`0x184`，`0x380905` 为 `0x110`、`0x114`。采集器用已有的签名 PawnIO 模块读取 PM 表。开源 `ryzen_smu` 也从早期 Zen 的 PM 表读取类似的 UMC 数据，表布局随固件版本变化。 [HWiNFO 版本历史](https://www.hwinfo.com/version-history/) · [ryzen_smu 监控实现](https://github.com/leogx9r/ryzen_smu/blob/master/userspace/monitor_cpu.c)
- 9950X3D 本机验证了 `--once` 上报以及仅启用内存组的行为。约 480 MiB 的顺序读负载下，采集器读到约 64 GB/s，写入低于 1 GB/s。流式写负载下，采集器读到约 30 GB/s 写入，读取低于 1.1 GB/s。9800X3D 和 5600X 的表映射已静态核对，实机待测。
- PMIC 已启用 ADC 时，按共享 SMBus 锁读取功率和对应采样通道。总功率只在 PMIC 处于总功率模式时报告。电压轮询暂时切换 ADC 通道，等待转换后恢复并核对原值。常驻采集每秒轮换一条电压通道，`--once` 一次读完六条。两条 DIMM 实测 VIN 5.04 V、SWC 1.80 V，并通过加锁的 ADC 原值恢复检查。电压通道只对已验证的 `0x850d`、`0x8c8a` 厂商标识启用。 [PMIC5100 寄存器表](https://studylib.net/doc/28499813/pmic5100-jesd301-2)

## MS-7E92 Rev 2 BCLK

2026-12-07 起不再使用 SiTime BCLK 调频。代码保留，由 `host_agent.h` 的 `KVMPANEL_BCLK_CONTROL` 开关控制，默认 0。默认构建不启动 SiTime 监视，不显示 **BCLK 设置** 和托盘 BCLK 菜单，能力声明不含 `bclk`，`info` 也不附带 BCLK 状态。网页同时隐藏 **PC BCLK** 状态卡。上节的 FCH `cpu.bclk` 读数不受影响。需要恢复时用 `set CL=/DKVMPANEL_BCLK_CONTROL=1` 后再运行 `build.cmd`。下文记录开关打开时的行为。

SiTime SiT95951 后端根据 Windows 缓存的 SMBIOS 验证 MSI MS-7E92 和已核对的 5.A12 BIOS。Rev 1 的 RC26008A 使用同一板号和 SMBus 地址，SiTime 两个探测字节也只用于存在性判断，因此保留 BIOS 门槛。访问 EC 使用现有 PawnIO 和官方签名 `LpcIO.bin`。CMOS CA 的读取与 FCH 路由复核使用同目录的 `InpOutx64.dll` 和已可打开的 InpOut 设备。缺少后者时写入门槛保持关闭。 [Windows SMBIOS API](https://learn.microsoft.com/en-us/windows/win32/api/sysinfoapi/nf-sysinfoapi-getsystemfirmwaretable) · [PawnIO LPC 模块](https://github.com/namazso/PawnIO.Modules/blob/0.2.12/LpcIO.p) · [InpOut 接口](https://www.highrez.co.uk/downloads/inpout32/)

只读取 ID 和当前窗口时，D0/D1 是间接地址选择，SiTime 数据寄存器通过 D2 读取。CPU 窗口未选中时返回无读数。5.A12 的 Direct OC 选择值 `0xC8` 或 `0x88` 返回 `not_divider_mode`，界面留空 CPU 外频，手动和自动调频均拒绝写入。实板在 BIOS 102 MHz 时以 `0xC8` 读到 100 MHz 的分频图像，Direct OC 的累计偏移和触发来源仍待确认。设频要求 CMOS CA 的 bit3/bit4 和 FCH eCLK1 路由吻合。CPU 设频按 MSI Center 2.0.76.0 的 `0020 → 001B–001E → 0020/0023` 顺序编程，并先确认 `0020` 的 CPU 选择值生效，再写分频。每步比对完整分频字。失败后在总线可访问且芯片身份与路由仍有效时尝试恢复起始分频字。实际输出频率需另行测量。ISA、SMBus 和 MSI EC 三把具名锁涵盖每次读或写步骤。未使用这些锁的采集器和 Direct OC 排针可能影响结果。

从托盘或遥测设置打开 **BCLK 设置**。启动只读监视后，Windows 在后台读取芯片探测字节、eCLK 状态和 CPU 分频，显示 SiTime 与现有 FCH 读数，二者都有效时标出是否相差超过 0.10 MHz。FCH 读数只在使用内部 PLL 时有效，外部时钟下显示 `—`。程序启动时关闭 SiTime 监视、调节和自动模式。开启 **允许调节 BCLK** 后点 **保存设置** 并确认授权，再输入目标并点 **应用目标频率**。上下限默认 95.00–105.00 MHz，渐变默认每步 0.10 MHz，步间隔默认 100 ms，另有 MSI 事务内的 50 ms 等待。取消渐变可直接写目标。托盘支持按所设步长加减和回到 100 MHz，手动请求停止自动切档。

自动模式有基础、中、高三档，用 `cpu.load`、`cpu.tctl` 和 `cpu.ppt`。启用 CPU 和超频采集组，采样间隔需短于 6 秒。负载滞回和最短驻留约束正常切档。超过温度或功耗门槛、遥测缺失或过期时直接请求基础档。冷却后按低于门槛 3 °C 和 5 W 的条件解除保护。分频读回异常时尝试回基础档并关闭自动模式。检测到 Direct OC 时直接关闭自动模式。回滚未确认时撤销调节授权。**急停并撤销授权** 取消余下渐变，已开始修改的事务会尝试恢复到它的起点。调节结果写到当前用户的 `%LOCALAPPDATA%\KVMPanel\BCLK.log`，含 UTC 时间、目标、分频读回、EC 状态和回滚结果。配置信息会保存，写入授权和自动开关在每次启动时清除。

启动 Windows 只读监视后，在网页 **设置 → 副屏 → PC BCLK** 手动读取缓存，或用 MCP `host_info` 查看 `structuredContent.bclk`。网页需 `panel` 权限，MCP 需 `observe` 权限。HID 状态读取不会启动 Windows 的探测。远程写入等跨端取消和急停传递完成再接入。 [HID 主机端协议](../api/host-agent.md)

`test.cmd` 单独构建并运行模拟 EC 程序和原有 HID、WinUSB 登录及数据传输夹具。EC 模拟覆盖板型、编码、完整封包、超时、状态错误、频率门槛、读回、回滚、渐变和自动档位逻辑。测试程序没有遥测主程序入口。在 x64 Native Tools 命令行从仓库根目录运行。

```bat
software\app\pc-telemetry\test.cmd
```

实机首次验证待用户单独授权。先在写入关闭时启动只读监视，核对 SMBIOS、两字节探测结果、CMOS 与 FCH 路由、EC BAR 可访问性和当前分频。核对 BIOS 已设 eCLK1 后，暂停 MSI Center、HWiNFO 等工具，用单次小步（例如当前值加 0.10 MHz）核对读回和独立的有效频率观测，再回到初始值。之后依次测小范围渐变、与 HWiNFO 并发、温度与负载回退和自动模式。5.A12 的 CMOS/EC/PLL 行为和实际频率输出均待实机验证。

## GPU 核心热点和显存结温

- **显存结温**是显存自己的传感器。RTX 5090 走驱动 NVAPI 温度通道 2，原始值除以 256 得到摄氏度，本机普通权限实测 40 °C。Blackwell 的通道 1 是核心温度。 [NVAPI 实测与实现参考](https://github.com/GDuqueB/FanControl-Nvidia-Thermals/blob/main/docs/INVESTIGACION-NVAPI-RTX5090.md) · [分代通道映射](https://github.com/LibreHardwareMonitor/LibreHardwareMonitor/blob/master/LibreHardwareMonitorLib/Hardware/Gpu/NvidiaGpu.cs)
- **核心热点**是 GPU 芯片内部的最高有效测点。AMD ADL 和支持的旧 NVIDIA NVAPI 卡直接读取各自的热点。RTX 50 使用现有 PawnIO 读取有效的芯片温度通道并取最大值。将官方发布包里的签名模块 `Nvidia.bin` 放到 EXE 同目录，并以有权访问 PawnIO 的账户运行采集器。本机普通权限打开驱动返回 `0x80070005`，管理员权限复测在 RTX 5090 同时读到核心温度 29 °C、核心热点 31.1875 °C、显存结温 40 °C。 [签名模块发布包](https://github.com/namazso/PawnIO.Modules/releases/tag/0.2.12) · [温度模块源码](https://github.com/namazso/PawnIO.Modules/blob/0.2.12/Nvidia.p)

## USB 与 Panel

自动查找默认 VID/PID 的 KVMPanel 厂商 HID 集合，使用 64 字节 Output report 3。每个报告可包含多条 ASCII `指标ID=值`，以换行隔开。缺值用 `指标ID=null`，`--once` 也使用 JSON `null`。`!会话:采样毫秒` 心跳可在低采样频率下保持连接，`:设备ID=名称` 携带可读设备名。Windows 调整设置时开始新会话，板端清理上次的指标。需要本仓库新版 `kvmd` 才能接收批量和动态设备字段。物理 USB 的持续吞吐和热插拔尚待实板验证。 [板端接口](../ipkvm/README.md#副屏与遥测)

## MCP 主机端通道

报告 4 使用异步 HID 读取。遥测、能力声明和主机端回复均由同一线程通过报告 3 写入。收到请求后暂停遥测，按序等待每片应答，完成或超时后恢复。旧 HID 描述符仍支持原有遥测。主动控制台中的采集器优先使用 HID，如果只有后台采集器，它仍可维持遥测并拒绝剪贴板读取。 [HID 协议](../api/host-agent.md)

- **KVM 采集的显示器**默认跟随主显示器。手动选择时保存显示器接口标识，断开后临时回退到主显示器。`info` 使用实际像素布局，光标在采集画面外时返回 `null`。
- **允许 KVM 读取剪贴板**默认关闭，保存于当前 Windows 用户设置。开启后只读当前活动且已解锁的本地会话，锁屏、安全桌面、屏保和后台会话拒绝读取。剪贴板内容按 UTF-8 字符边界截断，完整 JSON 包含转义在内最多 16 KiB。 [Windows 会话状态](https://learn.microsoft.com/en-us/windows/win32/api/wtsapi32/ns-wtsapi32-wtsinfoex_level1_w)
- 收回共享盘时，采集器先核对存储 LUN 与 HID 的 USB 父设备为同一实例，再核对 LUN 2。锁定并刷新该磁盘的 Windows 卷，随后卸载这些卷并弹出该 LUN 的介质。目标不唯一、权限不足、卷繁忙或驱动拒绝时，板端按确认令牌流程处理。 [LUN 查询](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ntddscsi/ni-ntddscsi-ioctl_scsi_get_address) · [卷锁定](https://learn.microsoft.com/en-us/windows/win32/api/winioctl/ni-winioctl-fsctl_lock_volume) · [介质弹出](https://learn.microsoft.com/en-us/windows-hardware/drivers/storage/general-storage-io-control-codes)

Windows x64 使用 MSVC `/W4 /WX` 构建通过。独立 `test.cmd` 用夹具验证实际报告解析、序号和分片重组、`info`、BCLK 缓存、剪贴板权限及 Unicode、16 KiB 截断和 `eject` 回复。USB 双向吞吐、显示器坐标和 Windows 对实际共享 LUN 的弹出仍待实板验证。 [自测入口](#ms-7e92-rev-2-bclk)
