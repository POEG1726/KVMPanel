# KVMPanel 软件交接

最近五项有实际进展的软件工作，最新一项在顶部。全项目状态见 [软件进度](docs/software-progress.md)。

## 副屏 E2 设计稿、原型、协议字段与公用显示层

核对日期 2026-12-13。

- 设计稿 `build/dashboard-design/pages.html` 定稿到可实现（不提交），实现说明 `build/dashboard-design/IMPLEMENT.md`，参考截图在同目录 `shots/`。这一轮按用户意见改过：Load 和 VRAM、应用列表不带占用条；MCP 提示放进 Dock；Media 曲名换行不截断、右侧 Recently played（副屏自己记）；图例标记画出来并居中；Dock 页签与 Dock 同心圆角；Slot 卡片 Context 放大，多于 4 个 slot 时按活动排序、超过 4 个活动切紧凑模式；离线页用电源灯、HDMI、USB、上位机四步显示开机进度，因为按下电源键灯就亮，BIOS 训练可能很久。
- 封面和应用列表已合并进 main（`434b30c`，合并 `8f28408`）：kvmd 改为 poll 等待 HID 报告，请求上限 48 KiB（回复 16 KiB）；上位机发最大 256 px、24 KiB 的 baseline JPEG 封面，发送失败的封面不再重发；应用列表 24 行；主线 LVGL 用 TJpgDec 解 JPEG（解码结果不进缓存，每次重绘都重解）。已验证：kvmd 132 项（仅 WSL 缺 libturbojpeg 的既有失败）、上位机 313 项、mock 98 项、副屏原生和 ARM 构建、fixture 截图。实板吞吐和 T113 上的 JPEG 解码耗时未测。
- 原型代理：LVGL 在 `.worktrees/panel-lvgl`（`feat/panel-lvgl-e2`），Qt 在 `.worktrees/panel-qt`（`feat/panel-qt-e2`），按 IMPLEMENT.md 实现并截图到 `software/app/dashboard/prototypes/screens/`。
- 外壳渲染已提交：`hardware/enclosure/render.py`，配色取自 `viewer.html`，图在 `hardware/enclosure/renders/`。README 的三张架构图改为 `docs/diagrams/diagrams.py` 生成的 SVG（中英各一套），新增「指向性收音」一节，硬件描述按 PCB2 改正。
- LVGL 原型在 `feat/panel-lvgl-e2`（最新 `6623e45`，未合入 main）：设计差异基本补齐（卡片背景模糊、去饱和、中文 Noto Sans SC 子集、三个新协议字段），输出改走 kdisp（`9485f34`），机箱按键 `key` 消息（`105ccda`）。PC 单核 CPU 1.6–3.0%，45 张截图经 kdisp 重拍，x86 和 Buildroot ARM（带 disp2）0 警告。差异和待办见该分支 `prototypes/lvgl/NOTES.md`、性能见 `BENCH-E2.md`。按键界面是按 E2 风格自定的；焦点框用户已选 B（Dock 强调色 2 px 细环、离控件 3 px、同心圆角，两个原型一致，LVGL `37af1f6`、Qt `51d6215`），上板实测时再试 D（柔光晕）；曲线改用 kchart 直接绘制（`6623e45`，同批对比 Home R CPU 2.8% → 2.0%、每次刷新 2.90 → 2.24 ms、RSS 少 3 MB）；触控和窗口按键没实际点过；板上未跑。
- Qt 原型在 `feat/panel-qt-e2`（最新 `980d03e`，未合入 main）：裁剪版 Qt 6.8.5（`e658c5a`，`qt-min.sh`、`TRIM.md`），musl 静态链接成 20.9 MB 单个 ARM 可执行文件（`030e295`）；输出改走 kdisp（`5b8a428`，删掉自己的 glow 和合成、`--fb`）；机箱按键、板上 evdevtouch 触摸（offscreen 下用不画东西的全屏窗口接触摸，第一根手指转鼠标）、中文回退字体查找、隐藏页面移出场景（原来每帧 sync 1.6–1.8 ms）、状态点闪烁量化到 10 Hz（`f78d39f`）。PC 单核 CPU 1.5–2.5%（和 LVGL 1.6–3.0% 相当），RSS 74–90 MB；39 张截图经 kdisp 重拍。四个构建（系统 Qt、x64 裁剪版、armhf 共享和静态）0 新警告，静态版 qemu-arm 下跑通。没实测的：开发窗口键盘（不能开 WSLg 窗口）、真实触摸屏方向（板上再定 `:rotate`/`:invert`）、板上 CPU。焦点框已改成用户选的 B 样式（`51d6215`），上板时试 D；曲线改用 kchart 的 `QSGRenderNode` 直接绘制（`980d03e`，同批对比 Home 每次刷新 6.3 → 5.1 ms、AI 0.74 → 0.49 ms、Home RSS 少 6 MB，CPU 平均在 top 分辨率内不变；解码图渐变改成和设计一样从折线最高点开始）；10 Hz 闪烁待用户认可；中文字体部署方式（装 `fonts-noto-cjk` 或程序旁放 SC 字体）待定，见 `TRIM.md`。
- 协议字段已合入 main（`2c0cb54`，合并 `2b6efb5`，已推送）：`companion.hardware`、配额 `plan`、`mcp.detail`；上位机读本机部件短名和套餐名。kvmd 141 项（仅既有失败）、mock 99 项、上位机 337 项通过。上位机发布目录 `build/host` 之前停在 12-08 的旧版（还要求 USB 登录），2026-12-13 已重新发布（发布要把 VS Installer 目录加进 PATH，NativeAOT 链接要找 `vswhere.exe`）。两个原型还没接这三个字段。
- 公用显示层 kdisp 在 `feat/panel-display`（`software/app/dashboard/display`）：背景放 VI 层由 DE 放大，前景放 UI 层只拷贝或旋转变化区域，息屏关层停算；板上用 disp2 的 `/dev/disp`、dma-heap、fb0 垂直同步，PC 上软件模拟。PC 测试、ARM 交叉编译和 qemu-arm 测试通过，实板未测。用户定分层、DE2、G2D 都在这里统一做，不在原型里各做。之后进 main 的改进：旧内核头文件兼容（`51a8287`）、变化区域表 64 块并按最小面积合并（`ee8dad7`）。
- 公用曲线模块 kchart 在 main（`ed12ae1`，`software/app/dashboard/chart`）：设计稿三种曲线（行内小曲线、大曲线、解码图）的框、网格、填充和抗锯齿折线，在框架给的重绘区域里直接画进 kdisp 画布，直通和预乘两种目标；两个原型各自静态编进去，上板仍可分开测。`kc_test` 在 x86 和 qemu-arm 下全部通过（分块绘制等于整体绘制、裁剪、缺测、超量程、最新在左），ARM 交叉编译 0 警告；PC 单核画 21 条小曲线加 3 张 600×320 大曲线约 2.4 ms。
- 剩余：两个原型上板实测（CPU、RSS、触摸方向，曲线在 A7 上的耗时），再按实测做软件进度 TODO「副屏性能优化」里的几项（背景降频或放第二核、旋转拷贝、Home 大刷新错开和 NEON、LVGL AI 页 30 Hz）；G2D 的 RGB 接口等用户决定（打开厂商 `/dev/g2d` 或给 V4L2 前端补 RGB）；Claude 额度是否改用 Orca 的 OAuth 用量接口（能显示 Fable 周额度）等用户决定；比较完上板结果后选定框架，把实现移进主线。
- 接手入口：`software/app/dashboard/display/README.md`、`build/dashboard-design/IMPLEMENT.md`、`.worktrees/panel-lvgl`、`.worktrees/panel-qt` 和 `.worktrees/panel-display` 的 `git status`。

## T113 显示栈换成厂商 disp2，加用户态 DMA 缓冲区（补丁 0016）

核对日期 2026-12-13。

- 用户决定用 Allwinner disp2（AvaotaSBC/linux 7c2a339）替换主线 sun4i-drm，DE2 能力全部开放：DISP0 的 VI、UI 两通道各 4 层并都能缩放，增强，写回，PQ。T113 不支持 SMBL；需要按内容调亮度时，等确认面板后再考虑面板自带的 CABC（DCS 0x55）。TD4322 command mode、PD14 GPIO TE（含丢 TE 时的 hrtimer 补发）、LP 命令与帧互斥和 DCS 背光都在 disp2 里重写。设备树 `kvmpanel-display.dtsi` 改成 `disp` + `lcd0` 节点，主线 DE2/DSI 节点禁用，`lcd_used = <0>`。配置在 `kvmpanel-display.fragment`，`kvmpanel-dsi.fragment` 和补丁 0001/0002/0004 只作旧路径保留。
- 用户态接口：`/dev/fb0`、`/dev/disp`（`include/uapi/video/sunxi_display2.h`，现在能给用户态编译），没有 DRM。缓冲区来自 `/dev/dma_heap/system`、`/dev/dma_heap/default_cma_region`、`/dev/udmabuf`，以及 `FBIOGET_DMABUF` 导出的 fb；按 fd 交给图层或 G2D。disp2 和 G2D 的 dma-buf 导入改成双向映射，使用 `_unlocked` 调用，并拒绝不连续的缓冲区。G2D 的改动已补进 0015。
- 已验证（只有构建）：0001–0016 在干净树上依次应用且与构建树一致，组合 `zImage` 0 错误 0 警告，disp2 编成模块能链接，用户态测试程序编过，`dt-validate` 只剩 4 条既有告警。构建树在 WSL `~/work/KVMPanel/upstream/linux-disp2`（基准树 id 记在 `.git/kvmpanel-base-tree`，`git add -A; git diff --cached <id>` 生成 0016），输出在 `build/linux-disp2`、`build/disp2-fresh`。
- 剩余：实板探测和 IOMMU、PLL_VIDEO0 实际频率、启用 lcd0 后的 TE/看门狗/背光/fb0 显示、heap 缓冲区作为图层和 G2D 输入。副屏的显示层要按 `/dev/disp` 图层 ioctl 写，不是 DRM。
- 接手入口：[显示说明](docs/linux-6.18.md#mipi-dsi)、[用户态 DMA](docs/linux-6.18.md#用户态-dma-缓冲区)、[补丁 0016](software/os/linux/patches/0016-sunxi-t113-disp2.patch)。

## T113 G2D 驱动移植（补丁 0015）

核对日期 2026-12-13。

- 从 sunxi-mainline 6.18.39 快照 `78e6518e7` 移植 G2D 到 6.18.64：只带 T113 用的 `g2d_rcq` 后端和 V4L2 mem2mem 前端，新增绑定，组合 DTS 启用 `&g2d`，配置片段 `kvmpanel-g2d.fragment`（厂商 `/dev/g2d`、hwspinlock、sync fence 都关）。改了互相引用导致的 Kconfig 耦合、与 sun8i-rotate 的符号重名、时钟 unprepare、缺原型警告和模块的 `DMA_BUF` 命名空间；2026-12-13 又补了 dma-buf fd 导入（`_unlocked` 调用、拒绝不连续缓冲区、最大段长）。
- 已验证：0001–0015 在干净树上依次应用，ARM `zImage` 0 警告，G2D 编成模块也能链接，组合 DTB 的 G2D 节点 `dt-validate` 无告警。构建树在 WSL `~/work/KVMPanel/upstream/linux-g2d`，输出在 `build/linux-g2d`、`build/linux-g2d-modules`。
- 剩余：实板探测、`v4l2-ctl` 缩放和 90° 旋转、中断与 IOMMU 访问；还没有应用用它。Dashboard 要用 G2D 画 RGB，得先决定开厂商接口（有任意物理内存映射）还是给 V4L2 前端补 RGB 格式。
- 接手入口：[G2D 说明与实板命令](docs/linux-6.18.md#g2d-2d-加速)、[补丁](software/os/linux/patches/0015-sunxi-t113-g2d.patch)。

## 机箱按键改作上、下、确认；上位机英文化与 USB 免登录

核对日期 2026-12-12。

- 机箱按键已合入 main（`00bcc84`，合并 `f244274`）：kvmd 手势层、配置 `function_key` 改为 `keys` 并迁移、panel socket `key` 消息、mock、网页「机箱按键」页、上位机设置。已验证：kvmd 全量（仅既有 `mcp::image` 因 WSL 缺 libturbojpeg 失败）、`keys_sim.py`、mock 99、网页 197、上位机 313。实板手感未测，副屏部分待 E2 原型合并。设计见 `docs/superpowers/specs/2026-12-12-case-keys-design.md`。
- 上位机调整已合入 main（`3882ef0`，合并 `f7188b3`）：英文界面、概览单列、下拉框箭头光标（预防性修复，待实机确认）、删掉采集显示器设置（固定主显示器）、USB 伴随通道免登录（kvmd 删 `auth.login`/`auth.password`，HTTP 不变）。上位机 312 项、kvmd 全量通过（仅既有 libturbojpeg 失败）。
- 下一步：协议加三个字段，副屏原型已按这三个字段做：伴随消息 `hardware`（CPU、GPU、内存、主板、硬盘名）、额度项 `plan`（套餐名）、`mcp` 消息 `detail`（AI 正在做的动作）。要改契约、kvmd、上位机。
- 上位机原有遗留：实板 USB（卡片发布、板端 RPC、Download/COMM 升级）、真实 BCLK 写入（默认不编译）、需管理员的传感器未在实机验证。
- 接手入口：`.worktrees/host-ui` 的 `git status`；[上位机说明](software/app/host/README.md)；`software/app/host/` 下 `dotnet test KVMPanel.Host.slnx`。

## STC8 与 T113 系统心跳（固件 1.4）

核对日期 2026-12-09。

- 用户要求：只做系统级心跳并且双向，T113 卡死时 STC 直接断电重启，超时 10 s，由专用小服务发送；应用异常由 systemd 重启应用。STC 新增 `CMD_HEARTBEAT`（8）和 `CMD_RESTART`（9，值 1 为保持式、0 为断电式），看门狗延长到约 6.83 s，版本 0x0104。STC 停止应答时，服务拉高 UPDATE_HOLD，等它重新接管后释放；`restart` 也在 HOLD 下进行，T113 不断电。T113 侧在 `kvmpanel-stc-power` 中新增 `heartbeat` 和 `restart` 子命令；Debian 新增 `kvmpanel-stc-heartbeat.service` 并在构建镜像时启用。Buildroot 没有加 init 脚本。
- 已验证（离线）：SDCC 构建 6582 B / 7936 B，栈 146 B；`make test` 通过新增的心跳和两种重启测试；伪终端模拟 STC 时服务收发、失联时的 HOLD 接管与释放、两种重启、锁共享和 SIGTERM 解除正常；ARM 交叉编译无警告。没有实板，没有重建 Debian 镜像，也没有在 QEMU 中跑服务。
- 结论：STC8G1K08A 没有温度传感器，IO 也已用满。T113 THS 已由 kvmd 每 1 s 读取（`soc_temp_c`），降频和告警等措施以后再定。
- 剩余：实板先验证 UPDATE_HOLD 的三条保持路径，再烧录 1.4，测冻结 T113 10 s 后的断电重启、HOLD 下 STC 复位时 T113 不掉电、三种复位原因，以及关机和重启时的解除。需要时让 kvmd 或副屏显示上电原因（目前只写服务日志）。T113 无法硬件复位 STC，只能等 STC 自己的看门狗复位。
- 接手入口：[系统心跳](software/firmware/stc8/README.md#系统心跳与互相重启)、`software/os/buildroot/package/kvmpanel-stc-power/main.c`。
