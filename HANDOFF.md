# KVMPanel 软件交接

最近五项有实际进展的软件工作，最新一项在顶部。全项目状态见 [软件进度](docs/software-progress.md)。

## HiFi4 本地 SRAM 探针

核对日期 2026-12-07。

- 独立固件、板上脚本和解码器在 `software/firmware/hifi4-sramtest/`（`1d66889`），用法见 [探针说明](software/firmware/hifi4-sramtest/README.md)。用于确认 DRAM0/DRAM1 的实际大小：数据手册 V1.4 写 D-RAM 共 64 KB，核心配置 `aw_axi_cfg0` 的 core-isa.h 写每块 128 KB。
- 已验证（不含实板）：GCC 构建，代码只占 IRAM 0x400000–0x400c8c，资源表在 0x4fc00000，数据和栈在 0x4fc01000–0x4fc01990，DRAM0/DRAM1 内没有任何段；ISS 正常运行 3165 次访问到 DONE，故障变体的非对齐访问记 EXCCAUSE 9 后继续，KVEX 变体 `ill` 进停机记录，只跳过 0x00428000 时扫描孪生点和 +32 KiB 别名对一并跳过；`decode_test.py` 的完整、32K 镜像、32K 后异常、32K 后读 0 四种模型结论正确；shellcheck 通过。ISS 所有地址都有存储，越界和镜像只能在实板上看到。
- 手动复位依据：RST_DSP 为 CCU 0x02001c7c bit16，低有效（ccu-sun20i-d1.c:1306）；runstall 为 DSP_CTRL0 0x01700004 bit0（sunxi_hifi4_rproc.c）。
- 接手入口：板上把 ELF、`sram-test.sh`、`decode.py` 放同一目录，`sudo ./sram-test.sh`；卡死时按提示 `--skip-above <地址>` 重跑。结果写进 [软件进度 TODO](docs/software-progress.md#todo) 的「HiFi4 本地内存与实板负载」，再据此决定 HiFi4 的数据放 DRAM 还是 DDR。

## MCP OCR 资源对比

核对日期 2026-12-07。

- 脚本和结果在 `software/ocr-bench/`（66ae0f6），用法和数据见 [对比说明](software/ocr-bench/README.md)。模型用 `fetch.sh models` 下载到 WSL `~/work/KVMPanel/upstream/ppocrv6`，环境用 `fetch.sh venv`（uv，WSL 没有 python3-venv）。
- 已验证（WSL，ONNX Runtime 单线程）：关内存池、检测长边 960 时峰值 tiny 229 MB、tiny → small 279 MB、small 318 MB、medium 513 MB（含约 63 MB 的 Python 和运行时）；medium 比 tiny 慢 20 倍以上。内存主要花在检测激活上，开内存池或用原始分辨率会翻倍。
- 结论：先在板上验证路线 1 的 tiny → small。HiFi4 方案（TFLite Micro + nnlib-hifi4，int8）粗估一整屏 5–7 s，保留区要扩到十几 MB，速度和两核 A7 大致同一量级。
- 下一步：在 T113 上选 armhf 推理框架实测，再另起 MCP `screen_text` 设计。

## 四麦克风阵列处理与 HiFi4 接入

核对日期 2026-12-07。

- 计划 Task 1–7 全部完成并合入 `main`（`7da2f9a..` 之后的提交）；执行账本已删除，评审搁置的三项记在 [软件进度 TODO](docs/software-progress.md#todo) 的「麦克风阵列实板验证」。阵列处理在 HiFi4 上运行，协议 `KVA2`/`KVO2`、`KVC1`/`KVK1`，阵列设置在 Windows 上位机（网页只有「USB 功能」里的麦克风开关，阵列设置按规格不做），`microphone_status` 回报实际强度。坏通道检测已删除，布局必须和实际贴的 U1（`key4`）或 U6（`key3_ref`）一致。
- 已验证（不含实板）：电脑端 17 项；`make vectors` 后 `hifi4/xcc.sh replay 1` 原始路径逐位一致、其余 −77.1 至 −91.5 dB（复数乘加是融合运算，s0 最敏感）；`xcc.sh bench` 约 35–37 MHz、峰值块约 50 MHz；t113-amp 主机测试 5 项、GCC 和 XCC 构建、模拟器里 CPENABLE 清零后仍能启动；`kvmd` 143 项通过（1 项 libturbojpeg 为 WSL 环境问题）；Mock 84、网页 188；Windows 构建和麦克风设置夹具。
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
