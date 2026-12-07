# KVMPanel 软件交接

最近五项有实际进展的软件工作，最新一项在顶部。全项目状态见 [软件进度](docs/software-progress.md)。

## 四麦克风阵列处理库

核对日期 2026-12-07。

- `software/firmware/micarray/` 是可移植 C 库，按 [实现计划](docs/superpowers/plans/2026-12-07-mic-array.md) 完成 Task 1–3（最新提交 6ee28ac），执行记录在 `.superpowers/sdd/2026-12-07-mic-array/progress.md`（已被 Git 忽略，含全部裁定）。
- 已验证：WSL 中 `make -C software/firmware/micarray test`，test_raw、test_array、test_postfilter 共 16 项通过，种子 2–5 也通过；`MICARRAY_FLOAT=0` 可编译。结果表见 [库说明](software/firmware/micarray/README.md#阵列路径)。`make render` 输出试听 WAV。
- 与原设计不同：参考麦不再用 NLMS 对消，改为 2 kHz 以下加入 MVDR；新增坏通道检测。规格已注明。
- XCC 已可用：用户把 XtensaTools RI-2020.4 装在 WSL `~/opt/xtensa-ri-2020.4/`。入口 `software/firmware/micarray/hifi4/xcc.sh`（`ndsp` 构建 NatureDSP 5.10，`bench` 量周期，`test` 在模拟器上跑电脑端测试），细节和坑见 [HiFi4 说明](software/firmware/micarray/README.md#hifi4xcc)。
- 已验证（`xt-run`）：纯 C 的 XCC 构建 test_raw 4/4、test_array 4/4；逐周期约 70 MHz。`MICARRAY_NDSP=1`（NatureDSP FFT、VFPU 开方）约 61 MHz，FFT 正反变换与直接 DFT 对比误差 1e-7 级；该开关默认 0，电脑端 16 项和 `MICARRAY_FLOAT=0` 编译仍通过。test_postfilter 在模拟器上要几个小时，未跑完。
- 用户决定：HiFi4 上限 600 MHz；指向性关闭时 STFT 路径照常运行（为了平滑切换）；GTCRN 权重放 DDR 可以。
- 待确认：数据手册写 HiFi4 本地 RAM 64 KB，核心配置写 128 KB，影响 100 KB 状态放哪里。
- 下一步：按 [软件进度 TODO](docs/software-progress.md#todo) 的「阵列库 HiFi4 优化」继续换热点（MVDR 32%、抽取 21%），或先做「麦克风阵列接入」Task 4–7；GTCRN 先做 NNLib 算力实测，再移植。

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

## Windows USB 高速更新

核对日期 2026-11-25。

- Windows 托盘与设置使用 Download/COMM；HID 登录后绑定同一物理位置的 WinUSB 维护设备，按实际管道大小确认高速。UI 显示安装与恢复结果。x64 严格构建和两项主机自测通过。实板 WinUSB 绑定与速率待测。 [上位机](software/app/pc-telemetry/README.md#downloadcomm-usb-升级)
