# 主机端 HID 通道

约定依据见 [MCP 设计第 9 节及第 16 节](../../../docs/superpowers/specs/2026-11-23-mcp-design.md#9-主机端程序通道)。同一厂商 HID 集合可位于独立、绝对鼠标或合并鼠标接口。复用已有 IN 端点和 EP0 SET_REPORT。

| 方向 | 报告 | 负载 |
| --- | --- | --- |
| 板 → PC | Input 4 | `?<seq>:<method>` 请求，或 `!<seq>:<part>` 分片应答 |
| PC → 板 | Output 3 | `<<seq>:<part>/<total>:<data>` 回复，`^caps=<methods>` 能力声明，或原有遥测包 |

报告共 64 字节，首字节是报告 ID，随后最多 63 字节负载，未用部分补零，满包无需终止符。前缀为 ASCII。`seq` 是 0–65535 的无符号十进制循环序号，`part` 从 1 开始，`total` 是总片数。方法 `info`、`clipboard`、`eject` 和 `bclk` 均无参数。`eject` 固定指同一 USB 复合设备的 LUN 2。

每条 USB 链路同一时刻只处理一个请求。PC 把序列化后的 UTF-8 JSON 按字节切片填入 `data`，可以跨 UTF-8 字符边界。板端先解析头部并拼接原始字节，接收每片后回复 ACK，包括末片。PC 收到匹配 `seq` 和 `part` 的 ACK 才发送下一片，末片收到 ACK 后恢复遥测。两端忽略无关序号及失序包；板端可对最近已接收的重复片重发 ACK。PC 的 Output 3 只有一个写入者，回复期间挂起心跳、能力及其他遥测包，恢复时优先发送到期的心跳和能力。两端等待下一片或 ACK 最多 2 秒，整条事务最多 10 秒。USB 重新枚举会结束在途事务。

完整 JSON 最多 16,384 字节，包括 JSON 结构和转义。回复是一个对象，成功时为 `{"ok":true,"data":{...}}`，失败时为 `{"ok":false,"error":"snake_case"}`。

- `info` 的 `data` 含 `foreground`、`cursor`、`displays`、`session`。`foreground` 为 `{title,process}` 或 `null`，无法读取单个字段时该字段为 `null`。`cursor` 为采集显示器上的 `{x,y}`（0–1），在画面外或不可读取时为 `null`。板端只有一路 HDMI 输入，Windows 固定把主显示器当作采集显示器，不再提供选择。`displays` 是 `{id,name,x,y,width,height,scale,primary,captured}` 数组，`captured` 与 `primary` 指同一台，位置和分辨率用物理像素，`scale` 为比例（100% 为 `1.0`），不可用时为 `null`。`session` 取 `unlocked`、`locked`、`secure_desktop` 或 `screensaver`。可选 `truncated:true` 表示过长内容已缩减。
- `clipboard` 的 `data` 为 `{text,truncated}`，在有效 UTF-8 边界裁剪到完整 JSON 能装入上限。没有文本时返回 `text:""`。开关关闭或当前程序不在已解锁的活动本地会话时返回 `host_feature_disabled`。
- `eject` 成功时 `data` 为 `{}`。设备无法唯一确认、权限不足、卷忙或系统拒绝时返回相应失败原因。板端收到失败时保留共享盘归属，再按 MCP 规则处理确认令牌。
- `bclk` 返回 Windows 缓存的 `state`、`sitime_mhz`、`fch_mhz`、`chip_id`、`eclk1`、`age_ms`、`write_enabled`、`automatic`、`monitoring` 和 `busy`。芯片读数超过 30 秒标为 `stale`，相关读数为 `null`。Direct OC 状态为 `not_divider_mode`，`sitime_mhz` 为 `null`，`write_enabled` 为 `false`。新版 Windows 的 `info.data.bclk` 也附带同一结构，供现有 MCP `host_info` 使用。网页通过需要 `panel` 权限的 `GET /api/host/bclk` 读取缓存。HID 请求和网页刷新均不会触发 Windows 硬件探测。SiTime 调频已停用，默认 Windows 构建不声明 `bclk`，见 [MS-7E92 Rev 2 BCLK](../host/README.md#ms-7e92-rev-2-bclk)。

默认能力声明为 `^caps=info,eject`，启用剪贴板后为 `^caps=info,clipboard,eject`。用 `-p:KVMPanelBclkControl=true` 构建 `KVMPanel.Host` 时末尾追加 `,bclk`。每次按完整集合替换，`kvmd` 识别其中自己支持的方法。PC 在连接后、能力变更后和每 5 秒发送，优先先发既有 `!<16hex>:<interval>` 心跳。板端只有发现能力声明才把新版主机程序视为可用，随后用有效心跳、能力声明和回复维持在线状态。使用现有心跳会话 ID 区分启动前后两次程序会话。回复时用独立的主机在线状态，遥测沿用现有新鲜度规则。


## Windows 上位机 USB 配置

板上的 vendor HID 同时承载遥测与管理。`usb.telemetry` 控制板端接收硬件指标，`usb.companion` 控制新上位机功能，默认开启。启用任一功能时复用绝对鼠标的 HID。没有绝对鼠标时两项共用一个独立的 IN 端点。Windows 设置窗口用 HID 与 `kvmd` 通讯，远程 KVM 的 HTTP 监听关闭后仍可使用。

新事务由 Windows 发起，报告大小保持 64 字节。各片以 1 为起始序号，正文是 UTF-8 JSON 字节，允许跨字符拆分。请求最多 49,152 字节（48 KiB），板端丢弃超限的片且不回 ACK，总片数超过 1,118 的片一律忽略。回复最多 16 KiB，超出时板端改回 `reply_too_large`。板端整条事务最多 12 秒。上位机等待普通请求 6 秒，超过 16 KiB 的请求等待 10 秒。两种方向的事务按顺序占用同一条 HID 通道。

| 方向 | 报告 | 前缀与内容 |
| --- | --- | --- |
| PC → 板 | Output 3 | `>seq:part/total:` 后接请求 JSON 数据 |
| 板 → PC | Input 4 | `+seq:part` 确认收到请求片 |
| 板 → PC | Input 4 | `=seq:part/total:` 后接回复 JSON 数据 |
| PC → 板 | Output 3 | `@seq:part` 确认收到回复片 |

成功回复是 `{"ok":true,"data":{...}}`。失败回复返回 `ok:false`、`error` 和可选 `detail`。Windows 首先用 `ping` 识别协议。

**USB 主机免登录**（2026-12-12 起）：这条 vendor HID 只在接着板子 USB 的那台电脑上出现，且只在 `usb.companion` 已生效时处理，所以板端信任它，`config.get`、`config.patch`、`usb.apply`、`update.bulk` 都不带令牌，也不校验账号。原来的 `auth.login`、`auth.password` 已删除，返回 `unknown_method`；请求里多出的 `token` 字段被忽略。HTTP/网页接口的登录和权限不变。原令牌守护的内容：账号必须改过出厂密码，`config.patch` 按字段分区要求 `panel`/`usb` 权限，`usb.apply` 要求 `usb` 权限，`update.bulk` 要求 `updates` 权限。现在接入这台电脑并能打开该 HID 的本机程序都能改这些设置和发起升级。旧版板端仍要求登录，新上位机遇到 `unauthenticated` 等错误时提示先升级板端软件（例如经网页）。

`config.get` 和 `config.patch` 返回完整配置、已应用的 USB 功能、`microphone_report` 及预算。`microphone_report` 为 `{"raw_only":bool,"effective_strength":0..100|null,"postfilter_supported":bool|null,"postfilter_active":"wiener"|"gtcrn"|null}`：`raw_only` 表示指向性已开而 HiFi4 固件只能输出原始混音，`effective_strength` 是固件实际使用的降噪强度，`postfilter_supported` 表示固件含 GTCRN，`postfilter_active` 是固件正在用的后滤波。板端音频桥尚无回复时 `raw_only` 为 `false`，其余为 `null`。这个对象以前叫 `microphone_status`，为避免和网页、副屏的 `microphone_status` 状态字符串混淆改名。上位机可修改 `panel`、`keys`（机箱按键 ▲+▼ 同按的 `chord_tap` 和按住 2 s 的 `chord_hold`）、`usb`、`microphone` 和 `kvm`；`microphone` 的 `denoise_strength` 为 0–100，`layout` 为 `key4` 或 `key3_ref`，`postfilter` 为 `wiener`（默认）或 `gtcrn`。板端复用网页相同的字段验证，只接受这五个分区，并拒绝关闭 `usb.companion`（`usb_companion_required`）。`usb.apply` 要求已保存的配置保留 `usb.companion`，回复确认包收到后才开始重新枚举。上位机重连后用 `config.get` 核对生效值。从 USB 配置入口应用时保留管理通道。关闭管理通道可从网页或板端设置操作。

USB 升级用同一条 HID 申请 `update.bulk`，不需要登录；板端先检查 USB 直通空闲、虚拟介质和共享盘已收回。回复带 32 位小写十六进制的一次性凭据，WinUSB 维护设备只接受这个凭据。上位机确认含凭据的最后一个响应片后，USB0 才切换到只有一个厂商接口的维护配置。数据传输与最终状态走 WinUSB。 [USB 更新协议](../../os/debian/usb-update.md)

### Dashboard 数据

`dashboard.publish` 的 `data` 可包含 `quotas`、`applications`、`media`、`llm`、`hardware`。省略的字段保留至各自超时，显式 `null` 清除。配额时间是 Unix 秒，应用列表最多 24 行。媒体用 `id` 区分当前曲目，同曲目省略 `cover` 时复用上一张图。封面是 base64 编码的 baseline JPEG 或 PNG，最大 256×256，原始数据最大 24 KiB（base64 后 32,768 字符）。副屏用 TJpgDec 解 JPEG，只接受 SOF0、8 位、灰度或 YCbCr（4:4:4、4:2:2、4:2:0），progressive 等其他格式和超过 256 像素的图不显示。Windows 上位机把缩略图按长边 256、224、192、160、128、96 依次尝试，每档先用质量 0.85、再用 0.6 编码成 baseline JPEG，取第一个不超过 24 KiB 的结果，不放大小图，透明部分按黑色处理。带封面的发布失败后（例如旧版 `kvmd` 不收超过 16 KiB 的请求），同一曲目不再重发封面，换曲目或重新连接后再试。板端通过本地 panel socket 的 `companion` 消息提供快照。

`llm` 是本机 Basalt 推理服务的状态，每秒随应用列表发送，6 秒无更新即清空。`state` 为 `offline`（服务没响应）、`unloaded`（服务在线、没加载模型）、`loading`（带 `load_percent`）、`asleep`，或模型在线时 Basalt 自己的 `idle`、`reading`、`generating` 等。只在模型在线时给出 `decode_tok_s`、`prefill_tok_s`、首字延迟、槽位、排队、上下文、最近 60 秒的 `decode_history` 和历史最快的 `best_decode_tok_s`；只有一个槽在生成时另给阶段文字 `phase`（可打印 ASCII，最多 32 字符）。`*_live` 为假表示数值来自最近一次请求。`slots` 是 Basalt `/slots` 的前 4 项：`id`、`state`（`idle`、`reading`、`decoding`）、`tok_s`（解码中为实时值，否则为该 slot 最近一次请求，`tok_s_live` 区分）、`ctx_used` 和 `n_ctx`；模型不在线时为空数组。`load_s` 是上位机看到的最近一次加载耗时（秒，从第一次看到加载中算起，精度约 1 秒），没看到过加载时为 null，副屏在状态从 `loading` 变为在线时据此弹出提示。`experts` 是专家驻留：`vram`、`peer`、`cpu`、`ssd` 是各层占比（百分比，没有该层时为 null），`held`、`total` 是在显存里的专家数和专家总数；`cells` 每个专家一个字符，值为 `0`–`3` 的层号（显存、副卡、CPU 内存、SSD），近期被路由且在 CPU 内存或 SSD 时再加 4；`heat` 每个专家一个 `0`–`9` 的近期热度。两串最多 1024 个字符，顺序与 Basalt `/metrics` 的专家顺序一致。`can_start` 表示上位机配了启动命令。`next_model` 是「Start Basalt」或「Load model」会拉起的模型（上位机设置的默认模型，未设置或 Basalt 不认识时为 Basalt 自己显示的模型；可打印 ASCII，最多 128 字符），都不知道时为 null。副屏按钮发 panel 消息 `llm_control`（`start` 只在 `offline` 且 `can_start` 时、`load` 只在 `unloaded` 时被 kvmd 接受），kvmd 排队后在 `dashboard.publish` 回复里给 `llm_action`、`llm_action_id`，上位机执行一次并在下一份请求顶层带 `llm_ack`，规则和媒体命令相同。字段约束见 [panel.schema.json](schema/panel.schema.json) 的 `Companion.llm` 和 `LlmControl`。旧版板端不认 `llm`，会拒收整份卡片，上位机和板端需一起更新。

配额每项可带 `plan`（套餐名，如 `Plus`、`Max 20x`，未知时省略）。Codex 取 `account/rateLimits/read` 回复里的 `planType`；Claude 取 Claude Code 凭据文件 `.credentials.json`（`CLAUDE_CONFIG_DIR` 或 `%USERPROFILE%\.claude`）里 `claudeAiOauth` 的 `subscriptionType` 和 `rateLimitTier`，只读这两个字段，不读也不保存令牌。

`hardware` 是被监控电脑的部件短名：`cpu`、`gpu`、`memory`、`board`（各最多 64 字符，读不到为 null）和 `disks`（最多 8 项，每项最多 32 字符），例如 `{"cpu":"Ryzen 9 9950X3D","gpu":"RTX 5090","memory":"DDR5-6000 2×32G","board":"MPG B850M EDGE TI MAX WIFI","disks":["990 EVO Plus 4T"]}`。上位机启动后读一次：CPU、主板来自注册表，显卡取显存最大的显示适配器，内存来自 SMBIOS type 17（类型、配置速率、条数和容量），硬盘只列 NVMe、SATA 等内置盘，去掉品牌名和容量写法后附上容量。不用 WMI，也不需要管理员权限。它跟配额一样每 45 秒或变化时发送，板端保留 75 秒。旧版板端不认 `hardware`，会拒收整份卡片；上位机收到 `invalid_dashboard_data` 后，本次连接内不再发这个字段。

副屏的 `media_control` 命令排队后由 `dashboard.publish` 回复提供 `media_action` 和 `media_action_id`。上位机按 ID 执行一次，下一份请求在顶层带 `media_ack`。板端在确认或超时后清队。
