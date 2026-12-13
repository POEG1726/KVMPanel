# KVMPanel 软件交接

最近五项有实际进展的软件工作，最新一项在顶部。全项目状态见 [软件进度](docs/software-progress.md)。

## 副屏 E2 设计稿、原型实现与封面提速

核对日期 2026-12-12。

- 设计稿 `build/dashboard-design/pages.html` 定稿到可实现（不提交），实现说明 `build/dashboard-design/IMPLEMENT.md`，参考截图在同目录 `shots/`。这一轮按用户意见改过：Load 和 VRAM、应用列表不带占用条；MCP 提示放进 Dock；Media 曲名换行不截断、右侧 Recently played（副屏自己记）；图例标记画出来并居中；Dock 页签与 Dock 同心圆角；Slot 卡片 Context 放大，多于 4 个 slot 时按活动排序、超过 4 个活动切紧凑模式；离线页用电源灯、HDMI、USB、上位机四步显示开机进度，因为按下电源键灯就亮，BIOS 训练可能很久。
- 封面和应用列表已合并进 main（`434b30c`，合并 `8f28408`）：kvmd 改为 poll 等待 HID 报告，请求上限 48 KiB（回复 16 KiB）；上位机发最大 256 px、24 KiB 的 baseline JPEG 封面，发送失败的封面不再重发；应用列表 24 行；主线 LVGL 用 TJpgDec 解 JPEG（解码结果不进缓存，每次重绘都重解）。已验证：kvmd 132 项（仅 WSL 缺 libturbojpeg 的既有失败）、上位机 313 项、mock 98 项、副屏原生和 ARM 构建、fixture 截图。实板吞吐和 T113 上的 JPEG 解码耗时未测。
- 原型代理：LVGL 在 `.worktrees/panel-lvgl`（`feat/panel-lvgl-e2`），Qt 在 `.worktrees/panel-qt`（`feat/panel-qt-e2`），按 IMPLEMENT.md 实现并截图到 `software/app/dashboard/prototypes/screens/`。
- 外壳渲染已提交：`hardware/enclosure/render.py`，配色取自 `viewer.html`，图在 `hardware/enclosure/renders/`。README 的三张架构图改为 `docs/diagrams/diagrams.py` 生成的 SVG（中英各一套），新增「指向性收音」一节，硬件描述按 PCB2 改正。
- 剩余：LVGL 和 Qt 两个代理完成后审查、构建、对照截图，分别提交；机箱按键改作上、下、确认见软件进度 TODO。
- 接手入口：`build/dashboard-design/IMPLEMENT.md`、`.worktrees/panel-lvgl` 和 `.worktrees/panel-qt` 的 `git status`。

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
