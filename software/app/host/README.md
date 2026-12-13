# KVMPanel Windows 上位机

C#/.NET 10 x64 应用，2026-12-08 起替代原来的 C 版遥测采集器（`software/app/pc-telemetry/`，源码留在 Git 历史）。

由两个程序组成：

- **`KVMPanel.Host.exe`（后台）**：负责采样、USB、副屏卡片、板端设置、USB 升级和托盘图标。
  - 采样间隔默认 1000 毫秒，可设 250–60000 毫秒。
  - 采样线程与 USB 发送互相独立；USB 带宽不足时，只发最新的完整采样结果。
- **`KVMPanel.App.exe`（设置窗口）**：WinUI 3 单窗口，经本机命名管道与后台通信。界面风格和部分代码来自 Fantec（MIT），见 [第三方声明](THIRD-PARTY-NOTICES.md)。

设置保存在当前用户注册表 `HKCU\Software\KVMPanel\Telemetry`，值名与 C 版相同，从 C 版切换过来不用重新设置。设计见 [C# 重写设计](../../../docs/superpowers/specs/2026-12-08-host-csharp-rewrite-design.md)。

## 组成

| 项目 | 内容 |
| --- | --- |
| `src/KVMPanel.Host.Contracts` | 管道协议的消息和数据类型（Host 和窗口共用）；Basalt 启动命令规则；板端设置表单的规则（`Board/`） |
| `src/KVMPanel.Host.Core` | 后台逻辑：`Telemetry` 传感器，`Usb` 链路与板端，`Services` 本地 LLM / AI 配额 / 媒体，`Bclk`，`Settings`，`Pipe` |
| `src/KVMPanel.Host` | `KVMPanel.Host.exe`：单实例、托盘、命名管道服务、采样线程 |
| `src/KVMPanel.App` | `KVMPanel.App.exe`：设置窗口 |
| `tests/KVMPanel.Host.Tests` | xUnit 测试，含从 C 版移植的全部夹具 |
| `assets` | 应用图标。改了 `kvmpanel.svg` 或 `kvmpanel-small.svg` 后运行 `python software/app/host/assets/render_icon.py software/app/host/assets build/icon` 重新生成 |

## 构建、测试与发布

需要 .NET SDK 10.0.404（见 `global.json`）。AOT 发布还需要 Visual Studio 的 C++ 工具。若链接时报找不到 `vswhere`，把 `C:\Program Files (x86)\Microsoft Visual Studio\Installer` 加进 `PATH`。

```powershell
cd software\app\host
dotnet build KVMPanel.Host.slnx
dotnet test KVMPanel.Host.slnx
dotnet publish src\KVMPanel.Host -c Release -r win-x64 -o ..\..\..\build\host
dotnet publish src\KVMPanel.App -c Release -r win-x64 -o ..\..\..\build\host
```

两个程序发布到同一目录。托盘的「Open KVMPanel」和窗口在后台未运行时的自动启动，都按同目录查找对方。

实机测试默认跳过，设 `KVMPANEL_LIVE=1` 后才运行，且只做只读操作：
- 传感器：与旧 exe 对照 `--once` 输出。
- 本地 LLM：读本机 Basalt 的卡片，不发启动或加载请求。
- BCLK：只读 Windows 缓存的 SMBIOS 板型。

PawnIO 模块（`RyzenSMU.bin`、`AMDFamily17.bin`、`SmbusPIIX4.bin`、`SmbusI801.bin`、`Nvidia.bin`、`LpcIO.bin`）和 `InpOutx64.dll` 不在仓库里。需要时放在 `KVMPanel.Host.exe` 同目录。

## 运行

| 命令行 | 作用 |
| --- | --- |
| `KVMPanel.Host.exe` | 启动后台并打开设置窗口；后台已在运行时只打开窗口 |
| `KVMPanel.Host.exe --tray` | 只开托盘，用于开机自启。原来自启的若是 `KVMPanelTelemetry.exe --tray`，换成这一条 |
| `KVMPanel.Host.exe --once` | 只读探测，JSON 写到标准输出，格式与 C 版逐字节相同 |
| `KVMPanel.Host.exe --claude-statusline` | Claude Code 状态行入口，见下文「USB Dashboard 卡片」 |
| `KVMPanel.App.exe --demo` | 用内置的假后台打开窗口，没有板子时看界面 |
| `KVMPanel.App.exe --demo --shots <目录>` | 把每一页存成 PNG 后退出 |

单实例沿用 C 版的互斥体 `Local\KVMPanelTelemetry`，新旧程序不会同时占用 USB。

**托盘**：
- 双击或菜单「Open KVMPanel」打开设置窗口。
- 菜单「Exit」结束后台。
- 鼠标悬停提示采集项数和 USB 连接状态。

**设置窗口**界面文字为英文（2026-12-12 起），左侧依次为：

| 页面 | 内容 |
| --- | --- |
| Overview（概览） | 一列通栏卡片：连接、采样、Basalt、AI 用量；BCLK 编入时另有 BCLK |
| Capture（采集） | 采样间隔、指标组、剪贴板 |
| Basalt | 启动命令、默认模型 |
| KVMPanel | 板端设置，打开即经 USB 读取，不登录 |
| Update（升级） | USB 升级 |
| BCLK | 只在编入 BCLK 控制时出现 |
| About（关于） | 版本；退出后台 |

只读探测示例：

```powershell
Start-Process .\build\host\KVMPanel.Host.exe -ArgumentList '--once' -Wait -RedirectStandardOutput .\build\host\probe.json
Get-Content .\build\host\probe.json -Raw | ConvertFrom-Json
```

## 窗口与后台的管道

- 管道名 `kvmpanel-host-v1`，只允许当前用户、SYSTEM 和管理员连接。
- 一行一个 UTF-8 JSON 对象：
  - 请求 `{"id","method","params"}`，回复 `{"id","ok","result","error","message"}`。`message` 是给用户看的英文。
  - 事件：`status` 每秒一次，连上时先发一次；升级期间进度变化时发 `update`。
- 方法列表见设计文档的「进程间协议」。
- 管道里没有板端账号、密码或令牌：USB 连接的电脑不用登录板端。

## USB 配置 KVMPanel

**设置**：
- 窗口的 **KVMPanel** 页打开时直接经 USB 读取板端设置，不需要登录。板端信任接在 USB 上的这台电脑，原因和原令牌守护的权限见 [板端契约](../api/host-agent.md#Windows-上位机-usb-配置)。旧版板端仍要求登录，这时页面提示先升级板端软件。
- 可改的设置与板端是同一套：亮度、方向、息屏、告警阈值、指标、机箱按键快捷键（上下同按、上下同按 2 秒）、KVM、USB 功能。
- **Save settings** 只提交改动过的字段，删除的告警阈值以 `null` 提交。
- USB 功能改完后点 **Apply USB**。后台会等板端重新枚举、重新连接，再读回生效配置。
- 遥测采集可以单独关闭，管理通道仍走 USB。 [板端契约](../api/host-agent.md#Windows-上位机-usb-配置)

**麦克风阵列分组**：
- 控件：
  - **Directional**（指向性）、**Adaptive noise reduction**（自适应降噪）两个开关。
  - **Noise reduction strength** 滑条：0–100，拖动时按 5 对齐，旁边显示当前数值。
  - **Microphone layout** 下拉框：**4 Key mics** 或 **3 Key mics + reference mic**。
  - **Post-filter** 下拉框：**Wiener (default)** 或 **GTCRN neural network**。
- 控件之间的联动：
  - 未启用指向性时，降噪选项和后滤波不可用。
  - 启用自适应降噪时，强度滑条不可用，数值显示为 **Auto NN**。NN 取板端 `microphone_report` 回报的实际生效强度。
- 板端能力不足时：
  - 板端 DSP 固件无法运行阵列音频路径时只输出原始音频，`microphone_report` 回报 `raw_only`，分组旁显示 **Board supports raw audio only**。
  - 板端固件不含 GTCRN 时，`postfilter_supported` 为 `false`，后滤波不可用，旁边显示 **Board firmware has no GTCRN**。
- GTCRN 与 Wiener 的取舍：GTCRN 在合成场景里保留的语音更多，但 DSP 负载约为 Wiener 的 3 倍。真实噪声下的效果待实板比较。
- 保存只提交改动过的麦克风字段。

**麦克风配置必须与板上实际贴的件一致**：Key 板 U1 和 Core 板 U6（参考麦）共用一个时隙，两者只贴一颗。贴 U1 选 **4 Key mics**，贴 U6 选 **3 Key mics + reference mic**。选错时指向性会对错麦克风的位置，效果明显变差。某一路没有信号时，指向性输出几乎没声音，原始音频不受影响。

## Download/COMM USB 升级

**准备**：
- 把 Windows PC 接到板上的 **Download/COMM** 数据口，在窗口的 **Update** 页操作。AUX-PWR / DBG 口只用于供电和调试。
- 保持板端 USB 管理开启，选择升级包即可，不需要账号密码：

| 包类型 | 格式 | 大小上限 |
| --- | --- | --- |
| 应用包 | `.tar` | 256 MiB |
| 系统包 | `.kvs` | 1536 MiB |

[Debian 镜像](../../os/debian/README.md)

**开始升级后**：
1. 后台经 HID 申请一次性凭证（不登录）。WinUSB 维护设备只认这个凭证。
2. 板端暂时断开键鼠、音频、虚拟介质及其它普通 USB 功能，在同一个物理接口重新枚举为 WinUSB 升级设备。若共享盘或虚拟介质仍在使用，先安全弹出并从 KVMPanel 收回，再重试。
3. Windows 核对连接为 USB 2.0 High-Speed，且 Bulk IN、OUT 最大包均为 512 字节，然后开始传输。 [WinUSB 接口](https://learn.microsoft.com/en-us/windows-hardware/drivers/usbcon/using-winusb-api-to-communicate-with-a-usb-device)

**传输与结果**：
- 页面显示板端已确认的传输进度。
- 数据分成 256 KiB 的块，每块校验 CRC32，坏块可重传，收完再核对整包 SHA-256。
- 应用升级成功，表示板端已验证新版本启动。
- 板端同时返回 STC 版本比较时，页面会显示系统预期版本和 STC 实际版本。
- 系统升级成功后，需另行重启才会切换系统。

**中断与恢复**：
- 关掉窗口不影响升级，后台继续执行，重新打开窗口可以接着看进度。
- 完成、取消或中断后，板端恢复普通 USB 功能，后台等同一 USB 接口重新枚举为普通设备。
- 传输中断需重新开始。若最后一块已发出后才断开或停止等待，先核对板端升级结果再重试。

**验证状态**：
- 已在模拟中验证（C 版夹具 `usb_update_test`、`companion_update_test` 已移植为 xUnit，2026-12-12 改为免登录的单次申请）：HID 申请、虚拟介质占用、整包 SHA-256、数据块 CRC32 与重传、短尾块、STC 状态、传输中断。
- 待实板验证：实际 WinUSB 绑定、High-Speed 吞吐、普通 USB 恢复。

## USB Dashboard 卡片

后台识别到新版 USB 管理接口后，发送卡片快照。配置事务优先，采集线程独立运行。副屏上的播放操作经 kvmd 走同一 USB HID 通道交给后台。各卡片的数据来源：

- **Codex**：
  - 用本机已登录的 Windows Codex，通过 App Server 的 `account/rateLimits/read` 读取额度和 Unix 重置时间。
  - 默认查找本机安装。有多个版本时，可设 `KVMPANEL_CODEX_EXE` 为目标可执行文件的绝对路径。 [Codex App Server](https://learn.chatgpt.com/docs/app-server#6-rate-limits-chatgpt)
- **Claude Code**：
  - 把官方 status line 收到的 JSON 转发给 `KVMPanel.Host.exe --claude-statusline`。
  - 这个入口只把额度字段缓存到 `%LOCALAPPDATA%\KVMPanel\claude-quota.json`，不输出状态栏文本。
  - 原来已有状态栏命令时，把同一份输入再传给原命令，保留原显示。
  - 额度到期或取不到时显示缺值。 [Claude Code status line](https://code.claude.com/docs/en/statusline#display-rate-limit-usage)
- **应用资源**：
  - 每秒按可执行文件归组，最多挑 24 个应用，覆盖各项排行。
  - CPU 用整机百分比，内存用私有驻留字节，GPU 在可用时用进程 GPU Engine 计数器。
  - I/O 是 Windows 进程读写总量的变化率，可能包含网络和设备 I/O。
  - 缺测保留空值；实际为零照常显示。
- **本地 LLM**：见下文「本地 LLM 卡片」。
- **媒体**：
  - Windows 系统媒体会话提供标题、艺术家、进度、封面和播放控制。
  - 封面重新编码为长边不超过 256 的 baseline JPEG，最大 24 KiB，只在曲目或封面变化、以及重新连接时传输。超出时依次缩小长边、降低质量，不放大小图。
  - 带封面的 `dashboard.publish` 可超过 16 KiB，请求上限 48 KiB，等待时间放宽到 10 秒。发布失败后同一曲目不再重发封面，避免旧版 `kvmd` 每秒都做一次长时间的失败传输。 [Dashboard 数据](../api/host-agent.md#dashboard-数据) · [Windows 媒体会话](https://learn.microsoft.com/en-us/uwp/api/windows.media.control.globalsystemmediatransportcontrolssession)

**验证状态**：
- C 版的夹具已移植为 xUnit 测试，覆盖：
  - 本地 LLM 卡片：状态、slot、专家、`next_model`、`can_start`、`load_s`。
  - Codex RPC、Claude 状态行、媒体缩略图。
- 新增模拟板端测试，覆盖 `dashboard.publish` 回复里的媒体和 LLM 指令按 ID 只执行一次。
- 待联调：物理 USB、真实订阅配额、播放器操作、真实 Basalt 上的多模型切换。

### 本地 LLM 卡片

**轮询**：
- 每秒读本机 Basalt 的 `/health`；模型在线时再读 `/metrics` 和 `/slots`。
- 地址默认 `http://127.0.0.1:8080`，可用 `KVMPANEL_LLM_URL` 修改。

**卡片区分的状态**：服务离线、在线但未加载模型、加载中、休眠、模型在线。

**卡片内容**：
- **解码速度**：生成时取实时值，否则取最近一次请求。
- **预填速度**：读提示时取实时值，否则取最近一次新读至少 512 个 token 的请求。算法与 Basalt 网页一致。
- **其他字段**：
  - 60 秒解码曲线。
  - 单槽生成时的阶段文字，如 `writing a tool call: shell`。
  - 历史最快解码速度。
  - 前 4 个 slot 的状态、解码速度和上下文。不在解码的 slot 显示上次请求的速度。
  - 专家驻留：显存、副卡、CPU 内存、SSD 各层的占比，以及每个专家所在的层和近期热度。
- **加载耗时**：由后台自己计时，从第一次看到「加载中」到第一次看到「模型在线」，精度约 1 秒。
- **卸载进度**：Basalt 不提供，所以不显示。

**副屏的两个按钮**：两个按钮都只在后台看到的状态仍是「离线」或「未加载」时才执行。
- **Start Basalt**：
  - 运行窗口 **Basalt** 页的 **Start command**（启动命令）。
  - **Browse…** 选文件时，命令自动写成：

    | 选中的文件 | 写入的命令 |
    | --- | --- |
    | `.ps1` | `pwsh -NoProfile -ExecutionPolicy Bypass -File "…"` |
    | `basalt-ctl.ps1` | 同上，末尾自动补 ` start`（该脚本用到 `??`，需要 PowerShell 7） |
    | `.cmd`、`.bat` | `cmd /c "…"` |

  - 命令保存为注册表值 `BasaltStart`。运行时不弹控制台窗口，30 秒内不重复运行。
  - 命令留空时，副屏不显示启动按钮。
- **Load model**：
  - 向 Basalt 发 `POST /v1/load`，带 `{"model":默认模型}`。
  - 没选默认模型，或 Basalt 列出的模型里没有它时，发 `{}`，由 Basalt 加载它当前显示的模型。
  - 请求在单独线程里等待，不拖慢轮询。

**默认模型**：
- Basalt 在线时，后台每秒另读 `/v1/models`，记住它配置的模型。最多 16 个；Basalt 不在线时保留上次的列表。
- **Basalt** 页的 **Default model** 列出这些模型，每次打开该页时重读。第一项「(Basalt's own default)」表示不指定。
- 选择保存为注册表值 `BasaltModel`。

**Start 之后补换默认模型**：
- 跑完启动命令后，后台在 15 分钟内等 Basalt 应答且不在加载中。若这时 Basalt 显示的不是默认模型（或还没加载），补发一次带默认模型的加载。
- 非 lazy 的 Basalt 启动时会先自动加载配置里的第一个模型。默认模型不是第一个时，会先加载第一个，再换成默认模型。
- 想一步到位：把默认模型排在 Basalt 配置的第一位，或让 Basalt 以 lazy 方式启动。

**`next_model` 字段**：卡片的 `next_model` 是按钮会拉起的模型。默认模型有效时为它，否则为 Basalt `/health` 显示的模型。

## 直接采集的读数

| 来源 | 当前实现 |
| --- | --- |
| Windows | CPU 总负载与逻辑处理器负载、Windows 报告的频率、物理内存已用和总量、每张网卡的链路及收发速率、磁盘读写，以及支持时的 NVMe 温度 |
| NVIDIA 驱动 NVAPI / NVML | 每张卡的核心温度、显存结温、频率、占用、显存用量、整卡功耗与生效功耗限制，以驱动返回的字段为准 |
| AMD 驱动 ADL | 每张 Radeon 的温度、核心热点、显存温度、时钟、占用、电压或板级功耗，以 ADL 实际支持的字段为准 |
| 已安装的 PawnIO 与官方签名 NVIDIA 模块 | Blackwell 核心热点，要求有权限访问驱动 |
| 已安装的 PawnIO 与官方签名 Ryzen 模块 | 已识别的 SMU 表提供时钟域、核心温度、电压、功耗与限值，以及 DRAM 实际读写带宽；读取硬件 P-state 状态得到每个物理核心的倍频 |
| 已运行的 InpOutx64 驱动与可选的 InpOutx64.dll | 支持的 Ryzen 桌面平台上，从 FCH 内部 PLL 读取 BCLK 设置 |
| 已安装的 PawnIO 与官方签名 SMBus 模块 | AMD PIIX4 / Intel I801 可访问的 SPD5118 温度、匹配 DDR5 PMIC 的告警、总功率及六路电压 |

**缺值与设备变化**：
- 读数都通过 Windows 和本机驱动获取。
- 本轮读不到已识别或已上报的指标时，保留其 ID 并上报 `null`，副屏显示 `—`，恢复后自动更新。
- 已确认移除的动态设备会从上报中退出。
- Intel GPU 深度指标仍待实现。 [采集范围](../../../docs/superpowers/specs/2026-11-23-pc-telemetry-design.md)

**与 C 版的对照（2026-12-08，本机，非管理员）**：
- `--once` 两边都是 333 个指标，ID、顺序和标签完全相同，温度和时钟在容差内。
- 掩掉数值后，两份输出逐字节相同。
- 需要管理员或 PawnIO 权限的路径，只用单元测试和模拟 SMBus 验证过，未做提权实机对照：Ryzen PM 表、DDR5 SPD/PMIC、Blackwell 热点、InpOut 读 FCH BCLK。

下面两节的实测数据来自 C 版。

## CPU 和 DIMM 硬件读数

**模块与运行条件**：
- 把官方 `RyzenSMU.bin`、`AMDFamily17.bin`，以及对应芯片组的 `SmbusPIIX4.bin` 或 `SmbusI801.bin`，放在 EXE 同目录。
- 用有权访问 PawnIO 的用户运行。

**PM 表支持范围**：
- AM5 的 PM 表按处理器及固件表版本识别。
- 已支持 9950X3D、9800X3D；5600X 只支持部分全局指标。
- 9950X3D 本机探测通过；另两种 Ryzen 和 Intel SMBus 路径需要在对应机器上复测。

[PawnIO 官方模块](https://github.com/namazso/PawnIO.Modules/releases/tag/0.2.12) · [Granite Ridge 与 Vermeer 表](https://github.com/Kyworn/gnr-smu/blob/master/gnr_smu/profiles.py) · [倍频与供电数据参考](https://github.com/irusanov/ZenStates-Core/tree/master/Hardware)

**9950X3D 实测**：
- 频率：FCLK 2000 MHz，UCLK/MCLK 3000 MHz。
- 读到 16 个物理核心的倍频。
- 限值：PPT 200 W，TDC/EDC 160/225 A。
- 读到 VDD、SoC 和 Misc 电流。
- DDR5 Hub `0x51`、`0x53` 分别为 40.75 °C、38.50 °C；两条 PMIC 的告警位均已清零。DIMM 按 SMBus 地址标识。

[SPD5118 手册与实现](https://github.com/torvalds/linux/blob/v6.18/drivers/hwmon/spd5118.c) · [PMIC 状态寄存器](https://datasheet.lcsc.com/lcsc/2501201522_Richtek-Tech-RTQ5132GQWF-00W-220_C3249964.pdf)

### BCLK 读数（FCH）

- **读取方式**：
  - 随超频指标上报。把 Highrez 发行的 `InpOutx64.dll` 放在 EXE 同目录。
  - 后台先检查已有的 `inpoutx64` 设备能否打开，再调用 DLL 读取 FCH 寄存器。
  - 每 5 秒刷新一次 PLL 设置。
- **支持范围**：Vermeer、Raphael、Granite Ridge 桌面平台的内部时钟模式。外部时钟、eCLK1 路由，或驱动读数不可用时，BCLK 上报 `null`。
- **实测**：9950X3D + B850M AORUS ELITE WIFI6E ICE 读到 100 MHz。其它主板和非默认频率待复测。

[寄存器解码参考](https://github.com/irusanov/ZenStates-Core/blob/869b7e82572337e5a673e92230edc92bddf0e44b/Hardware/Mmio.cs) · [Highrez DLL](https://www.highrez.co.uk/downloads/inpout32/)

### DRAM 带宽

- **来源**：
  - 归入内存采集组。固件在 SMU PM 表里提供两个平均流量值，后台把 GB/s 换算成 B/s 上报，用已有的签名 PawnIO 模块读取 PM 表。
  - 偏移的确认方法：对本机 HWiNFO 8.54-6090 的程序副本做静态反汇编。

    | PM 表版本 | 读偏移 | 写偏移 |
    | --- | --- | --- |
    | `0x620105`、`0x620205` | `0x180` | `0x184` |
    | `0x380905` | `0x110` | `0x114` |

  - 开源 `ryzen_smu` 也从早期 Zen 的 PM 表读取类似的 UMC 数据；表布局随固件版本变化。

  [HWiNFO 版本历史](https://www.hwinfo.com/version-history/) · [ryzen_smu 监控实现](https://github.com/leogx9r/ryzen_smu/blob/master/userspace/monitor_cpu.c)
- **9950X3D 实测**：
  - 验证了 `--once` 上报，以及只启用内存组时的行为。
  - 约 480 MiB 的顺序读负载下：读约 64 GB/s，写低于 1 GB/s。
  - 流式写负载下：写约 30 GB/s，读低于 1.1 GB/s。
- 9800X3D 和 5600X 的表映射已静态核对，实机待测。

### PMIC 功率与电压

- **读取条件**：
  - PMIC 已启用 ADC 时，持有共享 SMBus 锁读取功率和对应采样通道。
  - 总功率只在 PMIC 处于总功率模式时上报。
  - 电压通道只对已验证的厂商标识 `0x850d`、`0x8c8a` 启用。
- **电压轮询**：
  - 读电压要临时切换 ADC 通道，等转换完成后恢复，并核对恢复后的值。
  - 常驻采集每秒轮换一条电压通道，`--once` 一次读完六条。
- **实测**：两条 DIMM 读到 VIN 5.04 V、SWC 1.80 V，并通过了加锁的 ADC 原值恢复检查。

[PMIC5100 寄存器表](https://studylib.net/doc/28499813/pmic5100-jesd301-2)

## MS-7E92 Rev 2 BCLK

SiTime BCLK 调频默认不编译：2026-12-07 起不再使用。代码保留在 `Core/Bclk`，只有用 `-p:KVMPanelBclkControl=true` 构建 `KVMPanel.Host` 才会编入。

**默认构建不编入时**：
- 不启动 SiTime 监视。
- 窗口不显示 BCLK 页，托盘没有 BCLK 菜单。
- 能力声明不含 `bclk`，`info` 也不附带 BCLK 状态。网页同时隐藏 **PC BCLK** 状态卡。
- 上一节的 FCH `cpu.bclk` 读数不受影响。

下文记录编入后的行为。

**板型与访问通道**：
- SiTime SiT95951 后端根据 Windows 缓存的 SMBIOS 验证 MSI MS-7E92 和已核对的 5.A12 BIOS。
- 保留 BIOS 门槛的原因：Rev 1 的 RC26008A 使用同一板号和 SMBus 地址，SiTime 的两个探测字节也只用于判断芯片是否存在。
- 访问 EC：使用现有 PawnIO 和官方签名的 `LpcIO.bin`。
- 读 CMOS CA、复核 FCH 路由：使用同目录的 `InpOutx64.dll` 和已可打开的 InpOut 设备。缺少后者时，写入门槛保持关闭。

[Windows SMBIOS API](https://learn.microsoft.com/en-us/windows/win32/api/sysinfoapi/nf-sysinfoapi-getsystemfirmwaretable) · [PawnIO LPC 模块](https://github.com/namazso/PawnIO.Modules/blob/0.2.12/LpcIO.p) · [InpOut 接口](https://www.highrez.co.uk/downloads/inpout32/)

**读取**：
- 只读取 ID 和当前窗口时，D0/D1 是间接地址选择，SiTime 数据寄存器通过 D2 读取。CPU 窗口未选中时返回无读数。
- **Direct OC**：5.A12 的选择值为 `0xC8` 或 `0x88` 时返回 `not_divider_mode`，界面留空 CPU 外频，手动和自动调频都拒绝写入。
  - 实板在 BIOS 设 102 MHz 时，以 `0xC8` 读到 100 MHz 的分频图像。
  - Direct OC 的累计偏移和触发来源仍待确认。

**写入**：
- **前提**：CMOS CA 的 bit3/bit4 与 FCH eCLK1 路由吻合。
- **编程顺序**：
  - CPU 设频按 MSI Center 2.0.76.0 的 `0020 → 001B–001E → 0020/0023` 顺序编程。
  - 先确认 `0020` 的 CPU 选择值已生效，再写分频。
  - 每一步都比对完整的分频字。
- **失败恢复**：总线仍可访问、芯片身份与路由仍有效时，尝试恢复到起始分频字。
- 实际输出频率需另行测量。
- **锁**：
  - ISA、SMBus 和 MSI EC 三把具名锁覆盖每一次读或写步骤。
  - 不使用这些锁的其它采集器，以及 Direct OC 排针，可能影响结果。

**窗口与托盘操作**：
1. 在窗口的 **BCLK** 页点 **Start read-only monitor**，启动只读监视。
   - 后台读取芯片探测字节、eCLK 状态和 CPU 分频，显示 SiTime 与现有 FCH 读数。两者都有效时，标出是否相差超过 0.10 MHz。
   - FCH 读数只在使用内部 PLL 时有效，外部时钟下显示 `—`。
2. 打开 **Allow BCLK adjustment**，保存设置并确认授权。
3. 输入目标频率并应用。

- **程序启动时**：SiTime 监视、调节和自动模式都关闭。
- **默认参数**：

  | 参数 | 默认值 |
  | --- | --- |
  | 上下限 | 95.00–105.00 MHz |
  | 渐变步长 | 每步 0.10 MHz |
  | 步间隔 | 100 ms，另有 MSI 事务内的 50 ms 等待 |

  取消渐变时直接写入目标值。
- **托盘快捷项**：按所设步长加减、回到 100 MHz、急停。手动请求会停止自动切档。

**自动模式**：
- 有基础、中、高三档，依据 `cpu.load`、`cpu.tctl` 和 `cpu.ppt`。
- 需要启用 CPU 和超频采集组，采样间隔短于 6 秒。
- **切档规则**：
  - 正常切档受负载滞回和最短驻留时间约束。
  - 超过温度或功耗门槛、遥测缺失或过期时，直接请求基础档。
  - 冷却到比门槛低 3 °C、5 W 后才解除保护。
- **异常处理**：
  - 分频读回异常时，尝试回到基础档并关闭自动模式。
  - 检测到 Direct OC 时，直接关闭自动模式。
  - 回滚未确认时，撤销调节授权。

**急停与记录**：
- **急停**（窗口的 **Emergency stop and revoke**，托盘的 **BCLK emergency stop**）取消余下的渐变；已开始修改的事务会尝试恢复到它的起点。
- **日志**：调节结果写到当前用户的 `%LOCALAPPDATA%\KVMPanel\BCLK.log`，含 UTC 时间、目标、分频读回、EC 状态和回滚结果。
- **保存**：配置保存在注册表值 `BclkParametersV1`；写入授权和自动开关每次启动时清除。

**远程查看**：
- 启动 Windows 只读监视后，可在网页 **设置 → 副屏 → PC BCLK** 手动读取缓存，或用 MCP `host_info` 查看 `structuredContent.bclk`。
- 权限：网页需要 `panel`，MCP 需要 `observe`。
- HID 状态读取不会触发 Windows 的探测。
- 远程写入等跨端取消和急停传递，完成后再接入。

[HID 主机端协议](../api/host-agent.md)

**验证状态**：
- C 版 `sit_bclk_test` 的全部用例已用模拟端口移植为 xUnit，另有控制器的模拟测试。
- 实机只跑过只读的 SMBIOS 板型检查（2026-12-08，结果为 MS-7E92、BIOS 5.A12）。
- C# 版的真实 EC、CMOS、锁和 PawnIO 路径都没在实机上运行过。
- 实机首次写入前要单独授权，步骤：
  1. 在写入关闭时启动只读监视，核对：SMBIOS、两字节探测结果、CMOS 与 FCH 路由、EC BAR 能否访问、当前分频。
  2. 确认 BIOS 已设 eCLK1，暂停 MSI Center、HWiNFO 等工具。
  3. 单次小步调节（例如当前值加 0.10 MHz），核对读回值和另行观测到的实际频率，再回到初始值。
  4. 依次测试：小范围渐变、与 HWiNFO 并发、温度与负载回退、自动模式。

## GPU 核心热点和显存结温

- **显存结温**：显存自身的传感器。
  - RTX 5090 走驱动 NVAPI 温度通道 2，原始值除以 256 即摄氏度；本机普通权限实测 40 °C。
  - Blackwell 的通道 1 是核心温度。

  [NVAPI 实测与实现参考](https://github.com/GDuqueB/FanControl-Nvidia-Thermals/blob/main/docs/INVESTIGACION-NVAPI-RTX5090.md) · [分代通道映射](https://github.com/LibreHardwareMonitor/LibreHardwareMonitor/blob/master/LibreHardwareMonitorLib/Hardware/Gpu/NvidiaGpu.cs)
- **核心热点**：GPU 芯片内部的最高有效测点。
  - AMD 卡用 ADL，支持的旧款 NVIDIA 卡用 NVAPI，直接读取各自的热点。
  - RTX 50 用现有 PawnIO 读取有效的芯片温度通道，取最大值。需要把官方发布包里的签名模块 `Nvidia.bin` 放到 EXE 同目录，并用有权访问 PawnIO 的账户运行。
  - 实测：本机普通权限打开驱动返回 `0x80070005`。管理员权限复测 RTX 5090，同时读到核心温度 29 °C、核心热点 31.1875 °C、显存结温 40 °C。

  [签名模块发布包](https://github.com/namazso/PawnIO.Modules/releases/tag/0.2.12) · [温度模块源码](https://github.com/namazso/PawnIO.Modules/blob/0.2.12/Nvidia.p)

## USB 与 Panel

**链路**：
- 自动查找默认 VID/PID 的 KVMPanel 厂商 HID 集合，使用 64 字节的 Output report 3。
- 每个报告可包含多条 ASCII `指标ID=值`，以换行分隔。缺值写成 `指标ID=null`；`--once` 的 JSON 里同样是 `null`。

**控制行**：
- `!会话:采样毫秒` 心跳，在低采样频率下保持连接。
- `:设备ID=名称` 携带可读的设备名。
- Windows 改设置时开始新会话，板端清理上次的指标。

**要求与待验证**：
- 需要本仓库新版 `kvmd` 才能接收批量和动态设备字段。
- 物理 USB 的持续吞吐和热插拔待实板验证。

[板端接口](../ipkvm/README.md#副屏与遥测)

## MCP 主机端通道

**报告与调度**：
- 报告 4 使用异步 HID 读取。遥测、能力声明和主机端回复，都由同一线程通过报告 3 写入。
- 收到请求后暂停遥测，按顺序等每一片应答；完成或超时后恢复遥测。
- 旧 HID 描述符仍支持原有遥测。
- 主动控制台里的后台优先使用 HID。如果只有后台会话的实例，它仍可维持遥测，但拒绝读取剪贴板。

[HID 协议](../api/host-agent.md)

**采集的显示器**：
- 板端只有一路 HDMI 输入，KVM 固定按 Windows 主显示器换算坐标，窗口里没有选择项（2026-12-12 去掉了原来的下拉框）。
- 旧版本写下的注册表值 `CaptureMonitor` 不再读取，也不删除，旧设置照常加载。
- `info` 使用实际像素布局，光标在主显示器外时返回 `null`。

**Allow KVM to read the clipboard**（允许 KVM 读取剪贴板）：
- 默认关闭，保存在当前 Windows 用户的设置里。
- 开启后只读取当前活动且已解锁的本地会话；锁屏、安全桌面、屏保和后台会话一律拒绝。
- 内容按 UTF-8 字符边界截断，完整 JSON（含转义）最多 16 KiB。

[Windows 会话状态](https://learn.microsoft.com/en-us/windows/win32/api/wtsapi32/ns-wtsapi32-wtsinfoex_level1_w)

**收回共享盘**：
1. 核对存储 LUN 与 HID 的 USB 父设备是同一实例，再核对 LUN 2。
2. 锁定并刷新该磁盘上的 Windows 卷。
3. 卸载这些卷，弹出该 LUN 的介质。

目标不唯一、权限不足、卷繁忙或驱动拒绝时，板端按确认令牌流程处理。

[LUN 查询](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ntddscsi/ni-ntddscsi-ioctl_scsi_get_address) · [卷锁定](https://learn.microsoft.com/en-us/windows/win32/api/winioctl/ni-winioctl-fsctl_lock_volume) · [介质弹出](https://learn.microsoft.com/en-us/windows-hardware/drivers/storage/general-storage-io-control-codes)

**验证状态**：
- C 版 `host_agent_test` 的夹具已移植为 xUnit，覆盖：
  - 报告解析、序号、分片重组。
  - `info`、BCLK 缓存。
  - 剪贴板权限及 Unicode、16 KiB 截断。
  - `eject` 回复。
- 待实板验证：USB 双向吞吐、显示器坐标、Windows 对实际共享 LUN 的弹出。
