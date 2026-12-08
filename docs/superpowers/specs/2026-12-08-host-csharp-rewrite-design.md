# Windows 上位机改用 C# 重写（后端 + WinUI 界面）

日期 2026-12-08。用户要求：上位机界面参照 Fantec 重做（路线 A：合成一个侧栏主窗口），后端一起改成和 Fantec 相同的技术栈，减少多语言维护；可以用子代理；写完设计直接实现，不再确认。

## 目的

- 界面现代化：现在是 4 个 Win95 风格的 Win32 窗口（设置、KVMPanel USB 设置、USB 升级、BCLK），没有控件清单，看起来很旧。
- 只维护一种语言：现在上位机是 C（约 11.5k 行）加一个 C++/WinRT 文件，Fantec 是 C#。统一到 C#/.NET 10。

## 目标

1. 新的 `software/app/host/` 解决方案替代 `software/app/pc-telemetry/`，功能对等：遥测采样、USB HID 发送与主机代理、副屏卡片（应用、AI 用量、媒体、本地 LLM）、板端设置 RPC、Download/COMM USB 升级、MS-7E92 BCLK、Claude 状态行、`--once` 探测。
2. 一个 Fantec 风格的 WinUI 3 主窗口承载全部设置与状态。
3. 与板端、kvmd、副屏的线上格式逐字节一致（HID 报文、JSON 字段、schema），板端和 kvmd 不改。
4. 注册表设置沿用 `HKCU\Software\KVMPanel\Telemetry` 的现有键名，用户升级后设置不丢。

## 非目标

- 不改板端、kvmd、副屏、schema。
- 不做安装包、签名、自动更新（个人项目，先能用）。
- 不引入 LibreHardwareMonitor：现有 C 代码自己读 NVML、ADL、PDH、PawnIO 模块，字段 ID 已被副屏和 kvmd 用到，照原样移植，避免 ID 变化。
- 不加新的遥测字段或新功能（Basalt 默认模型、唤醒等已有功能照搬）。

## 反目标（技术上能跑也算失败）

- HID/JSON 线上格式和现在有任何差异（副屏会拒收或显示错）。
- 遥测字段 ID 或标签变了（副屏的告警阈值、隐藏指标、kvmd 都按 ID 走）。
- 测试时对硬件做了写操作：BCLK 调频、EC 写、真实板端 USB 升级。移植的 BCLK 写路径只用模拟端口测试验证。

## 技术栈（与 Fantec 一致）

- .NET 10 SDK 10.0.404（`global.json`），C# latest，`Nullable` 开，`TreatWarningsAsErrors`，`InvariantGlobalization`。
- 原生调用全部手写 `[LibraryImport]`/`[DllImport]` P/Invoke（Fantec.Tray 的 `Native.cs` 同样做法），不加 CsWin32。
- JSON 用 `System.Text.Json`：线上消息用 `JsonNode`/`Utf8JsonWriter` 构造以保证字段顺序和格式；进程间协议用源生成的 `JsonSerializerContext`（AOT 安全）。
- 后台进程和窗口都 `PublishAot`。窗口用 WinUI 3（`Microsoft.WindowsAppSDK.WinUI` 2.7.0，自包含，`WindowsPackageType=None`）。
- 测试用 xUnit 2.9.3（同 Fantec）。

## 进程结构

| 进程 | 作用 | 何时运行 |
| --- | --- | --- |
| `KVMPanel.Host.exe` | 采样、USB、副屏卡片、板端 RPC、升级、BCLK、托盘图标、本机命名管道服务 | 常驻（替代 `KVMPanelTelemetry.exe`） |
| `KVMPanel.App.exe` | WinUI 主窗口，只是管道客户端 | 用户打开时 |

- Host 单实例（命名互斥体 `Local\KVMPanelTelemetry`，沿用旧名，保证新旧程序不会同时抢 USB）。再次启动 Host 时只让已有实例打开窗口。
- 托盘：左键双击或菜单「打开 KVMPanel」启动 `KVMPanel.App.exe`（同目录，已运行则激活）；菜单保留「BCLK +/−/回到 100 MHz/急停」快捷项（仅在 BCLK 功能编译开启且支持时）和「退出」。
- App 启动时连不上管道就启动同目录的 Host，再连。
- 命令行沿用：`--tray`（只开托盘，开机自启用）、`--once`（只读探测，JSON 到标准输出）、`--claude-statusline`（Claude Code 状态行）。

## 目录

```
software/app/host/
  global.json, Directory.Build.props, KVMPanel.Host.slnx, README.md
  src/KVMPanel.Host.Contracts/   管道协议 DTO、JsonSerializerContext（Host 和 App 共用）
  src/KVMPanel.Host.Core/        全部后台逻辑和原生 I/O（库，测试直接引用）
      Telemetry/  Sample、各传感器源、应用列表、探测输出
      Usb/        HID 链路、主机代理、副屏卡片、弹出、板端 RPC、WinUSB 升级
      Services/   本地 LLM、AI 用量、媒体
      Bclk/       SiTime 时钟、EC、自动档、控制器
      Settings/   注册表设置
      Native/     各子系统共用的 P/Invoke 声明（各模块自己的放各自目录）
  src/KVMPanel.Host/             可执行：Program、托盘、管道服务、采样与发送线程的组装
  src/KVMPanel.App/              WinUI 窗口
  tests/KVMPanel.Host.Tests/     移植全部 C 夹具测试
```

## 进程间协议（`KVMPanel.Host.Contracts`）

- 管道名 `kvmpanel-host-v1`，只允许当前用户（同 Fantec `ServiceHost.MakeSecurity` 的做法），字节模式，UTF-8 JSON，一行一条消息。
- 请求 `{"id":n,"method":"...","params":{...}}`；回复 `{"id":n,"ok":true,"result":...}` 或 `{"id":n,"ok":false,"error":"code","message":"中文说明"}`。
- 事件 `{"event":"status","data":Status}` 每秒一次，连上时立即发一次；`{"event":"update","data":UpdateProgress}` 升级期间状态变化时发。

方法：

| 方法 | 参数 → 结果 | 说明 |
| --- | --- | --- |
| `settings.get` | → `Settings` | 采样间隔、采集组位掩码、剪贴板、采集显示器 ID、Basalt 启动命令、默认模型 |
| `settings.set` | `Settings` → `Settings` | 校验后写注册表并立即生效（同旧「应用」） |
| `displays.list` | → `Display[]` | 供「KVM 采集的显示器」下拉 |
| `llm.models` | → `string[]` | Basalt `/v1/models` 最近一次列表 |
| `llm.action` | `{action: start/load}` → null | 同副屏按钮：离线时跑启动命令、未加载时加载默认模型 |
| `board.call` | `{method, params}` → 板端原始回复 | 经 HID 转发板端 JSON-RPC（`auth.login`、`auth.password`、`config.get`、`config.patch`、`usb.apply`）。登录令牌只留在 Host；`usb.apply` 后 Host 照旧轮询重连，完成后推一次 `status`，其中 `board.reconnected` 计数加一 |
| `board.logout` | → null | 清掉令牌 |
| `update.start` | `{path, username, password}` → null | 开始 USB 升级，进度走 `update` 事件 |
| `update.cancel` | → null | |
| `bclk.get` | → `Bclk` | 完整视图（策略、自动档、读数、状态） |
| `bclk.configure` | `{settings, arm, automatic}` → `Bclk` | 同旧「保存设置」 |
| `bclk.action` | `{action: set/raise/lower/stop/monitor_on/monitor_off/disarm, target_khz?}` → `Bclk` | |
| `app.quit` | → null | 退出 Host |

`Status`：`usb`（connected、peer、session）、`sampling`（metric 数、可用数、热点数、结温数、热点需管理员、Ryzen 需管理员）、`llm`（state、model、next_model）、`quota`（各提供方的窗口用量，同副屏卡片）、`board`（logged_in、needs_password_change、reconnecting、reconnected 计数）、`update`（running）、`bclk`（compiled、supported、state）。

密码只在 `board.call`/`update.start` 请求里出现一次，Host 用完即清零（同 C 版 `SecureZeroMemory` 的做法），不写日志。

## 界面（`KVMPanel.App`）

照 Fantec：浅色主题，`FBackground #F2F5F9`、侧栏 `#E4EAF1`、卡片白底细边 `#DFE1E4`、强调色 `#0EA5E9`、正文 `#13202E`、次要 `#6E7074`，标题栏从 `#A8B0BD` 到 `#DBBEF4` 的渐变（自绘标题栏，`ExtendsContentIntoTitleBar`）。Segoe UI Variable。界面文字中文。

左侧导航（图标在上、文字在下，同 Fantec）：

1. **概览**：卡片网格。KVMPanel 连接（USB、主机代理、板端会话）；采样（指标数、可用数、热点/结温、权限提示）；Basalt（状态、模型、默认模型、离线/未加载时的启动/加载按钮复用副屏同一动作）；AI 用量（Codex、Claude 窗口进度条）；BCLK（编译开启且支持时：当前频率、模式）。
2. **采集**：采样间隔（NumberBox 250–60000）、8 个采集组开关、剪贴板开关、KVM 采集显示器下拉。改动即保存（Fantec 的做法），失败时恢复并提示。
3. **Basalt**：启动命令（文本框 + 浏览，规则同旧版：`.ps1` 包 `pwsh`，`basalt-ctl.ps1` 补 ` start`，`.cmd/.bat` 包 `cmd /c`）、默认模型下拉（首项「Basalt 自己的默认模型」，展开时 `llm.models` 重读）。
4. **KVMPanel**：未登录时是登录卡片（用户名、密码，首次登录要求改出厂密码时显示新密码）；登录后分卡片：显示（方向、亮度滑条 0–100、离线息屏 0–120 分、语言）、按键（FUNC 短按/长按）、页面（页面顺序可拖动排序，home 固定在首、启动页）、高级（告警阈值 JSON、隐藏指标 JSON，带校验）、远程 KVM 开关、USB 功能（9 个开关 + 网络模式，显示已生效/待应用、端点预算 IN x/5 OUT x/5，「应用 USB」按钮）、麦克风阵列（规则同 `audio_controls_enabled`：指向性、自适应降噪、强度滑条按 5 对齐并在自适应时显示「自动 NN」、麦克风配置、后滤波，`raw_only`/`postfilter_supported` 提示）。底部「保存」只提交改动字段（同 `remove_equal` + 麦克风只发改动字段 + 删除的阈值发 null）。
5. **升级**：选包（.tar/.kvs）、账号、密码、开始/停止等待；阶段和百分比进度条、结果文字（同旧版全部中文提示）。
6. **BCLK**（只在 Host 报告 `bclk.compiled` 时出现）：只读监视开关、目标频率与应用、策略（下限/上限/步长/步间隔/渐变）、自动档参数、允许调节开关、急停按钮（醒目红色）。全部按旧 `bclk_ui.c` 的校验。
7. **关于**：版本、构建提交、退出后台按钮。

`--demo` 启动参数：App 用内置的假 Host（内存里返回固定数据并模拟升级进度），方便没有板子时看界面。

## 移植对照

| C 源 | C# 去向 | 负责 |
| --- | --- | --- |
| `metrics.c`、`telemetry.h` 的 `Sample` | `Core/Telemetry/Sample.cs` | 主代理（骨架） |
| `sources.c`、`radeon.c`、`pawn.c`、`hotspot.c`、`ryzen.c`、`ddr5.c`、`applications.c`、`main.c` 的 `probe` | `Core/Telemetry/*` | T1 |
| `usb.c`、`host_agent.c`、`host_eject.c`、`companion_cards.c`、`companion_ui.c` 的 RPC 部分、`usb_update.c`、`usb_update_ui.c` 的升级流程、`main.c` 的 `transmit_worker` | `Core/Usb/*` | T2 |
| `local_llm.c`、`ai_quota.c`、`media.cpp` | `Core/Services/*` | T3 |
| `sit_bclk.c`、`sit_bclk_win.c`、`bclk.c`、`bclk_auto.c`、`bclk_control.c` | `Core/Bclk/*` | T4 |
| `main.c` 其余（设置、托盘、单实例、采样线程） | `Core/Settings`、`Host/*` | 主代理 |
| 4 个窗口 | `KVMPanel.App` | T5 |

C 测试全部移植为 xUnit：`host_agent_test`、`usb_update_test`、`companion_update_test`、`companion_audio_test`、`local_llm_test`（夹具部分）、`sit_bclk_test`、`test.cmd` 里 Codex RPC/Claude 状态行/进程合并/媒体缩略图/USB 分片/媒体指令去重等自测。测试不得削弱。

## 验证

- `dotnet build` 零警告；`dotnet test` 全过。
- AOT 发布 Host 和 App 成功。
- 本机对等：旧 `KVMPanelTelemetry.exe --once` 与新 `KVMPanel.Host.exe --once` 的输出，字段 ID 集合相同，标签相同，数值在采样抖动范围内（温度 ±3 °C、负载类不比）。
- 本地 LLM：`--live` 等价命令对本机 Basalt 得到与 C 版相同的卡片结构。
- 管道：App 连 Host 读写设置；`--demo` 截图检查全部页面。
- 不做：BCLK 写、EC 写、真实 USB 升级、真实板端登录（板子未连接）。这些只用模拟测试，交接里写明待实板。

## 切换

C# 版通过上述验证后，删除 `software/app/pc-telemetry/`（历史留在 Git），文档（README、host-agent.md、软件进度、交接）里的路径和构建命令改到新目录。开机自启若指向旧 exe，在 README 说明换成 `KVMPanel.Host.exe --tray`。

## 留给实现者的决定

- 各模块内部类型划分、线程模型细节（沿用 C 版的线程分工：采样线程、USB 发送线程、各服务自己的轮询线程）。
- WinUI 控件细节、图标选择（Segoe Fluent Icons）。
- `JsonNode` 生成线上 JSON 时与 C 版 cJSON 输出的格式差异（数字格式、转义）必须用测试锁住：凡 C 测试比较整串的，C# 测试同样比较整串。
