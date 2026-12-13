# Dashboard

板端使用 LVGL 9 和 Linux framebuffer。默认页面为 Home、AI、Apps、Media、Settings。左右滑动切页，上下滑动滚动当前页。Windows 上位机可以调整页面顺序、显隐和启动页。Settings 始终可滑到，默认 FUNC 短按进入或返回原页，长按开关屏幕。离线或 FUNC 息屏后，第一下触摸只唤醒屏幕。 [物理功能键消息](../api/README.md#副屏-panel-socket)

板上新的显示路径是公用显示层 [kdisp](display/README.md)：背景色光和前景分放 DE2 的 VI、UI 两层，由硬件混合，LVGL 和 Qt 前端只画前景。下面的主线 LVGL 仍走 fbdev，接 kdisp 的适配还没做。

- **Home** 显示本地时钟、日期、PC 连接和电源状态、正在播放的媒体及 CPU、GPU、内存和系统指标。电脑遥测离线时显示板子自身状态，确认电脑关机时可短按开机。横屏（`right`/`left`）按方案 B 排三列（宽度约 1.1 : 1 : 1，铺满整屏）：CPU 列在数值行下方画 60 秒占用（0–100 %）和主温度（30–95 °C）曲线，GPU 列画占用（0–100 %）和功耗（0–600 W）曲线，第三列依次是内存和系统，图例写明各自量程；曲线最新在左、每秒最多采样一次、缺值画空点，离线时清空。方向在运行时改变会重排。竖屏仍是四组从上到下堆叠，不画曲线。离线时横屏把板卡状态和开机键并排放到状态行下方，竖屏从上到下堆叠。2026-12-08 原生与 ARM 静态构建无新警告，用 `panel_fixture.py` 截图夹具检查了横屏在线、竖屏在线、横屏离线和竖屏离线四张画面（工具见下）。
- **AI** 只做横屏，配色、字体和元素照 Basalt 网页（Geist / Geist Mono，见 [字体说明](lvgl/fonts/README.md)），代码在 `lvgl/llm_view.c`。顶栏是 Basalt 字标、模型名、状态（生成时显示阶段文字）和槽位、上下文、首字延迟。模型在线时分三栏：解码大字（实时时按 Basalt 的热度色阶着色）和 60 秒曲线；SLOTS 栏是 4 张上下排列的横向卡片，每张显示 slot 名称和状态（Idle、Reading、Decoding）、解码速度（不在解码时显示上次请求，标 `last`）和上下文已用/上限及进度条（低于 70% 绿、70–90% 黄、90% 以上红）；专家驻留各层占比、六边形专家图（亮度是近期热度，橙色描边表示从内存读取）和显存驻留数。曲线和专家图画在只随数据重绘的 canvas 上，最新在左。服务离线、没加载模型、加载中、休眠和没有 PC 数据时，三栏换成居中的大标题、说明和大按钮，加载中在左侧显示进度圆环和百分比；离线且上位机配了启动命令时显示「Start Basalt」，没加载模型时显示「Load model」，这两种情况下说明下方另起一行显示按钮会拉起的模型（`next_model`，即上位机设置的默认模型）。按下后按钮停在「Starting/Loading…」直到状态变化，5 秒内 kvmd 没接受显示「Request refused」，5 分钟没变化显示「No response from Basalt」。页面看到状态从加载中变为在线时，弹出「MODEL LOADED in N s」卡片（弹出时 Basalt 区域先留空让弹窗醒目，3 秒后弹窗在 0.25 秒内淡出，下面的内容同时淡入；点一下立即关闭），耗时取上位机的 `load_s`。模型从 Basalt 的休眠（idle-sleep 或多模型切换时停在内存里）回到在线时弹同样的卡片，标题是「MODEL AWAKE」：唤醒期间看到过加载中就带耗时，唤醒快到轮询没看到（直接从休眠变为在线）时只显示标题和模型名。底部 AI LIMITS 按提供方分成两张稍亮的卡片（Codex、Claude Code），卡片标题旁是最近一次重置的倒计时，下面一行并排各时间窗口的名称、进度条和用量（每家最多 3 个窗口，不再显示每个窗口的重置时刻）；≥90% 用橙色，超过 10 分钟的旧读数变暗，到重置点后用量显示 `-`，卡片标题旁显示等待新样本。全局默认字体也换成 Geist，`·`、`—` 不再显示方框。2026-12-08 原生与 ARM 构建无警告，用临时 LVGL 截图夹具检查了 1920×1080 的生成、离线（有/无启动命令）、未加载和加载中画面，以及加载完成弹窗的动画帧；面板上的实际字号和动画流畅度还没在实物上看过。
- **Apps** 显示应用名、CPU、内存、I/O 和 GPU，点列标题切换降序排序。I/O 是 Windows 进程总读写吞吐，也可能包含非磁盘操作。
- **Media** 显示歌名、来源、播放进度及有数据时的封面。上一首、播放或暂停、下一首请求经 `kvmd` 交给 Windows 上位机。封面按原尺寸显示，接受最大 256×256、24 KiB 的 baseline JPEG（LVGL 的 TJpgDec 经内存文件系统读取）或 PNG（lodepng），解码前检查文件头，progressive JPEG 和超尺寸图不显示。TJpgDec 不进图像缓存，每次重绘封面区域都重新解码；PNG 解码后的 256 KiB 进缓存（`LV_CACHE_DEF_SIZE` 为 512 KiB）。2026-12-12 原生与 ARM 静态构建无新警告，`panel_fixture.py --cover=<文件> --page=media` 截图确认 256 px JPEG（含 Windows WIC 编码的同款）和 PNG 正常显示，progressive 和 300 px JPEG 被隐藏，`--page=apps` 显示 24 行应用；实板显示和解码耗时未看。 [Dashboard 数据](../api/host-agent.md#dashboard-数据)
- **Settings** 可配置方向、指标显隐和远程 KVM 开关，也可在本地重新启用 USB 管理并应用。手动亮度由 `kvmd` 设置背光并同步配置，FUNC 可按 10 个百分点轮换 10% 到 100% 的亮度。

在 KVM 网页应用 USB 麦克风后，Home 显示音频桥正在启动、已就绪或不可用，PC 遥测离线时也会显示。 [USB 音频](../../../docs/linux-6.18.md#麦克风与-usb-音频)

## 构建与启动

用 LVGL v9.6.0 源码和现有 Buildroot 的 ARM 工具链构建静态二进制。cJSON v1.7.19 沿用 LVGL 原型附带的源码和许可证。

```sh
work="$HOME/work/KVMPanel"
host="$work/build/buildroot-plan2/host/bin"
cmake -S software/app/dashboard/lvgl -B "$work/build/dashboard-board" -G Ninja \
  -DCMAKE_SYSTEM_NAME=Linux -DCMAKE_BUILD_TYPE=MinSizeRel \
  -DCMAKE_C_COMPILER="$host/arm-linux-gcc" -DCMAKE_CXX_COMPILER="$host/arm-linux-g++" \
  -DCMAKE_EXE_LINKER_FLAGS=-static
cmake --build "$work/build/dashboard-board"
```

板端默认打开 `/dev/fb0` 与 `/run/kvmd/panel.sock`。`KVMPANEL_FRAMEBUFFER` 和 `KVMPANEL_PANEL_SOCKET` 可覆盖路径，`KVMPANEL_TOUCH` 指向实际触摸输入设备。LVGL 使用单个 24 扫描行绘制缓冲，帧缓冲由内核提供。可用 `KVMPANEL_HEADLESS=1` 在无需 framebuffer 的环境运行模拟。 [LVGL 源码](https://github.com/lvgl/lvgl)

无屏截图排查布局：`KVMPANEL_HEADLESS_SIZE=WxH` 设定逻辑分辨率（默认 800x480，横屏布局用 1080x1920 配方向 `right`）；`KVMPANEL_SNAPSHOT=/path/file.ppm` 加 `KVMPANEL_SNAPSHOT_MS=<ms>`（默认 3000）在启动若干毫秒后把活动屏幕存成二进制 PPM，截图随屏幕旋转（方向 `right` 的 1080x1920 屏输出 1920x1080），并在 stderr 打印 `snapshot: <path>`。`lvgl/tools/panel_fixture.py <socket> [方向] [--offline] [--cover=<文件>] [--page=<页>]` 起一个冒充 kvmd 的 Unix socket，按 panel 协议先推 `config` 和 `board`，再每 200 ms 推一条正弦变化的 `telemetry`（`--offline` 只推 `config` 和电脑关机的 `board`；`--cover` 另每秒推一条带该封面文件和 24 行应用的 `companion`；`--page` 指定起始页 home、ai、apps 或 media），用 `KVMPANEL_PANEL_SOCKET` 指到它即可喂给副屏。`lvgl/tools/ppm2png.py <in.ppm> <out.png>` 用标准库 zlib 写最小 PNG，把 PPM 转成 PNG 方便查看。

MCP 正在执行输入、电源或介质操作时，顶部横幅显示密钥名称和停止按钮。按钮经本地 panel socket 发送 `mcp_stop`，收到成功回复后隐藏横幅，失败时可重试。原生和 ARM 静态构建通过，无屏模拟检查了横幅、息屏遮罩、停止消息和失败后的重试。常用中文由 LVGL 自带的思源黑体提供，横幅专用字形来自 Noto Sans SC 2.004 子集。 [字形源码](https://github.com/notofonts/noto-cjk/tree/main/Sans/SubsetOTF/SC) · [字体许可证](lvgl/NotoSans-LICENSE)

Debian 镜像可带上 Dashboard 服务，详情见 [镜像构建](../../os/debian/README.md)。原生及 ARM/QEMU 已验证 Unix socket 接收、动态指标、离线状态和四个屏幕方向。实板触摸、色彩、渲染速率及内存峰值待测。

物理 FUNC 已通过原生与 ARM 副屏构建。无屏测试覆盖进入和退出设置、息屏遮罩与唤醒、恢复远程 KVM 和 MCP 停止。原生副屏连接 `kvmd --sim` 的 Unix socket 后，模拟短按触发了副屏的指标清单请求。

原型在 `feat/panel-proto`、`feat/panel-slint` 和 `feat/panel-qt`。板端在 Home 下按组显示指标列表。原型动画、曲线排版和横屏方案 B 留在对应分支。 [软件进度](../../../docs/software-progress.md)
