# KVMPanel 软件交接

最近五项有实际进展的软件工作，最新一项在顶部。全项目状态见 [软件进度](docs/software-progress.md)。

## STC8 与 T113 系统心跳（固件 1.4）

核对日期 2026-12-09。

- 用户要求：只做系统级心跳并且双向，T113 卡死时 STC 直接断电重启，超时 10 s，由专用小服务发送；应用异常由 systemd 重启应用。STC 新增 `CMD_HEARTBEAT`（8）和 `CMD_RESTART`（9，值 1 为保持式、0 为断电式），看门狗延长到约 6.83 s，版本 0x0104。STC 停止应答时，服务拉高 UPDATE_HOLD，等它重新接管后释放；`restart` 也在 HOLD 下进行，T113 不断电。T113 侧在 `kvmpanel-stc-power` 中新增 `heartbeat` 和 `restart` 子命令；Debian 新增 `kvmpanel-stc-heartbeat.service` 并在构建镜像时启用。Buildroot 没有加 init 脚本。
- 已验证（离线）：SDCC 构建 6582 B / 7936 B，栈 146 B；`make test` 通过新增的心跳和两种重启测试；伪终端模拟 STC 时服务收发、失联时的 HOLD 接管与释放、两种重启、锁共享和 SIGTERM 解除正常；ARM 交叉编译无警告。没有实板，没有重建 Debian 镜像，也没有在 QEMU 中跑服务。
- 结论：STC8G1K08A 没有温度传感器，IO 也已用满。T113 THS 已由 kvmd 每 1 s 读取（`soc_temp_c`），降频和告警等措施以后再定。
- 剩余：实板先验证 UPDATE_HOLD 的三条保持路径，再烧录 1.4，测冻结 T113 10 s 后的断电重启、HOLD 下 STC 复位时 T113 不掉电、三种复位原因，以及关机和重启时的解除。需要时让 kvmd 或副屏显示上电原因（目前只写服务日志）。T113 无法硬件复位 STC，只能等 STC 自己的看门狗复位。
- 接手入口：[系统心跳](software/firmware/stc8/README.md#系统心跳与互相重启)、`software/os/buildroot/package/kvmpanel-stc-power/main.c`。

## PCB2 2026-12-09 原理图同步（MIPI 反向座与面板、触摸引脚）

核对日期 2026-12-09。

- 用户提供的 2026-12-09 导出已替换旧导出：`hardware/exports/2026-12-09/` 下 Core 原理图、Key 原理图和 Core 网表（本次没有 Key 网表，Key 原理图与 12-07 版文字相同，旧网表见 `git show f82cd06:hardware/exports/2026-12-07/Netlist_Key_2026-12-07.enet`）；2026-11-24、2026-12-07 两版已删。与 12-07 网表相比只有 MIPI1 换反向座（针脚镜像）、T113 的 PD14/15/18/19 重新分配、USB1 换料号。
- 设备树：`kvmpanel-display.dtsi` 的 panel@0 填 `reset-gpios` PD19（低有效）、`te-gpios` PD14（暂按高有效）；`kvmpanel-peripherals.dtsi` 的触摸节点填 PD18 `IRQ_TYPE_LEVEL_LOW` 中断，pinctrl 用 `touch-irq-pin`（PD18 复用 irq、内部上拉）和 `touch-rst-pin`（PD15 输入、内部上拉，释放 TOUCH_RST）；`rmi_i2c` 不处理 `reset-gpios`，又因 strict pinmux 会和上拉组冲突，没写该属性。两节点仍为 disabled。
- 已验证（离线）：四份 DTB 编译通过；组合 DTB 用完整绑定集 dt-validate，告警与改动前逐行相同；按全部节点启用推演，GPIO 中断 PC7、PE17、PD14、PD18 互不重叠，PD 组共用 SPI 73 由 pinctrl 分发，其余 GIC 号与手册中断表一致（仅 DSI 与 D-PHY 同为 SPI 92，上游原样）。检查脚本在 `build/netdiff/`（不提交）。没有实板。
- 剩余：实板确认 TE 极性、复位脉宽、S3508 ATTN 电平；实板量 TOUCH_RST 在 100 kΩ 级内部上拉下是否为高；之后随 panel@0 一起启用触摸。
- 接手入口：[硬件接线表](hardware/README.md#2026-12-09-pcb2-版本)、[触摸与中断分配](docs/linux-6.18.md#触摸sd-和-gpio)、[TD4322](docs/linux-6.18.md#td4322-刷新与背光)。

## USB/IP 远程设备透传

核对日期 2026-12-08。

- 按 [实施计划](docs/superpowers/plans/2026-12-07-usb-passthrough.md) 的 11 个任务已全部合入 `main`（最后三次：T10 QEMU 冒烟 0b59052、HID 中断 IN 去掉超时 b6b2e06、T11 FunctionFS 后端 3c3cf0f），设计见 [usb-passthrough-design](docs/superpowers/specs/2026-12-07-usb-passthrough-design.md)，实现和限制见 [透传说明](docs/linux-6.18.md#usbip-透传)。
- 已验证：WSL kvmd 全量（仅既有 `mcp::image::tests::passthrough_crop_scale_and_luma` 缺 libturbojpeg 失败）、代理 37 项、网页 196 项和构建；QEMU 五个 PASS（CTAPHID INIT、FunctionFS 批量回环、服务器断开后退出并释放 VHCI 端口、默认组合恢复），连跑三次稳定。
- 复测 QEMU：WSL 里 `sh build/pt-qemu/arm-build.sh <ipkvm 源码> <输出目录>`（脚本不提交，内容是 Buildroot plan2 工具链交叉构建代理和全部示例），再 `sh software/os/linux/qemu-passthrough-smoke.sh ~/work/KVMPanel/build/linux-pt-qemu/arch/arm/boot/zImage ~/work/KVMPanel/build/buildroot-plan2/images/rootfs.cpio.gz <输出目录> <日志>`。
- 注意：FunctionFS 按包搬运，批量吞吐不高；kvmd 的 `prepared` 校验要求代理报的 `in`/`out`/`hid` 与设备事件里的端点数一致。
- 剩余：YubiKey 实板（usbipd-win 导出、经 KVM 接回同一台 PC，WebAuthn 注册登录和 U2F），T113-i MUSB 上的端点和 FIFO 预算，真实网络下的延迟。
- 接手入口：[透传说明](docs/linux-6.18.md#usbip-透传)、`software/app/ipkvm/src/bin/kvmpanel-usbproxy/`、`software/app/ipkvm/src/passthrough.rs`。

## 上位机 C# 重写（KVMPanel.Host + WinUI 窗口）

核对日期 2026-12-08。

- 用户要求：设置窗口按 Fantec 风格全面重写（WinUI 3 侧边栏单窗口），上位机后端一起换成 Fantec 同栈的 C#/.NET 10，能从 `D:\MyProj\Fantec` 直接抄的就抄（MIT，复制的文件头注明出处，清单在 `software/app/host/THIRD-PARTY-NOTICES.md`）。设计见 [C# 重写设计](docs/superpowers/specs/2026-12-08-host-csharp-rewrite-design.md)。
- 状态：已完成并合入 `main`（T1 传感器 e6fb367、T5 窗口 75f7612、T2 USB 5ea5c9c、T4 BCLK 3c7450b、T3 服务 d6ed987、Host 外壳 91468cd、图标 1fbba3b），旧 `software/app/pc-telemetry/` 已删。互斥量 `Local\KVMPanelTelemetry`、窗口类和注册表 `HKCU\Software\KVMPanel\Telemetry` 沿用旧版，旧版设置直接可用。
- 已验证（本机，无板）：`dotnet test KVMPanel.Host.slnx` 307 项通过；默认和 `-p:KVMPanelBclkControl=true` 两种构建 0 警告；AOT 发布 Host 8.5 MB、App 8.7 MB（发布目录 `build/host`，不提交）；`--once` 与旧 exe 对照 333 项指标 id、标签、顺序一致、无 BOM；`build/pipe_probe.ps1` 收到 6 个回复和 status 事件；App 连 Host 显示实时数据；第二次启动 72 ms 退出；`app.quit` 正常退出；无崩溃事件。
- 剩余：实板 USB（卡片发布、板端 RPC、宿主登录、Download/COMM 升级）；真实 BCLK 写入（默认不编译，已停用）；需管理员的传感器；真实 Basalt 上的本地 LLM 启动和加载。
- 接手入口：[上位机说明](software/app/host/README.md)（构建、发布、运行、管道协议）；`software/app/host/` 下 `dotnet test KVMPanel.Host.slnx`。

## Dashboard 本地 LLM 卡片（AI 页）

核对日期 2026-12-08。

- 链路（2026-12-08 起上位机换成 C# 版，本地 LLM 在 `software/app/host/src/KVMPanel.Host.Core/Services/LocalLlm.cs`，逻辑照搬；下面的 C 文件和函数名是旧版的）：旧 `local_llm.c`（WinHTTP 每秒读 Basalt `/health`，在线时再读 `/metrics`、`/slots`；`local_llm_build` 是纯函数，加载计时在 `poll_worker`）→ `companion_cards.c` 每次发布带 `data.llm` → kvmd `src/companion/cards.rs`（6 秒超时，schema `Companion.llm`）→ 副屏 `lvgl/llm_view.c`。按钮：副屏 `llm_control`（start/load）→ kvmd `queue_llm` → `dashboard.publish` 回复 `llm_action` → 上位机 `local_llm_action`（start 跑注册表 `HKCU\Software\KVMPanel\Telemetry` 的 `BasaltStart`，由设置窗口「Basalt 启动命令」写入；load 发 `POST /v1/load`，带设置窗口「默认模型」存的 `BasaltModel`）→ `llm_ack`。上位机在线时读 `/v1/models` 记模型列表；Start 后由 `follow_start` 在 Basalt 不再加载时补发默认模型的加载（Basalt 非 lazy 时会先自动加载配置里的第一个模型）。卡片 `next_model` 是将拉起的模型。Mock 初始离线，点启动后变 generating。
- 副屏 AI 页只做横屏，字体是 `lvgl/fonts` 里的 Geist（字表很窄，换文案前看 [字体说明](software/app/dashboard/lvgl/fonts/README.md)）。加载完成弹窗由副屏在状态从 `loading` 变为在线时触发，耗时取 `load_s`；之前见过 `asleep` 时标题换成「MODEL AWAKE」，从 `asleep` 直接变为在线时不显示耗时（Basalt 唤醒也报 loading，但常短于 1 秒轮询）。Basalt 没有卸载进度，没做。
- 已验证（C 旧版；C# 版只跑了 `LocalLlmTests` 单元测试，Basalt 实测待重做）：`pc-telemetry\test.cmd`（含 `local_llm_test.exe`）、`build.cmd`；`local_llm_test.exe --live` 本机实测 generating、idle（含 4 个 slot 和专家），`KVMPANEL_LLM_URL=http://127.0.0.1:1` 得 offline，`--action start` 用临时注册表命令验证了离线启动（已删掉该值）；默认模型用 `build/fake_basalt.py`（不提交，WSL 里跑 `python3 fake_basalt.py 日志 端口 [boot]`，Windows 上的 Python 在本机不能监听端口）配 `local_llm_test.exe --action load|start [秒数]` 验证了请求体和启动后补换；WSL kvmd 全量（仅既有 `mcp::image` 失败）；Mock 98 项；副屏原生、ARM 构建无警告。截图夹具在 `build/dashboard-shot`（不提交，`shot` 的参数 `wait:毫秒 输出.ppm` 推进虚拟时钟截动画帧）。
- 注意：kvmd 的 schema 不允许多余字段，上位机和板端要一起更新。
- 剩余：真实 Basalt 多模型（配两个模型后点 Load/Start，看是否换到默认模型）；实板 USB 联调；面板上看字号和动画流畅度；真实 Basalt 上点启动、加载并看弹窗；Basalt 真实 unloaded/loading/asleep 时的返回只用夹具对过（唤醒弹窗也只用夹具看过，真实 idle-sleep 唤醒待看），卸载模型时用 `local_llm_test.exe --live` 核对。
- 接手入口：[上位机卡片](software/app/host/README.md#usb-dashboard-卡片)、[协议](software/app/api/host-agent.md)、[副屏](software/app/dashboard/README.md)。
