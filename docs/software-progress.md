# KVMPanel 软件进度

最近更新 2026-12-13。实板验证以实际测试记录为准。最近五项软件工作的接手入口见 [HANDOFF.md](../HANDOFF.md)。

## 已完成

- **副屏协议加硬件名、套餐名和 MCP 动作描述**。2026-12-13（`2c0cb54`，合并 `2b6efb5`）。panel 契约 `companion` 加 `hardware {cpu,gpu,memory,board,disks}`，配额每项可带 `plan`，`mcp` 加 `detail`（按键组合、鼠标位置、电源和介质动作的短描述，`type_text` 只给字数）。kvmd 接收并保留 `hardware` 75 秒，网页状态不变。上位机从注册表、SMBIOS 和磁盘 IOCTL 读部件短名（不用 WMI、不要管理员），按配额节奏发送，旧板端拒收时本次连接不再发；Codex 套餐取 `planType`，Claude 套餐只读 Claude Code 凭据里的 `subscriptionType`、`rateLimitTier`，不读令牌。已验证：kvmd 141 项（仅既有 `mcp::image` 失败）、mock 99 项、上位机 337 项、构建 0 警告；本机读出 Ryzen 9 9950X3D、RTX 5090、DDR5-6000 4×32G、主板和 4 块盘。两个原型还没接这三个字段；实板未测。 [Dashboard 数据](../software/app/api/host-agent.md#dashboard-数据)
- **T113 显示栈换成厂商 disp2，加用户态 DMA 缓冲区（补丁 0016，代码与构建）**。2026-12-13。用户决定用 Allwinner disp2（AvaotaSBC/linux 7c2a339 的 5.15 BSP）替换主线 sun4i-drm，解锁 DE2 全部能力：DISP0 的 VI、UI 两通道各 4 层并都能缩放，VI 通道增强和 LBC，两路写回，PQ 接口，TCON LCD/TV 和 DSI 4.0（特性表里 T113 不支持 SMBL）。在 disp2 里重写了 TD4322 command mode 面板、PD14 GPIO TE（边沿触发一帧，丢 TE 时 hrtimer 补发）、LP 命令与帧传输互斥和 DCS 背光（`/sys/class/backlight/lcd0`）；设备树改成 `allwinner,sunxi-disp` + `sunxi-lcd0` 节点，用主线 CCU 时钟、IOMMU master 2，主线 DE2/DSI 节点禁用，lcd0 暂不启用；新增两个绑定。用户态接口是 `/dev/fb0` 和 `/dev/disp`，没有 DRM。用户态 DMA：打开 system/CMA dma-buf heap 和 udmabuf；disp2 导入外部 dma-buf 改为双向映射（原来会作废 CPU 写进缓存的内容）、用 `_unlocked` 调用、拒绝不连续缓冲区；`FBIOGET_DMABUF` 能导出 fb；uAPI 头文件能给用户态编译。G2D 的 fd 导入做了同样修改，补进 0015。已验证：0001–0016 在干净树上依次应用且与构建树一致，组合 `zImage` 0 错误 0 警告，disp2 编成模块能链接，用户态测试程序用导出的头文件编过，组合 DTB `dt-validate` 只剩 4 条既有告警。QEMU 无 DE 模型，未模拟；实板未测（见 TODO）。 [显示说明](linux-6.18.md#mipi-dsi) · [用户态 DMA](linux-6.18.md#用户态-dma-缓冲区)
- **T113 G2D 驱动移植（补丁 0015，代码与构建）**。2026-12-13。从 sunxi-mainline 6.18.39 快照移植 G2D 到 6.18.64，只带 T113 的 `g2d_rcq` 后端和 NV12 缩放/旋转的 V4L2 mem2mem 前端，新增绑定，组合 DTS 启用节点，配置片段 `kvmpanel-g2d.fragment`，厂商 `/dev/g2d` 接口关闭。修了核心与前端互相引用的 Kconfig 耦合、与 sun8i-rotate 的符号重名、时钟 unprepare、默认级别的缺原型警告和模块缺 `DMA_BUF` 命名空间。已验证：0001–0015 在干净树上依次应用，ARM `zImage` 0 警告，G2D 编成模块也能链接，`W=1` 剩 6 条厂商代码警告，组合 DTB 的 G2D 节点 `dt-validate` 无告警。QEMU 无 G2D 模型，未模拟；实板未测（见 TODO）。 [G2D 说明](linux-6.18.md#g2d-2d-加速)

- **上位机界面改英文、概览单列、USB 免登录**。2026-12-12（`3882ef0`，合并 `f7188b3`）。界面、托盘和通知改英文；概览改为单列通栏卡片；下拉框和列表项显式用箭头光标（I 形光标在 demo 里没复现，修复属预防，待实机确认）；删掉 KVM 采集显示器设置，固定按主显示器换算坐标，旧设置值忽略；USB 伴随通道不再需要账号：kvmd 删掉 `auth.login`、`auth.password`，`usb.companion` 开着时直接处理配置、USB 切换和升级，HTTP 登录和权限不变，升级仍用一次性凭证。旧上位机连新板端会失败，新上位机遇到旧板端提示先升级板端。已验证：上位机 312 项、no-incremental 构建 0 警告，kvmd 全量（仅既有 `mcp::image` 失败），demo 截图。实板 USB 未测。

- **机箱按键改作上、下、确认（kvmd、契约、网页、上位机）**。2026-12-12。`keys.rs` 在确认键态上加手势层：▲▼ 导航（60 ms 合键窗口、400/120 ms 连发），确认松开时分确认和返回（700 ms，先发 `back_hint`），按住确认加 ▲▼ 调亮度（10–100，每档 10），▲+▼ 短按执行 `keys.chord_tap`（默认开关屏幕），按满 2 s 执行 `keys.chord_hold`（默认只做 MCP 急停）并推送 `chord` 进度；息屏时第一次按键只唤醒，按住 ▲+▼ 例外。配置 `function_key` 改为 `keys`，旧配置的 `long` 为急停或暂停 KVM 时迁到 `chord_hold`。panel socket 新增 `key` 消息，mock、网页「机箱按键」页和上位机设置已跟进。已验证：kvmd 全量（仅既有 `mcp::image` 因 WSL 缺 libturbojpeg 失败）含 12 项按键单测和迁移测试、`keys_sim.py` 两轮模拟、mock 99、网页 197 及类型检查、上位机 313。实板手感（合键窗口、连发间隔）未测；副屏部分见 TODO。 [按键设计](superpowers/specs/2026-12-12-case-keys-design.md)

- **STC8 与 T113 系统心跳（固件 1.4，离线）**。`kvmpanel-stc-heartbeat.service` 每 1 s 发心跳，STC 满 10 s 没收到就断电重启，不写 Flash。关机、重启、ISP 和停止服务前都会解除。STC 停止应答时，T113 拉高 UPDATE_HOLD，等 STC 看门狗复位（1.4 起约 6.83 s）并重新接管后释放。`restart` 在 HOLD 保持下复位 STC，T113 不断电；`--power-cycle` 是断电式后备。回复中带本次上电原因。STC8G1K08A 没有温度传感器，板温先用 T113 每 1 s 读的 THS。已验证：SDCC 构建（6582 B）、状态机主机测试，以及伪终端下的服务收发、STC 失联时的 HOLD 接管与释放、两种重启、锁共享、SIGTERM 解除和 ARM 交叉编译。实板和 Debian 镜像都没测（见 In Progress 的 STC8 项）。 [系统心跳](../software/firmware/stc8/README.md#系统心跳与互相重启)
- **USB/IP 远程设备透传（软件）**。操作者电脑上的 USB 设备经 USB/IP 导入 KVM，由 `kvmpanel-usbproxy` 挂到 `vhci_hcd` 并作为 USB0 的附加功能交给被控 PC；kvmd 按快照事务切换组合，失败、断开或重启后恢复；网页「远程 USB 设备」区列出、探测、预演和连接。普通 HID 接口（FIDO2/U2F）走 `f_hid`，其他接口走 FunctionFS（ep0 请求转发、按包搬运、补零长度包）。计划 11 个任务全部合入（最后为 T10 冒烟 0b59052、HID 中断 IN 去掉超时 b6b2e06、T11 FunctionFS 3c3cf0f）。已验证：WSL kvmd 全量（仅既有 `mcp::image`）、代理 37 项、网页 196 项和构建；QEMU（6.18.64 + Buildroot plan2）里假服务器 → VHCI → 代理 → gadget → dummy_hcd 主机：CTAPHID INIT 回 nonce、FunctionFS 批量回环 512/1000/64 字节、服务器断开后代理退出并释放端口、默认组合恢复，连跑三次稳定。实板未测（见 In Progress）。 [透传说明](linux-6.18.md#usbip-透传) · [透传设计](superpowers/specs/2026-12-07-usb-passthrough-design.md)

- **Home 横屏方案 B**。横屏时 Home 的指标分 CPU、GPU、内存加系统三栏（约 1.1 : 1 : 1），CPU 和 GPU 栏底部各一张 60 秒曲线（占用/温度、占用/功耗，固定量程，最新在左）；离线时开机按钮和板子状态卡并排；竖屏不变。新增无屏截图（`KVMPANEL_HEADLESS_SIZE`、`KVMPANEL_SNAPSHOT`）和冒充 kvmd 的 `lvgl/tools/panel_fixture.py`。已验证：原生和 ARM 构建无警告，1920×1080 横屏、横屏离线和 1080×1920 竖屏截图。实板未看。 [Dashboard](../software/app/dashboard/README.md)

- **GTCRN 后滤波运行时切换**。`KVC1` 第 9 字节选后滤波，`KVK1` 多一个标志字节（内置/生效）；kvmd 存 `microphone.postfilter`（默认 `wiener`），兼容旧固件的 2 字节回复；HID 配置回复的对象改名 `microphone_report`，不再和 REST 的 `microphone_status` 字符串同名；Windows 上位机加「后滤波」下拉框。XCC 固件默认编入 GTCRN。已验证：阵列库主机测试和 neural、t113-amp 三种主机变体、xt-gdb 模拟器中途切换（与主机逐字节一致，GTCRN 段 −74.2 dB）、kvmd 全量（仅既有 `mcp::image`）、Mock 98、网页 196、Windows 构建和夹具。上位机新下拉框未截图，实板未测。 [GTCRN 说明](../software/firmware/gtcrn/README.md)

- **OCR 级联升级规则（WSL）**。`bench.py --escalate` 加逐字最低概率和难行模式两类规则及 `--prefer-fallback`。`min(0.5)` 只升级 9.8% 的行，3 元组 F1 从 95.8 到 96.5，耗时和原规则相同；没有规则能比 tiny 检测 + small 识别明显更快地达到 97.3，选择不变。板上太慢时可退到 `min(0.5)` 级联。 [级联升级规则](../software/ocr-bench/README.md#级联升级规则2026-12-08)

- **Dashboard 本地 LLM 卡片（AI 页）**。Windows 上位机每秒读本机 Basalt（`KVMPANEL_LLM_URL`，默认 `http://127.0.0.1:8080`）的 `/health`，模型在线时再读 `/metrics`、`/slots`，随卡片快照发 `llm`：服务离线、在线没模型、加载中、休眠，或模型在线时的解码/预填速度、60 秒解码曲线、阶段文字、4 个 slot 的状态/速度/上下文、专家驻留和专家图，以及上位机计时的加载耗时 `load_s`。kvmd 按 6 秒超时保存。副屏 AI 页照 Basalt 网页重做（Geist 字体，只做横屏）：解码大字和曲线、SLOTS 横向卡片列表、专家图，底部按 Codex/Claude 分卡片的额度；停机状态是大标题、大按钮和加载圆环，加载完成弹出耗时卡片（Basalt 区域先留空，3 秒后弹窗淡出、内容淡入），从 Basalt 休眠唤醒时同样弹「MODEL AWAKE」（看到唤醒的加载过程才带耗时）。离线时可点「Start Basalt」（命令在上位机设置窗口的「Basalt 启动命令」里填，存注册表 `BasaltStart`），未加载时点「Load model」（`POST /v1/load`），走 `llm_control` → kvmd 排队 → 上位机确认。多模型：上位机在线时读 `/v1/models`，设置窗口「默认模型」从中选（存 `BasaltModel`），Load 和离线 Start 都用它；Start 后 Basalt 若先自动加载了别的模型，上位机等它加载完再换成默认模型；卡片的 `next_model` 让副屏在离线/未加载画面上显示将拉起的模型。Basalt 不提供卸载进度，没做。已验证：MSVC 严格构建、`local_llm_test` 夹具（含 slot 和专家）、本机 Basalt 实测 generating/idle 卡片和端口不通的 offline，注册表启动命令用临时测试命令验证了离线启动；默认模型在 WSL 假 Basalt 上验证了 Load 的请求体（列出/未列出/未设置）和 Start 后先加载首个模型再补换默认模型，设置窗口列表来自本机真实 Basalt；kvmd 库测试 126 项和全部集成测试（另 1 项 `mcp::image` 是 WSL 缺 libturbojpeg 的既有失败），Mock 98 项，副屏原生和 ARM 构建无警告，临时 LVGL 截图夹具看了生成、离线（有/无命令）、未加载、加载中和加载完成弹窗的动画帧，以及休眠→在线、休眠→加载中→在线两种唤醒弹窗。没在真实 Basalt 上点过启动和加载，真实多模型切换未测（本机只配了一个模型）；实板 USB 未测；面板上的字号和动画流畅度没看过；没在真实的 unloaded/loading 状态下核对 Basalt 返回（只用夹具）。 [上位机卡片](../software/app/host/README.md#usb-dashboard-卡片) · [协议](../software/app/api/host-agent.md) · [副屏](../software/app/dashboard/README.md)

- **HiFi4 本地 SRAM 探针**。独立固件 `software/firmware/hifi4-sramtest` 只在 IRAM 前 16 KB 运行，数据、栈和结果放 `dsp_data` 非缓存页，只经两条带标签的访存指令碰 DRAM0/DRAM1：测边界地址和 1 KiB 扫描的存在性、异常、唯一图案别名、显式镜像对和走 1/走 0。每次访问前记步骤、访问后加心跳；板上 `sram-test.sh` 卡死时经 remoteproc 停核，给出手动 runstall/RST_DSP 方法和 `--skip-above` 重跑。已验证：GCC 构建与段布局、ISS 正常/故障/KVEX/跳过四种运行、`decode_test.py` 的镜像/越界/读 0 模型、shellcheck。实板未跑。 [探针说明](../software/firmware/hifi4-sramtest/README.md)

- **OCR 资源对比（WSL）**。PP-OCRv6 tiny、small、medium 在 WSL 用 ONNX Runtime 单线程实测（合成 BIOS、对话框、终端和密集文字画面，各 1080p 和 720p）。关内存池、检测长边 960 时峰值：tiny 单档 229 MB，tiny 低置信度交给 small 279 MB（约 6% 的行升级，延迟多约 15%），small 单档 318 MB，medium 单档 513 MB 且慢 20 倍以上；其中约 63 MB 是 Python 和运行时。准确率（`score.py`，380 行真值，字符 3 元组 F1）：tiny 95.3，tiny → small 级联 95.8（tiny 的错多是高置信度，级联几乎无效），tiny 检测 + small 识别 97.3（峰值 287 MB，每张 1.47 s），small 单档 97.7（2.0 s）。选定 tiny 检测 + small 识别。HiFi4：在 `xt-run` 上用 nnlib int8 内核按 tiny 的真实层形状实测（`layers.py`、`hifi4/xcc-ocr.sh`，检测选 12 层占 63% 乘加，其余按同类外推），检测卷积约 2.9 乘加/周期（理想）、1.5（DDR-60），一整屏（tiny 检测 960×544 加 60 行 tiny 识别）约 6 s（理想）到 11 s（DDR-60），比旧的 4 乘加/周期粗估慢约一倍，还没算激活等非乘加算子；需 int8 和十几 MB 保留区；small 识别每行乘加是 tiny 的 6 倍，放 HiFi4 不现实。 [对比说明](../software/ocr-bench/README.md)

- **四麦克风阵列处理与 HiFi4 接入**。阵列库（方向跟踪、MVDR、后滤波、参考麦、自适应强度）在 HiFi4 上运行：XCC 构建完整路径，GCC 构建只有原始路径并回报 `raw_only`。`kvmd` 用 `KVA2`/`KVC1` 协议和 16 kHz UAC2，Windows 上位机可设指向性、自适应降噪、强度和麦克风配置（网页按规格不做这些设置），`microphone_status` 回报实际强度。坏通道检测已删除，布局必须和实际贴的 U1 或 U6 一致。HiFi4 优化后 `xt-run` 约 35–37 MHz（峰值块约 50 MHz，原约 57–60 MHz）。已验证：电脑端 17 项、PC 向量在模拟器上回放（原始路径逐位一致，其余 −77.1 至 −91.5 dB）、固件主机测试 5 项和 GCC/XCC 构建、模拟器中 CPENABLE 清零后的启动、`kvmd` 143 项（另 1 项是 WSL 缺 libturbojpeg 的既有失败）、Mock 84、网页 188、Windows 构建和麦克风设置夹具。实板未测。 [库说明](../software/firmware/micarray/README.md) · [协议与上板](linux-6.18.md#麦克风与-usb-音频)

- **GTCRN 降噪移植与阵列库接入（模拟器）**。上游流式 GTCRN（502ebfa）的 DNS3 预训练权重由 `export.py` 导出（折叠 BatchNorm，92 KB），`gtcrn.c` 是不调 C 库的纯 C 实现。与 PyTorch 对照：主机 611 帧输出 SNR 133.9 dB，模拟器 -O3 611 帧 134.3 dB，DDR-60 120 帧 135.9 dB，无非有限值。`xt-run` 每帧 1.102M 周期 = 68.9 MHz（理想）、1.255M 周期 = 78.4 MHz（DDR-60）；激活改用有理逼近加 VFPU，比 NNLib/NatureDSP 快 2–3 倍，NNLib 矩阵乘在这些小形状上更慢，已去掉。阵列库编译开关 `MICARRAY_GTCRN=1`（默认关）用 GTCRN 复数掩码代替 Wiener 增益，强度同样限 30s dB：仿真场景 `test_postfilter` 8 项通过，降噪量相同时语音 SDR 23.3 对 15.5 dB；阵列库加 GTCRN 每 10 ms 块平均约 107 MHz（理想）、120 MHz（DDR-60），Wiener 为 36–40 MHz；固件 `make XCC=1 GTCRN=1` 可链接，`.text` 52 KB，状态 290 KB，`dsp_data` 用约 450 KB。默认构建与原测试不变（阵列库主机 17 项、t113-amp 主机测试、XCC 固件构建）。实板未测。 [GTCRN 说明](../software/firmware/gtcrn/README.md)

- **WSL 空间整理**。删除今天解压的 `upstream/tina5-sdk`（压缩包在 `sources/donors/tina5-sdk-100ask`）和 9 份旧内核及 U-Boot 副本（未提交改动先归档到 `~/work/KVMPanel/archive/wip-2026-12-07`），以及未被文档引用、近两天没动过的构建目录：`build` 111→47 GB，`upstream` 45→13 GB。`build/debian-standard-clock` 里两个 root 所有的文件（`kvmpanel.img`、`c906-echo.elf`）需用户 `sudo` 删除。

- **SiTime BCLK 调频停用**。2026-12-07 起不再使用。代码保留，C# 版由 MSBuild 属性 `KVMPanelBclkControl` 控制，默认关闭。默认构建不启动 SiTime 监视，不声明 `bclk` 能力，网页隐藏 PC BCLK 状态卡。FCH `cpu.bclk` 读数保留。C# 默认构建和开关打开的构建都无警告，开关打开时的模拟测试通过；网页 settings 44 项通过。 [BCLK 说明](../software/app/host/README.md#ms-7e92-rev-2-bclk)

- **四麦克风采集**。Key 板 4 颗 ICS-41351 经 DATA0（PB11）和 DATA1（PB10）接入，ALSA 采集 4 通道。`kvmd` 每包发 30 帧给 HiFi4，HiFi4 四路平均后送 UAC2。Core U6 按不贴处理。DTB 反编译比对、HiFi4 交叉构建、主机混音测试和 `kvmd` 全部测试通过。通道顺序和录音效果待实板。 [音频验证入口](linux-6.18.md#麦克风与-usb-音频)

- **PCB2 7628 驱动档位**。按 [7628 仿真](../hardware/si-pcb2.md)，SD 启动的 SPL、U-Boot 和 Linux 将 SDC0 改为 Level 2（约 60 Ω），RGMII 保持 `<40>`，DDR 保持 40 Ω。SD/FEL U-Boot 和四份 DTB 构建通过，DTB 比对只有 SDC0 驱动变化。网表中 TX 串联电阻均为 33R，未采用 TXC 27R 的建议，千兆压力测试后再定。实板待测。 [启动配置](../software/os/u-boot/README.md)

- **2026-12-07 PCB2 网表适配**。归档 Core 和 Key 板原理图与网表。电源键、复位键改为 PE3、PE13（GPIO 131、141）。SGM3851A 的 CTRL、EN_VO3 改回 PD12、PD13，修正旧设备树的对调。位号和接线说明已同步。四份 DTB 比对只有 SGM3851A 引脚变化。实板待测。 [硬件归档](../hardware/README.md#2026-12-07-pcb2-版本)

- **MS-7E92 Rev 2 Direct OC 读回修正**。实板 CLI 在 BIOS 102 MHz 时两次读到 `SELECT=0xC8`、分频图像 `32000000`。Windows 在已知 Direct OC 状态留空 CPU 外频并拒绝软件写入，HID 公布原因。MSVC x64 构建、假端口和 HID 夹具通过。 [BCLK 控制](../software/app/host/README.md#ms-7e92-rev-2-bclk)

- **MS-7E92 Rev 2 SiTime 控制核心**。实现 SMBIOS 与 eCLK1 门槛、Nuvoton EC 间接访问、CPU 分频编码、读回及回滚。MSVC x64 严格构建和假端口测试通过。目标 PC 与实际输出待授权验证。 [BCLK 控制](../software/app/host/README.md#ms-7e92-rev-2-bclk)

- **Windows BCLK 设置与自动模式**。托盘和设置支持手动目标、快捷加减、会话授权、渐变及三档自动切换。MSVC x64 严格构建，模拟 EC、自动策略和独立 HID/WinUSB 夹具已通过。界面运行、实机读写及自动回退待用户授权。 [操作入口](../software/app/host/README.md#ms-7e92-rev-2-bclk)

- **BCLK 板端只读状态**。Windows 通过原有 HID 公布缓存，网页按 `panel` 权限手动读取，MCP `host_info` 按 `observe` 权限返回同一结构。Windows HID 分片、板端 HTTP 权限与离线响应、MCP、Mock 84 项及网页 187 项通过。全量 Rust 133 项通过，现有 MJPEG 帧率用例 1 项失败，在接入前的基线复现。实体 USB 待联调。 [主机端协议](../software/app/api/host-agent.md)

- **升级期间独占 USB0**。USB0 在普通组合和两端点 WinUSB 维护接口之间切换，网口安装时解绑整个控制器。可写虚拟盘阻止切换；中断、校验失败和成功退出后恢复原组合及只读介质。ARM QEMU 已验证高速枚举、USB 进程终止后的恢复、网络应用升级和系统新槽确认前后的 USB 状态。 [板端维护模式](../software/os/debian/usb-update.md)

- **Windows 高速 USB 更新入口**。Download/COMM 经 HID 认证后重新枚举为 WinUSB，上位机确认物理端口、高速链路和双向 512 字节端点，发送 256 KiB 块并校验 CRC32、SHA-256。MSVC x64 严格构建、协议自测和上位机自测通过。Windows 实板绑定及吞吐待测。 [上位机说明](../software/app/host/README.md#downloadcomm-usb-升级)

- **标准外设 PLL 与 DDR3-1600**。改用 600/1200/800 MHz 外设 PLL、200/100 MHz AHB/APB0、1.5 Mbaud UART0，普通组合 DTB 的 C906/HiFi4 目标 1008/600 MHz。SD/FEL、独立 792 MHz 恢复 SPL、Linux zImage 与四份 DTB 已构建；ARM QEMU 中新镜像服务和默认 USB 配置通过。时钟、训练和物理远端核吞吐待实板。 [时钟树](linux-6.18.md#t113-i-时钟与-uart0)

- **USB 麦克风默认开启**。首次启动用 5 IN / 1 OUT；迁移保留既有 USB 设置。ARM 镜像、Rust 129 项、Mock 83 项、网页 186 项通过，QEMU 核对首次配置和已应用配置。实际录音待测。 [音频入口](../software/app/ipkvm/README.md)

- **更新源、自动检查和结果显示**。网页默认取本项目 GitHub Release，支持更换源、手动检查、可关的 1–168 小时自动检查和可选的参考 SHA-256。网页及 Windows 显示更新结果与 STC 版本状态。网页 186 项、Mock 83 项、MSVC 构建与串口模拟通过。 [更新设置](../software/app/api/README.md#在线更新源)

- **板端更新与 SD 双槽**。网络和 USB 更新共用安装程序。系统写入备用槽后完整读回。ARM QEMU 验证扩容、SSH、错误摘要拒收、系统包安装和试启动状态。STC 配套版本随系统记录，固件按发布需要选装。 [升级包与验证](../software/os/debian/README.md#升级包与回滚)

- **原 UART0 4 Mbaud 启动配置（已被标准 PLL 方案取代）**。核对 SPL 分频、SD/FEL U-Boot、四份 DTB 和 Buildroot 串口配置，另建 115200 恢复配置。共享 PLL 和整板外设待实板复测。 [时钟树](linux-6.18.md#t113-i-时钟与-uart0)

- **原 Windows AUX 串口升级入口（已由 WinUSB 取代）**。托盘可选 CH343K 串口与本地包，初版使用 4 Mbaud 和分块 CRC32，现行调试配置为 1.5 Mbaud，校验整包 SHA-256。MSVC x64 构建与伪串口登录、重传和断线测试通过。 [上位机](../software/app/host/README.md)

- **Debian SSH**。镜像包含 Dropbear 服务端和 OpenSSH 客户端。在 ARM QEMU 中已验证电脑使用密码登录模拟板，以及模拟板使用密钥登录 SSH 服务器。 [入口](../software/os/debian/README.md#ssh-登录)

- **T113-i CPU DVFS 离线实现**。独立 DTB 接入 Tina 六个 OPP、SID 分档、PE16 PWM7 和调压接管，按标注阻值配置 200 kHz、1.05 V 启动目标和 8 ms 调压等待。ARM 内核、模块、四份 DTB、相关绑定和 81 个分档逻辑用例通过。常规 DTB 的 PWM 控制器继续禁用。 [DVFS 配置与验证](linux-6.18.md#cpu-dvfs)

- **Windows 上位机卡片数据**。通过共用 USB HID 发布 Codex 和 Claude Code 配额、应用资源、系统媒体及封面，处理副屏播放操作。Windows x64 全量构建和主机通道自测通过，配额和媒体使用合成样本验证，应用资源用本机进程夹具验证。实板 USB、订阅账户与播放器待联调。 [上位机卡片](../software/app/host/README.md#usb-dashboard-卡片)

- **Dashboard 滑页与卡片**。主页显示本地时间和 PC 状态，新增 AI 配额、应用占用、媒体页及顺序固定在末尾的设置入口。原生和 ARM 构建以及无屏手势和卡片模拟通过。板端接收 USB 卡片快照并向 Windows 发送媒体操作。 [Dashboard](../software/app/dashboard/README.md)

- **Windows 上位机 USB 配置**。复用双向厂商 HID 管理板端设置，支持初次登录改密、待应用 USB 预算和重新枚举后回读。固件保留独立的管理开关，管理与采集共用端点。Rust 113 项、Mock 82 项、网页 182 项、Windows x64 构建与伪 HID 分片验证通过。真机 USB 待测。 [USB 契约](../software/app/api/host-agent.md#Windows-上位机-usb-配置)

- **首个正式版归档、背光与数字麦克风**。归档 2026-11-24 Core 和 Aux 的两份原理图及两份网表，移除旧导出。禁用 BH1750，移除自动亮度和光照接口，迁移时保留已有手动亮度。网页和 FUNC 每档相差 10 个百分点。双 ICS-41351 接入 PB12/PB10、ALSA、HiFi4 和 UAC2。正式网表确认 UPDATE_HOLD 改用 PG11。ARM 内核、三份 DTB、kvmd、Dashboard、STC 工具、AMP 固件及网页已构建。Rust 111 项、Mock 82 项、网页 182 项以及 FUNC 模拟通过。 [硬件归档](../hardware/README.md) · [音频验证入口](linux-6.18.md#麦克风与-usb-音频)

- **机箱物理按键**。E12 阻值已同步到硬件分配表、STC 1.3 窗口和 `kvmd` 比例窗口。GPADC 满量程码可确认松开，保留已学基准。SDCC、WSL ARM 静态 `kvmd` 及网页构建通过。模拟通过 Rust 57 项单测及 54 项集成、Mock 81 项、网页 181 项、HTTP 22 个 MCP 工具、可写 ADC 文件截幅与急停、无屏副屏，以及 STC 状态机和 ISP 回归。实板待测新阻值对应的 ADC 读数、窗口余量、STC 手势、FUNC 短长按手感和急停。 [T113 说明](../software/app/ipkvm/README.md#机箱物理按键) · [STC 说明](../software/firmware/stc8/README.md)

- **MCP 服务离线实现**。板端提供标准 Streamable HTTP、22 个工具、分权限密钥、审计和网页及副屏急停。Windows 上位机通过厂商 HID 提供窗口和显示器信息、受限剪贴板和共享盘安全弹出。Rust、Mock、网页测试与 Windows x64、WSL ARM 构建通过。全部工具通过原生及 ARM Linux 来宾 HTTP 模拟。MCP Inspector 和无屏副屏验证通过。 [板端验证](../software/app/ipkvm/README.md#mcp-服务) · [上位机验证](../software/app/host/README.md#mcp-主机端通道)
- **MCP 人工输入优先设置**。网页可设置优先开关及 1–60 秒交还等待，默认开启及两秒。原生模拟验证默认拦截与到期放行、关闭后输入交错、急停仍生效和 `host_status` 返回设置。Rust 104 项、Mock 80 项、网页构建及 181 项测试通过。实板键鼠交错待测。 [接口与默认值](../software/app/api/README.md#mcp)
- **全志 DDR PHY ZQ 寄存器对照**。离线核对 R528、D1、V853 与 T113 Tina SPL 的 ZQ 写入，复核 D1 板级配置、Centauri Boot0 的 ZQ 参数和全志公开手册。已追出 H3 六个半字节到三个 ZQDR 的校准路径，并核对 T113-i 的 DX0/DX1 引脚和 240 Ω ZQ 参考。 [ZQ 查证](../software/os/vendor/tina/README.md#主控-zq-编码查证)
- **SDC0、RGMII 与 DDR3 颗粒驱动配置**。SD 启动的 SPL、U-Boot 和 Linux 将 SDC0 设为 Level 3（典型 45 Ω，PCB2 已改 Level 2，见上），RGMII 的 PG 引脚设为 `drive-strength = <40>`。SD/FEL SPL 启用主控读端 ODT，三星 DDR3 用 `MR1=0x40` 选 40 Ω 输出和 120 Ω RTT_NOM。SD/FEL U-Boot 与三份板级 DTB 构建通过，核对了 SPL 指令和 DTB 属性。实板待复测。 [启动配置](../software/os/u-boot/README.md) · [板级设备树](linux-6.18.md#触摸sd-和-gpio)
- **Windows 遥测缺值保留**。已知指标缺测时上报 `null`，副屏保留行并显示 `—`。Windows x64 构建、本机 BCLK 和 DRAM 有无读取组件的探测、HID 编码模拟及板端缺值恢复测试通过。实板 USB 待测。 [遥测协议](../software/app/host/README.md#usb-与-panel)
- **Windows Ryzen DRAM 带宽**。通过已有 SMU 表独立采集实际读写流量，Panel 使用 B/s。Windows x64 构建、板端 Panel 测试及 9950X3D 顺序读写负载验证通过，实板 USB、9800X3D 和 5600X 待复测。 [带宽来源与验证](../software/app/host/README.md#cpu-和-dimm-硬件读数)
- **Windows Ryzen BCLK**。从 FCH 内部 PLL 读取超频参考频率。Windows x64 构建及 9950X3D 实测通过，读到 100 MHz。板端 Panel 测试通过，实板 USB、其它主板和非默认频率待测。 [BCLK 采集](../software/app/host/README.md#cpu-和-dimm-硬件读数)
- **板端 Dashboard 与指标选择**。LVGL framebuffer 程序接入 `kvmd` 的 `board`、`telemetry` 和指标清单。主机离线时显示板子状态，支持 PE12 检查后的短按开机、四方向旋转、逐项显隐和息屏唤醒。通过 Rust、Mock、网页测试、ARM 静态构建和原生及 ARM/QEMU 无屏测试。Debian 镜像已加入 Dashboard 服务和 WS2812 内核。 [Dashboard](../software/app/dashboard/README.md) · [镜像](../software/os/debian/README.md)
- **Windows CPU 与 DIMM 硬件读数**。支持指定 Ryzen SMU 表的核心温度、时钟域、供电读数、功耗限值和物理核心倍频。DDR5 SPD5118 温度及支持的 PMIC 告警、功率和六路电压接入 SMBus。Windows x64 构建通过，9950X3D 与两条 DIMM 实测，并核对 PMIC ADC 恢复。 [采集器与支持范围](../software/app/host/README.md#cpu-和-dimm-硬件读数)
- **WS2812 板级驱动**。组合 DTB 接入 PG13 的硬件 LEDC 和四颗独立 RGB 灯，按 WS2812B-2020-V6 手册设定 GRB 和发送时序。通过 ARM zImage 构建、驱动链接和 LEDC 绑定检查。实板波形及点灯待测。 [WS2812](linux-6.18.md#ws2812)
- **Windows PC 遥测基础采集**。原生 C 设置窗口和托盘支持调整采样间隔及指标组。Windows x64 构建和本机只读探测通过，验证基础 CPU、内存、磁盘、逐网卡及 GPU 指标。RTX 5090 管理员探测实测核心热点 31.1875 °C、显存结温 40 °C。`kvmd` 批量 HID 遥测接收已通过离线测试和 ARM 静态构建。 [采集器与验证范围](../software/app/host/README.md)
- **T113 硬件 MJPEG 接入**。组合 DTB 启用 VE 和 IOMMU，`kvmd` 使用 Cedrus JPEG 编码并提供软件回退。ARM 内核、DTB、静态应用已构建，VE 和 IOMMU 绑定通过检查。已打包 Debian 镜像并通过 QEMU 用户态冒烟。 [编码说明](linux-6.18.md#jpegmjpeg-编码)
- **电脑电源灯状态**。板端 `kvmd` 只读 PE12，REST 和 WebSocket 电源状态只包含 `on`。Mock、类型和网页均已同步。通过 `kvmd` 和 Mock 测试、网页构建及测试，实板电源灯读数待测。 [主板控制接线](../software/app/ipkvm/README.md#板端接口)
- **接口与 Mock**。OpenAPI、WebSocket、panel socket 和本机 Mock 已合入 `main`。Mock 源码和测试已涵盖关闭绝对鼠标时遥测占用独立 IN 端点的规则。 [接口与运行说明](../software/app/api/README.md)
- **Linux 基础系统与板级驱动的离线验证**。Linux 6.18.64、板级 DTB、FEL 用 U-Boot 和 Buildroot initramfs 已有构建结果。已有 QEMU 用户态、USB gadget 及 LT8619C、CSIC、TD4322 模块装卸记录，以及 C906/HiFi4 回环固件构建和打包记录。 [构建说明](development.md) · [板级验证范围](linux-6.18.md)
- **Debian 13 armhf SD 镜像**。已构建板用镜像并预装 Vim。QEMU 验证首次密码设置、数据分区、KVM 网页、USB gadget、网络设置及模拟 STC8 关机。已测启动和空闲峰值，并对照旧 Buildroot，实板负载待测。 [镜像说明](../software/os/debian/README.md) · [内存对照](../software/os/buildroot/README.md#qemu-内存占用)
- **PHY、SGM3851A 与 LT8619C 软件**。RTL8211F-CG 启用本地无源晶体方案、PC1 复位和 PC7 中断。SGM3851A 加入有符号微伏接口，编码测试覆盖手册全部 53 个电压命令。LT8619C 加入 PC3 复位、GPIO15 中断和 GPIO13 的 HDMI 5 V 查询。ARM 内核和三份板级 DTB 已构建，相关 DT 绑定检查通过。SGM3851A 与 LT8619C 也分别通过模块编译和链接。 [驱动验证范围](linux-6.18.md)
- **KVM 网页**。登录、远程控制台、设置、文件和终端工作台已合入 `main`。已有 Chrome 对 Mock 的双语走查，以及 `kvmd --sim` 静态页面、路由和文件往返验证。 [前端验证记录](../software/app/web/README.md)
- **副屏原型**。LVGL 9、Slint、Qt 6 Quick 的竖屏原型分别在 `feat/panel-proto`、`feat/panel-slint`、`feat/panel-qt`，各带 PC 端帧率和 CPU 记录。 [原型计划](superpowers/plans/2026-11-20-04-panel-prototypes.md)
- **`kvmd` 后端**。模拟模式、板端服务、Buildroot 打包和新版应用启动失败后的回滚逻辑已实现。已有 ARM 镜像在 QEMU 的 `/api/health` 与 dummy_hcd 冒烟记录。 [后端说明](../software/app/ipkvm/README.md) · [镜像验证](development.md#构建-kvmd-与验证镜像)
- **上位机 C# 重写**（2026-12-08）。Windows 上位机从 C 换成 C#/.NET 10：`KVMPanel.Host.exe`（托盘、采样、USB、命名管道 `kvmpanel-host-v1`）和 `KVMPanel.App.exe`（WinUI 3 侧边栏单窗口，Fantec 风格）。旧 `software/app/pc-telemetry/` 已删，源码留在 Git 历史。互斥量、窗口类和注册表值沿用旧版。已验证（本机）：`dotnet test` 307 项通过；两种 BCLK 配置构建 0 警告；AOT 发布 Host 8.5 MB、App 8.7 MB；`--once` 与旧 exe 对照 333 项指标 id、标签、顺序一致；管道探针 6 个回复和 status 事件；App 连 Host 显示实时数据；第二次启动 72 ms 退出；`app.quit` 正常退出。未验证：实板 USB（卡片、RPC、升级）、真实 BCLK 写入、需管理员的传感器。 [上位机说明](../software/app/host/README.md) · [重写设计](superpowers/specs/2026-12-08-host-csharp-rewrite-design.md)

## In Progress

- **副屏公用显示层 kdisp（disp2）**。2026-12-13 起，分支 `feat/panel-display`。LVGL 和 Qt 共用的底层，代码在 `software/app/dashboard/display`：背景三团色光放 VI 层（每 8×8 像素一个样点，CPU 每帧解析计算，DE 缩放器放大，卡片下的 14 px 模糊并进同一高斯），前景 ARGB 放 UI 层（框架画在界面方向的画布上，只把变化区域拷贝或旋转进双缓冲），息屏关两层并停止计算；板上走 `/dev/disp` 的 `DISP_LAYER_SET_CONFIG2`、system dma-heap 缓冲和 `/dev/fb0` 垂直同步，PC 上用软件模拟同一套图层。背景算法取自 LVGL 原型 `bg.c`，改成按距离平方查表、不再逐样点开平方。已验证（只在 PC）：`kd_test` 全部通过（四个旋转方向、60 帧随机变化区域、区域合并、背景确定性、卡片模糊、30 Hz 漂移每帧不超过 2 级、直通与预乘混合、息屏），`-DKD_DS=16` 也通过；ARM 交叉编译（带 disp2 后端）0 警告，ARM 版测试在 qemu-arm 下通过；PC 单核每帧背景 0.27 ms、整屏旋转另加约 0.5 ms。LVGL E2 原型已接上（`feat/panel-lvgl-e2` `9485f34`：DIRECT 模式画进 `kd_canvas()`，每个刷新区域报一次变化；截图和原来自己合成的一致，竖屏面板旋转一致，息屏不计算，Buildroot ARM 带 disp2 构建 0 警告）。随后改进两处并进 main：Buildroot 内核头文件没有 `dma-heap.h` 时用自带定义（`51a8287`）；变化区域表 16 → 64 块，满了只合并多出面积最小的两块，不再并成整页（`ee8dad7`，Home 竖屏每帧拷贝面积约 6% → 4%）。Qt E2 原型也已接上（`feat/panel-qt-e2` `5b8a428`：`QQuickRenderControl` 渲染到包着 `kd_canvas()` 的预乘图像，从 software 渲染器的日志取脏区报 `kd_damage()`；四个构建 0 警告，静态 ARM 版在 qemu-arm 下出图正确）。剩余：G2D 的 RGB 拷贝、混合、旋转要等用户决定打开厂商 `/dev/g2d`（其 mmap 能映射任意物理内存）还是给 V4L2 前端补 RGB 格式；实板确认通道号和 zorder、VI 层 8 倍放大和小数 crop、预乘标志、垂直同步、`kd_demo` 的帧率和 CPU、息屏后 DE 不取数。副屏进程低优先级、NEON 等仍按原计划。 [kdisp 说明](../software/app/dashboard/display/README.md)
- **副屏 Qt 6 裁剪**。2026-12-13，`feat/panel-qt-e2` `e658c5a`。Qt 6.8.5 只编 qtbase、qtshadertools、qtdeclarative，关掉 ICU、DBus、网络、SQL、widgets、GL/EGL/KMS/X11 和不用的 QML 模块，只留 software 渲染和 linuxfb/offscreen 插件（脚本 `qt-min.sh`，说明 `TRIM.md`）；原型的 socket 改成 `AF_UNIX` + `QSocketNotifier`，不再依赖 QtNetwork。已验证（PC，单核 30 FPS，竖屏面板一轮）：RSS 112 → 98 MB，映射的共享库 95 → 17 个（ICU 34.7 MB 没了），CPU 低约 8%（来自 Qt 6.8 本身）；armhf 版带 NEON，strip 后 Qt 库约 27 MB，qemu-arm 下画面正常。板子是 Debian 13 armhf（glibc），用户选了用 Buildroot musl 工具链把 Qt 静态链进原型（和 LVGL Dashboard 部署方式一样，`030e295`）：`qt-min.sh armhf-static`（`-static -gc-binaries -ltcg`），原型 strip 后 20.9 MB 单个文件、无动态段、运行时不需要任何 Qt 文件（共享库版 30 MB、16 个文件）；拿掉 Qt 安装目录后在 qemu-arm 下接 fixture 跑通，截图和 x64 一致。输出改走 kdisp（`5b8a428`）；`f78d39f` 补上机箱按键、evdevtouch 触摸（静态版链接插件）、中文回退字体（TRIM.md 记了子集体积：GB2312 一级 1.7 MB、SC 全集 19.4 MB，RSS 只差 0.5–2 MB），隐藏页面移出场景后 PC 单核 CPU 1.5–2.5%、RSS 74–90 MB，39 张截图经 kdisp 重拍。剩余：上板量体积、RSS、CPU，确认触摸方向；可再试 `-mthumb`；中文字体部署方式待定；状态点闪烁量化到 10 Hz 待用户认可。
- **副屏原型按 E2 设计稿补齐（LVGL 与 Qt 6），封面和应用列表放宽**。2026-12-12 起。设计稿 `build/dashboard-design/pages.html` 和共用实现说明 `IMPLEMENT.md`（都不提交）覆盖横竖屏全部页面：Home、AI（Slot 多于 4 个时的排序和紧凑模式）、Apps、Media（256 px 封面、本地 Recently played）、Settings、PC 离线页（按电源灯、HDMI、USB、上位机四步判断开机，不只看电源灯）、Dock 内的 MCP 提示、息屏。三个代理并行：LVGL 在 `.worktrees/panel-lvgl`（`feat/panel-lvgl-e2`），Qt 在 `.worktrees/panel-qt`（`feat/panel-qt-e2`），协议改为 main 的 panel socket；后端已合并（`434b30c`）：kvmd 改为 poll 等待 HID 报告（原来 8 ms 轮询，约 5.5 KB/s），请求上限 48 KiB，封面改为最大 256 px、24 KiB 的 JPEG，应用列表 24 行，主线 LVGL 加 JPEG 解码；kvmd 132 项（仅既有 libturbojpeg 失败）、上位机 313 项通过，实板吞吐待测。LVGL 原型已提交在 `feat/panel-lvgl-e2`（`31f6f79`，未合入 main）：横竖屏全部页面和状态 28 张截图，构建 0 警告，PC headless 30 FPS 上限时进程 CPU 5–6%；触控和按键未在窗口里点过，板上 CPU 未测，和设计的差异记在该分支 `prototypes/lvgl/NOTES.md`。Qt 原型已提交在 `feat/panel-qt-e2`（`0fed4dc`，未合入 main）：25 张截图，Release 构建无 QML 警告；PC offscreen 下 CPU 远高于 LVGL（横屏主页色光 30 Hz 约 65%、静止约 22%，竖屏因 QML 整屏旋转约 111%），RSS 约 102 MB（未裁剪 6.4）。硬件名、套餐名、MCP 动作描述的协议字段已合入 main（`2c0cb54`），两个原型还没接。2026-12-13 用户定：分层、DE2、G2D 由公用显示层 kdisp 统一实现，不在原型里各做一遍；LVGL 代理停在把输出改到分层的中途，改动未提交，留在工作树里。 2026-12-13 LVGL 原型补上机箱按键 `key` 消息（两层焦点、长按确认返回、亮度条、返回提示、▲+▼ 进度卡片，`105ccda`），LVGL 失效槽位 32 → 128（Home 原来每秒整屏重画一次），改走 kdisp 后重测 PC 单核 CPU 1.6–3.0%，45 张截图经 kdisp 重拍；按键界面（焦点框、提示条、进度卡片和文案）设计稿里没有，按 E2 风格定的；2026-12-13 用户选定焦点框样式 B（Dock 强调色 2 px 细环，离控件 3 px，同心圆角），LVGL `37af1f6` 和 Qt `51d6215` 已统一改好并重拍按键截图，上板实测时再试 D（柔光晕）。2026-12-13 两个原型原来都是每条曲线每秒整幅重画进自己的图像再贴，改成公用 C 模块 kchart（main `ed12ae1`，`software/app/dashboard/chart`）在重绘区域里直接画进 kdisp 画布，两个原型各自静态编进去：LVGL `6623e45`（曲线框的 `DRAW_MAIN` 里先执行图层上已排队的任务再画），Qt `980d03e`（`QSGRenderNode` 写 software 渲染器的目标图像）。已验证（只在 PC）：`kc_test` x86 和 qemu-arm 全部通过；两个原型改前改后同批对比，LVGL Home R CPU 2.8% → 2.0%、每次刷新 2.90 → 2.24 ms，Qt Home 每次刷新 6.3 → 5.1 ms、AI 0.74 → 0.49 ms（CPU 平均在 top 分辨率内不变），RSS 各少 3 / 6 MB；有曲线的页面截图重拍，Qt 39 张无 QML 警告，各构建 0 新警告。A7 上的耗时待上板测。

- **USB/IP 透传实板验证**。软件已完成 QEMU 端到端（见已完成）。待在实板上用 YubiKey 验证：操作者电脑用 usbipd-win 导出，经 KVM 接回同一台 PC，在 Windows 浏览器里完成 WebAuthn 注册、登录和 U2F；同时看 T113-i MUSB 上的端点和 FIFO 预算、真实网络往返下的 CTAPHID 延迟，以及网页上连接、断开和失败回滚。前置：实板 USB0 可枚举、板端镜像带 `kvmpanel-usbproxy` 和 VHCI 内核。 [透传说明](linux-6.18.md#usbip-透传)

- **升级和调试实板联调**。用 Windows 实测 Download/COMM 的 WinUSB 绑定、升级用时和含麦克风配置的恢复；在实体 SD 上验证试启动、断电、看门狗回退及 UART2 的真实 STC 版本。AUX 用 CH343P 单独测 1.5 Mbaud 调试收发。 [板端更新](../software/os/debian/README.md#升级包与回滚)

- **USB 上位机与 Dashboard 实板联调**。用 C# 版 `KVMPanel.Host` 验证宿主登录改配、USB 重新枚举、实体触屏、真实配额、本地 LLM 卡片和媒体设备的状态与操作。 [接手入口](../HANDOFF.md)

- **四麦克风实板验证**。验证 3.072 MHz PDM 时钟、四路 PCM 的通道顺序、HiFi4 持续传输和 Windows 录音。外壳装好后录制四路样本，再定滤波和降噪。需要参考麦克风时启用 Core U6，它与 Key U1 同在 DATA1 右时隙，需改 SELECT 或拆掉 U1。 [音频验证入口](linux-6.18.md#麦克风与-usb-音频)
- **Windows PC 遥测补充与实测**。Intel GPU 深度读数待接入。有其它 Ryzen 主机时，用 `--once` 交叉验证 BCLK 和 DRAM 带宽。有板子时验证 USB 与 Panel 显示。 [采集计划](superpowers/specs/2026-11-23-pc-telemetry-design.md)
- **板级适配**。2026-12-09 Core 网表（MIPI1 换反向座，T113 侧 PD14/PD15/PD18/PD19 改为 DISP_TE/TOUCH_RST/TOUCH_IT/DISP_RST）已同步到设备树：panel@0 填入 PD19 复位、PD14 TE（2026-12-13 起改为 disp2 lcd0 节点的 `lcd_gpio_0`、`lcd_te_gpio`），触摸节点填入 PD18 低电平中断，PD18 和 PD15（TOUCH_RST，驱动不管）都开 T113 内部上拉，两节点仍禁用；组合、基础、DSI、DVFS 四份 DTB 编译通过，组合 DTB 的 dt-validate 无新告警，中断与引脚复用无冲突（见 [中断分配](linux-6.18.md#触摸sd-和-gpio)）。待实板确认 TE 极性、复位脉宽、ATTN 电平，以及 TOUCH_RST 在内部上拉下确为高电平后启用。2026-12-07 Core 网表确认 RTL8211F-CG 使用 X3 本地 25 MHz 无源晶体，RGMII 串联电阻均为 33R。待实板验证 PHY 起振和链路、SGM3851A 的 SWIRE 波形和三路输出、LT8619C 的 IRQ 清除及 HDMI 采集，以及 microSD Level 2 下的电压和速率。千兆压力测试同时确认 TXC 33R 的余量。 [板级适配](linux-6.18.md) · [网口时序](development.md#单独验证本板网口)
- **STC8 电源管理集成**。固件 1.1 加入 STC 本机硬件看门狗，1.3 启用 E12 版双键窗口，1.4 加入系统心跳和 `CMD_RESTART`，均通过 SDCC 构建和状态机测试。实板待验证：ADC 判定窗口、UART 电平和收发、供电与复位波形、看门狗恢复，以及正式版 PG11 的 UPDATE_HOLD 保持时序。心跳还待验证：T113 冻结 10 s 后整板断电重启；HOLD 保持下 STC 复位（看门狗和 `restart`）时 T113 不掉电；`POF` 和 `WDT_FLAG` 读出的原因；Debian 镜像中服务启停和关机重启时的解除。 [STC8 说明与验证](../software/firmware/stc8/README.md)

## TODO

- **disp2 显示实板验证**。前置：板子能启动带补丁 0016 的内核。先在 lcd0 未启用时看 `dmesg` 里 disp2 探测、有无 IOMMU fault、`/dev/fb0` 和 `/dev/disp` 是否出现；再按[显示说明](linux-6.18.md#td4322-刷新与背光)确认面板型号、VCI/VDDI、复位脉宽和 TE 极性，把 `lcd_used` 改成 1，测 PLL_VIDEO0 实际频率和帧率、黑白与色条、亮度、TE 丢失时的看门狗、休眠恢复。然后测用户态 DMA：system heap 缓冲区作为 `/dev/disp` 图层、G2D 输入输出，以及 `FBIOGET_DMABUF`。

- **G2D 实板验证与接入应用**。前置：板子能启动带补丁 0015 的内核。按 [G2D 说明](linux-6.18.md#g2d-2d-加速) 的 `v4l2-ctl` 命令测 1080p→720p 缩放和 90° 旋转，核对中断计数和有无 IOMMU fault。之后再定用途：KVM 采集缩放可直接走 V4L2；Dashboard 画 RGB 需要先决定开厂商接口还是给前端补 RGB 格式。G2D 和 disp2 之间用 dma-buf heap 缓冲区或 `FBIOGET_DMABUF` 导出的 fb 传递。

- **机箱按键改作上、下、确认（副屏部分）**。设计见 [按键设计](superpowers/specs/2026-12-12-case-keys-design.md)。kvmd、契约、mock、网页和上位机已完成（见已完成）。剩副屏：处理 `key` 消息（`nav` 焦点导航含 Settings 页、`brightness` 亮度条、`back_hint` 提示、`chord` 进度环和断电倒计时），首次按键只显示焦点框，10 s 无操作隐藏。两个 E2 原型都已实现并截图验证（LVGL `105ccda`，Qt `f78d39f`，焦点框样式 B：LVGL `37af1f6`、Qt `51d6215`），主线 Dashboard 还没有；前置：选定框架、原型进主线。

- **确认面板与触摸的实际芯片**。卖家资料写的是 TD4322 面板驱动和 S3508 触摸，实物型号未确认。上板后通过 MIPI DSI 读面板驱动芯片 ID（DCS 读 0xDA/0xDB/0xDC 或厂商 ID 寄存器），通过 I²C2 读触摸芯片 ID（先扫地址，RMI4 读 PDT 和 F01 的产品 ID），再据此定面板和触摸驱动。具体做法到时候再定。前置：面板供电、复位和 DSI 链路能工作。 [MIPI DSI](linux-6.18.md#mipi-dsi) · [触摸](linux-6.18.md#触摸sd-和-gpio)


- **MCP 截图减少解码**。现状（`software/app/ipkvm/src/mcp/image.rs`、`observe.rs`）：`screenshot` 的 `max_width` 默认 1280，采集是 1920 宽，所以默认每次都在 CPU 上整帧解码 1080p，再用纯 Rust 编码器重新编码，只有不裁剪、宽度等于原图、不指定质量时才直接返回原 JPEG；`screen_wait` 等变化或稳定时每帧都做 1/8 缩放解码比帧差。客户端是 AI 代理，只收工具返回的图片，没有视频流也不能跑自定义解码，所以处理只能在 kvmd 里，或者在代理所在电脑上另装一个本地 MCP 中转（代价是每台电脑都要装，云端代理用不了）。VE 的编码和解码确实是同一组寄存器、一次只能跑一个任务，但「编码节点打开时解码节点 `open` 返回 `EBUSY`」是补丁 0009 驱动的选择，可以改成按帧排队分时（厂商 cedarx 就这样用 VE 锁），只是 1080p30 编码之外 VE 剩多少余量没测过。按改动从小到大：
  - 默认改为原 JPEG 直出，不解码（图大一些，约一两百 KB；模型端本来会缩小大图，1280 并不省 token）；
  - 帧差改用 kvmd 手里 CSI 原始帧（YU12）的 Y 平面隔点采样，不解码，先核对帧缓冲的生命周期能否复用；
  - 裁剪、缩放也从原始帧做，最后编码一次（软件编码，或以后用 G2D 缩放、VE 分时编码）。
  前两项不用等板子，PC 上就能改和测；实板再量截图和 `screen_wait` 的 CPU 占用，看第三项值不值得做。

- **语音开机（暂缓）**。2026-12-09 讨论后决定先不做：板子能做而 PC 做不到的语音命令只有“开机”，手机网页和副屏触摸已能开机；PC 开机后的语音操作交给 PC 端工具（Claude 语音模式、Win+H），用板载阵列经 UAC2 提供的降噪麦克风。重新启用时按精简方案：只在 PC 关机时监听“panel 开机”一句，不做声纹验证，不改副屏熄屏，识别时点亮屏幕提示；音频桥（`software/app/ipkvm/src/hardware/audio.rs`，现在找不到 UAC2 声卡就不运行）改为 PC 开机送 UAC2、关机送 KWS 两种模式；模型首选 sherpa-onnx 开放词表 KWS（Apache-2.0，armv7），中英混合唤醒词效果待查，A7 占用待测。前置：麦克风阵列实板验证。

- **MCP OCR 板上实测与接入**。在 T113 上选 armhf 推理框架（ONNX Runtime、ncnn 或 Paddle Lite），用 `software/ocr-bench` 的画面测 tiny 检测 + small 识别的峰值内存、延迟、准确率和对 MJPEG 的影响（WSL 单线程每张 1.47 s，两核 A7 预计慢一个数量级以上；太慢时改为只识别变化区域或指定区域），再另起设计接入 MCP 的 `screen_text`。 [对比说明](../software/ocr-bench/README.md) · [OCR 设计边界](superpowers/specs/2026-11-23-mcp-design.md#2-目标非目标反目标)


- **麦克风阵列实板验证**。确认通道顺序（暂定 U2、U3、U1、U13）、Windows 枚举和录音；贴 U6 后核对参考麦的 PCB 坐标和低频导向是否让人声受损；用 Whisper 比较原始、指向性和各强度的识别率；在实际显卡噪声下复核方向跟踪不被拉向显卡。代码评审搁置三项，随首次上板处理：DSP 上开指向性时与主机结果的对照，以及中途发 `KVC1` 重配后的输出（模拟器未做）；Windows「自动 NN」在指向性关闭或 `raw_only` 时显示 0，保存后最多滞后 1 s。

- **HiFi4 本地内存与实板负载**。数据手册 V1.4 写 64 KB I-RAM 和 64 KB D-RAM，核心配置写各 128 KB；当前固件代码放 64 KB IRAM，状态和 32 KB 栈放 DDR 的 1 MB `dsp_data`（经数据缓存）。上板先跑 `software/firmware/hifi4-sramtest` 的 `sudo ./sram-test.sh` 测 DRAM0/DRAM1 实际大小和越界行为，再核对：HiFi4 能启动并收发、1 MB 预留生效、实际负载、1600 包/秒不丢包；异常时读 `0x4fc00f00` 的记录。GCC 构建的 4 KB 栈未实测；Buildroot 不跟踪 `micarray` 源码变化，改库后要重建 `kvmpanel-amp`。 [协议与上板](linux-6.18.md#麦克风与-usb-音频)

- **GTCRN 实板评估**。C 移植和阵列库接入已完成（见已完成），只在合成场景上比过。实板录到显卡噪声和真人语音后：用上位机的「后滤波」切换 GTCRN 与默认 Wiener 对比（Whisper 识别率和试听），定输入增益 `NN_IN_GAIN`（现 +40 dB）和强度对应关系，测实际负载；需要的话再微调模型。 [GTCRN 说明](../software/firmware/gtcrn/README.md#接入阵列库micarray_gtcrn)

- **SiTime BCLK 调频（已停用）**。需要时用 `dotnet build software/app/host/src/KVMPanel.Host -p:KVMPanelBclkControl=true` 构建（C# 版只做过模拟测试）。重新启用前先在 MS-7E92 实机核对 Direct OC 提示、HID 空值和拒写，以及分频模式单步、渐变、HWiNFO 并发和自动模式。板端设频还需与主机会话绑定的调频任务、取消确认和断连回退，再接网页权限与 MCP 两步确认。 [BCLK 说明](../software/app/host/README.md#ms-7e92-rev-2-bclk) [HID 主机端协议](../software/app/api/host-agent.md)

- **CPU DVFS 实板验证**。待有可用板卡时核对 PE16 接管前的 `VDD_CPU`，确认 eFuse 分档，再测 PWM 波形、调压稳定时间和各档负载稳定性。 [DVFS 实测入口](linux-6.18.md#cpu-dvfs)

- **MCP 实板验证**。待可用板卡和授权硬件操作时，测绝对鼠标与采集画面的映射、BIOS 连按与启动时间线、实板 HID 吞吐、Windows 真实 LUN 2 弹出、GPIO 脉冲急停、WS2812 和实际触摸停止。FUNC 已接入急停入口，实板待核对采样及操作响应。 [验证范围](superpowers/specs/2026-11-23-mcp-design.md#13-验证)
- **T113 DDR PHY 输出阻抗**。SD/FEL SPL 当前使用 DDR3 参考编码 `0x7b7bfb`。待同型号 PHY 字段表及输出阻抗表，或实板电气测量，确认各字节对应引脚及 48 Ω、40 Ω 或最强档后调整。 [ZQ 查证](../software/os/vendor/tina/README.md#主控-zq-编码查证)
- **基础系统实板 bring-up**。按授权范围先核对供电和 UART0，再用 FEL 进 RAM 验证 DDR 训练、容量和 Linux 启动。随后验证 USB、网口、Debian SD High Speed 冷启动，以及实板断电后的文件系统。完成 3.3 V 读写测试后，再验证 UHS。 [首次上板](development.md#首次上板) · [写卡与启动](../software/os/debian/README.md)
- **板端功能联调**。基础系统跑通后验证 LT8619C/CSI、VE 真实 JPEG 帧及 MJPEG 吞吐、USB 键鼠与存储、Windows 遥测、C906/HiFi4 RPMsg、实体键 ADC 读数与手势、温度和看门狗。确认实际面板与触摸型号后验证 DSI、供电、背光和触摸。 [板级适配清单](linux-6.18.md#结果)
- **副屏实板验证与排版**。确认面板、触摸设备和实际分辨率后，测四个方向的触摸坐标、内存峰值、息屏恢复、帧率和 CPU 占用，横屏两张曲线图的 CPU 占用单独测。Home 横屏三栏已移植（见已完成），还没做：状态栏（ETH / PC / USB）、行内小曲线和面积填充、离线页横屏的两行排版。 [当前应用设计](superpowers/specs/2026-11-20-kvmpanel-app-design.md) · [Dashboard](../software/app/dashboard/README.md)
- **副屏性能优化（两个原型和 kdisp）**。2026-12-13 列出，按预期的板上收益排序。板上耗时都是 PC 实测乘「A7 慢 15–20 倍」的估算，T113 的内存带宽（整屏缓冲约 8 MB）可能才是瓶颈，所以前置是先上板实测一轮，按实测结果重排再做。
  - **kdisp 背景色光**：PC 每帧 0.25–0.35 ms、30 Hz，估计 A7 约 5 ms/帧、约 15% 单核，是最大的一项。方向：背景降到 15 或 10 Hz 更新（改动最小，上板看有没有台阶感）；`-DKD_DS=16` 采样间距加倍、计算量降到四分之一（已实现并通过测试，要确认 DE 缩放器支持 16 倍放大）；背景计算单开线程放到第二个核；NEON 化。
  - **竖屏面板旋转拷贝**：PC 每帧 0.05–0.08 ms，A7 上每秒估计几十毫秒，1 Hz 采样那一帧最重。根本解法是 G2D 旋转（等用户决定打开厂商 `/dev/g2d` 还是给 V4L2 前端补 RGB）；在那之前可写 NEON 分块旋转。
  - **Home 每秒一次的大刷新**：PC 上 LVGL 2.2 ms、Qt 5.1 ms，A7 估计 35–45 ms，那一帧会掉帧。方向：24 张曲线错开到这一秒里分批更新（总量不变，压低单帧峰值，两个原型都能做）；kchart 平坦区域的批量混合加 NEON（PC 上约占它耗时的六成，LVGL 的直通 alpha 目标每像素多一次反预乘，收益更大）；数值文字试等宽数字，宽度不变时少重排（Qt 上更贵）。
  - **LVGL AI 页 30 Hz 小刷新**：生成中每秒 30 次、每次 0.16 ms，有动画在按 30 Hz 重画，还没查是哪个。Qt 把闪烁量化到 10 Hz 后渲染从每秒 30 次降到 11 次，LVGL 可照做。
  - **Qt 自身**：刷新比 LVGL 贵约 2 倍、内存多 15–25 MB，主要是 QML 绑定和文字排版，追不平。能做的是上一项的等宽数字，以及试 `-mthumb` 缩小体积。
