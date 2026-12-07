# KVMPanel 软件交接

最近五项有实际进展的软件工作，最新一项在顶部。全项目状态见 [软件进度](docs/software-progress.md)。

## MCP OCR 资源对比

核对日期 2026-12-07。

- 候选：PP-OCRv6 tiny、small、medium（2026-06，Apache-2.0），六个 ONNX 已用 `software/ocr-bench/fetch.sh models` 下载到 WSL `~/work/KVMPanel/upstream/ppocrv6`，版本固定在脚本里；Python 环境用 `fetch.sh venv` 建在 `~/work/KVMPanel/build/ocr-venv`（uv，WSL 没有 python3-venv）。PP-OCRv6 只有 det + rec 两段，没有单模型同时检测和识别。
- 对比方案：单档 det+rec；tiny 先认、置信度低的行交给 small 或 medium 的 rec（级联）。主要看峰值 RSS，其次延迟；另估算 HiFi4 方案（TFLite Micro 的 Xtensa 内核，底层 nnlib-hifi4，需 int8）的乘加数和内存。
- 状态：脚本在分支 `ocr-bench`（`.worktrees/ocr-bench`）编写中：`gen_screens.py` 合成 BIOS、对话框、终端和密集文字画面，`count.py` 静态分析，`bench.py` 每配置一个进程测内存和各阶段延迟，`run_all.sh`、`summary.py` 汇总。尚未验证、未提交。
- 下一步：核对脚本、在 WSL 跑出对比表并提交；之后在 T113 上用同一套脚本实测（armhf 推理框架待选：ONNX Runtime、ncnn 或 Paddle Lite），再另起 MCP `screen_text` 设计。

## 四麦克风阵列处理与 HiFi4 接入

核对日期 2026-12-07。

- 计划 Task 1–7 全部完成并合入 `main`（`7da2f9a..` 之后的提交），执行记录和全部裁定在 `.superpowers/sdd/2026-12-07-mic-array/progress.md`（被 Git 忽略）。阵列处理在 HiFi4 上运行，协议 `KVA2`/`KVO2`、`KVC1`/`KVK1`，阵列设置在 Windows 上位机（网页只有「USB 功能」里的麦克风开关，阵列设置按规格不做），`microphone_status` 回报实际强度。坏通道检测已删除，布局必须和实际贴的 U1（`key4`）或 U6（`key3_ref`）一致。
- 已验证（不含实板）：电脑端 17 项；`make vectors` 后 `hifi4/xcc.sh replay 1` 原始路径逐位一致、其余 −90 至 −94 dB；`xcc.sh bench` 约 39–40 MHz、峰值块约 55 MHz；t113-amp 主机测试 5 项、GCC 和 XCC 构建、模拟器里 CPENABLE 清零后仍能启动；`kvmd` 143 项通过（1 项 libturbojpeg 为 WSL 环境问题）；Mock 84、网页 188；Windows 构建和麦克风设置夹具。
- 完整处理要用 XCC 构建固件：`make -C software/firmware/t113-amp XCC=1 O=<目录> <目录>/hifi4-echo.elf`，Buildroot 里设 `KVMPANEL_AMP_HIFI4_ELF` 指向它。`dsp_data` 已扩到 1 MB；异常记录在 `0x4fc00f00`。
- GTCRN 已在模拟器实测约 119–124 MHz（DDR），移植等实板录到显卡噪声后再做。
- 接手入口：上板按 [协议与上板](docs/linux-6.18.md#麦克风与-usb-音频) 测通道顺序、HiFi4 启动与负载、1600 包/秒、Windows 录音和 Whisper 对比；其余见 [软件进度 TODO](docs/software-progress.md#todo) 的「HiFi4 本地内存与实板负载」「麦克风阵列实板验证」「GTCRN 降噪移植」。


## Windows MSI SiTime BCLK（已停用）

核对日期 2026-12-07。

- 2026-12-07 停用 SiTime 调频。代码保留，由 `host_agent.h` 的 `KVMPANEL_BCLK_CONTROL` 控制，默认 0。默认构建不显示 BCLK 设置和托盘菜单，能力声明不含 `bclk`，网页隐藏 PC BCLK 卡片。板端 `/api/host/bclk` 和 MCP 字段保留，没有能力声明时不返回数据。FCH `cpu.bclk` 读数不变。MSVC 默认构建和 `test.cmd` 夹具通过，开关打开的构建可编译，网页 settings 44 项通过。 [停用说明](software/app/pc-telemetry/README.md#ms-7e92-rev-2-bclk)
- 停用前的状态：实板 CLI 在 BIOS 102 MHz 时读到 Direct OC 的 `SELECT=0xC8`。新版界面、分频模式写入、自动模式和实体 HID 均未实机验证。重新启用前的待办见 [软件进度 TODO](docs/software-progress.md#todo)。

## PCB2 2026-12-07 网表适配

核对日期 2026-12-07。

- 已从嘉立创 EDA 导出 Core、Key 原理图和网表，归档在 `hardware/exports/2026-12-07/`，接线表见 [硬件说明](hardware/README.md#2026-12-07-pcb2-版本)。T113-i 引脚只变三处：PE3/PE13 的电源键和复位键对调（`kvmd` 用 GPIO 131/141），PB11 新增 DMIC_D0。另修正旧设备树中 SGM3851A CTRL/EN_VO3 的对调。DTB 反编译比对通过，实板待测。
- 按 [7628 仿真](hardware/si-pcb2.md)，SDC0 改为 Level 2，RGMII 和 DDR 驱动不变。SD/FEL U-Boot 和四份 DTB 已构建。网表 TX 串联电阻全为 33R，TXC 在 −20% 阻抗角点只剩约 0.01 V 余量，实板做千兆压力测试后再决定是否改 27R。
- 麦克风改为 Key 板四颗：DATA0 为 U3/U2，DATA1 为 U13/U1。ALSA 4 通道，`kvmd` 每包 30 帧，HiFi4 四路平均后送 UAC2。Core U6 与 Key U1 占同一时隙，按不贴处理。HiFi4 主机混音测试、交叉构建和 `kvmd` 测试通过。通道顺序（暂定 ch0–3 为 U2、U3、U1、U13）待用 `arecord -c 4` 逐颗遮挡确认。 [音频验证入口](docs/linux-6.18.md#麦克风与-usb-音频)
- 其余硬件问题：LT8619C 复位仍有 R86 1 kΩ 下拉，SAFEBOOT 光继电器已删除（PB2 只剩标签）。

## 升级期间独占 USB0

核对日期 2026-11-25。

- Download/COMM 升级期间只枚举 WinUSB Bulk；网口安装期间完全解绑 USB0。若电脑仍挂着可写虚拟盘，先安全弹出。更新退出后恢复原 USB 配置和只读介质，系统槽试启动确认后再开放普通 USB。
- ARM QEMU 通过 HID 登录后切换到高速 Bulk，实际传输了应用包和系统包并重传坏块，核对了应用试运行、备用槽写入读回，以及新槽确认后重新枚举。网口取消和校验失败时已验证普通 USB 恢复。需用实体 Windows 和 T113-i 测包含麦克风的配置、实际耗时、断电与看门狗回退。 [更新接口](software/os/debian/usb-update.md) · [镜像与双槽](software/os/debian/README.md#升级包与回滚)

