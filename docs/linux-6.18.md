# T113-i / Linux 6.18 适配检查

日期：2026-11-20。检查基线：v6.18 与 v6.18.64。

板上接口以 2026-11-24 的 Core 与 Aux 首个正式版归档为准。以下构建与 QEMU 结果记录软件验证。 [硬件说明与引脚分配](../hardware/README.md)

2026-11-23 在 Ubuntu WSL 的 Linux 6.18.64 上合并构建了 RTL8211F-CG、SGM3851A 和 LT8619C 的改动，生成板级 `zImage` 和三份 DTB。三个驱动对象通过 `W=1` 编译，LT8619C 和 SGM3851A 也单独链接为 ARM 模块。组合 DTB 通过四个相关绑定的 `dt-validate`。构建记录位于 WSL 的 `~/work/KVMPanel/build/linux-phy-display-integration/`。既有 QEMU virt 记录覆盖用户态、USB 枚举和先前版本的 LT8619C、CSIC、TD4322 模块装卸。本次改动待实板验证。 [构建与测试命令](development.md#构建应用所需的内核模块和组合-dtb)

## 结果

| 功能 | 电脑上已核对或验证 | 待实板验证 |
|---|---|---|
| 板级 DTS / 启动 | 基础 DTS 加显示、采集与外设，保留 FEL 和 initramfs 启动 | FEL 启动、实际板型、引脚电压 |
| DDR / 双核 / 串口 | U-Boot 有 T113-i 外置 DDR3 参考，QEMU 以双 Cortex-A7 登录 | DDR 训练、512 MiB、PSCI、UART0 |
| 网络 / USB-A | EMAC 已启用，使用 RTL8211F-CG 本地 25 MHz 无源晶体、PC1 复位和 PC7 中断。既有 QEMU 记录覆盖 DHCP、网关和 USB 存储读取 | 晶体起振、复位及电源波形、MDIO、RGMII 延时和真实 USB-A 收发 |
| USB0 gadget | 默认 3 HID、3 LUN、EP0 遥测通过 QEMU，含 UAC2 的默认组合 5 IN / 1 OUT | MUSB、FIFO 分配、BIOS 键鼠与 Windows 兼容性 |
| microSD | CARD1 接 SMHC0，卡电源固定 3.3 V，PF 信号由 MMC 栈协商切换。已启用 UHS-I，SDR104 卡时钟上限 150 MHz | 测 PF 电压与时钟，核对 CD 极性，确认只读识别、稳定性和 SD 冷启动 |
| LT8619C / CSI | PC3 复位、I²C 配置、PE17 全局中断和 GPIO13 的 HDMI 5 V 读取已编译。保留标准 V4L2 子设备和独立 CSIC 驱动 | 复位和中断波形、5 V 检测、HPD/EDID、DMA、持续采集与换模式 |
| JPEG / MJPEG | 已移植 Cedrus JPEG 编码并接入 `kvmd`，ARM 内核、DTB 和应用已构建 | 实板节点、真实吞吐、CPU 占用和采集并发 |
| 显示 / TD4322 / 背光 | 显示栈换成 disp2 厂商驱动（补丁 0016），DE2 全部能力、TD4322 command mode、GPIO TE、DCS 亮度和用户态 dma-buf heap 已编译，lcd0 未启用。SGM3851A 默认开启三路输出，SWIRE 电压接口已实现并通过编码测试 | disp2 探测、时钟与 IOMMU，测三路输出和 CTRL 波形，确认面板型号、电平、极性与时序 |
| S3508 | I²C2 节点与内核驱动就绪；触摸 IRQ 接 PD14，节点暂时禁用 | 确认触摸型号与 IRQ 极性，验证 F12 坐标 |
| 主板控制 / 实体键 | 已按 2026-12-07 网表核对光继电器 GPIO（电源键 PE3、复位键 PE13）和 KEY_ADC 线路，板级 DT 已启用 GPADC0，`kvmd` 运行时读取 IIO | 核对 GPIO、GPADC 原始读数与窗口余量、实际 FUNC 响应和 STC 双键手势 |
| 温度 / 看门狗 | D1 THS、SID 校准、thermal zone、系统 WDT 节点已编译 | 校准读数、固件所有权、喂狗与受控复位 |
| 自身关机 | STC8 的 UART2 协议、内核最终断电帧和 Debian systemd 关机钩子已实现。模拟 UART 已验证存储清理后的准备和待断电命令 | 实测最终断电帧、文件系统状态、主轨掉电和恢复时序 |
| C906 / HiFi4 | remoteproc、mailbox、RPMsg 和两份回环固件已构建并打包 | 两核的时钟、复位、共享内存可见性、独立及同时回环 |
| 麦克风 / USB Audio | DATA0/DATA1 四声道采集、HiFi4 四路平均、UAC2 与 USB 预算已接入 | PDM 时钟及四路实际声道、RPMsg 持续吞吐、Windows 枚举和录音 |
| CPU DVFS | 独立 DTB 接入厂商 OPP、SID 分档和 PE16 PWM7 调压。ARM 内核和 DTB 已构建 | 上电至 Linux 接管前的电压、PWM 波形、换档与负载稳定性 |

## T113-i 时钟与 UART0

AUX-PWR / DBG 经 CH343K 接 UART0 的 PB8/PB9。正常 SD 和 FEL 的串口调试和 Debian 登录使用 **1,500,000 baud、8N1、无流控**。APB1 直接选择 24 MHz 晶振，UART 的整数除数为 1，得到 24 MHz ÷ 16。CH343 手册 §5.3 列出 1.5 Mbaud；其公开驱动选择 6 MHz ÷ 4。每个字节占十个位时间，单向理论上限是 150 kB/s。独立恢复版仍使用 115200。UART2 的 STC8 应用协议仍为 9600 8N1。 [全志数据手册 §2.11.4](../hardware/reference/datasheets/T113-i_Datasheet_V1.4.pdf) · [CH343 手册](https://www.wch.cn/downloads/CH343DS1_PDF.html) · [沁恒驱动](https://github.com/WCHSoftGroup/ch343ser_linux/blob/main/driver/ch343.c)

原 4 Mbaud 配置把外设 PLL 设为 576 MHz，再除以 9 得到 64 MHz。标准外设 PLL 的 600 MHz 无法整数分频为 64 MHz。T113 可由 600 MHz ÷ 15 ÷ 16 得到 2.5 Mbaud，但沁恒公开驱动对 CH343K 的这一请求会取 6 MHz ÷ 2。当前默认值兼顾两端分频，并恢复常用外设时钟。

| 时钟域 | 正常启动配置或推算值 | 依据与限制 |
| --- | --- | --- |
| 板上参考 | X1 24 MHz，X2 32.768 kHz，RTL8211F X4 25 MHz | 板载晶振 |
| Cortex-A7 / AXI / CPU APB | SPL 初始化 408 MHz，随后 CPU 1008 MHz、AXI 504 MHz、CPU APB 252 MHz | BGA 的 Tina OPP 上至 1200 MHz，另有 DVFS 测试 DTB |
| PLL_DDR / DDR3 CK / MBUS | 标称 1600 / 800 / 400 MHz，DDR3-1600 | 手册的 DDR3 CK 上限 800 MHz。恢复版沿用整数 792 MHz |
| PLL_PERI 三路 | 600 / 1200 / 800 MHz | 厂商推荐工作点 |
| PSI/AHB、APB0、APB1 | 200 / 100 / 24 MHz | AHB、APB0 分别取外设 PLL 的 1/3、1/6 |
| C906 / HiFi4 | 普通组合 DTB 的 C906 取 PLL_CPUX，1008 MHz，C906 AXI 为 252 MHz；HiFi4 取 PLL_PERI(2X) ÷ 2，600 MHz | DVFS 测试 DTB 的 C906 改取独立的 800 MHz 分支，AXI 200 MHz，避免跟随 A7 调压和换频 |
| SMHC0 / RGMII | SD High Speed 请求 50 MHz；千兆 RGMII 为 125 MHz | SD UHS 还取决于卡和调谐，PHY 独立 25 MHz 晶振 |
| CSI / VE / DSI | CSI 内部时钟请求 300 MHz，独立 PLL_VE 目标 600 MHz，面板参考像素时钟 140.640 MHz | CSI 引脚像素时钟取决于视频输入 |
| USB / DMIC / LEDC | OHCI 12 MHz；DMIC 采样 48 kHz，PDM 3.072 MHz；LEDC 参考 24 MHz | USB HS 线速 480 Mbit/s。实际 USB 录音待上板 |

DDR 使用手册 §3.3.4.8 的 Q17 波形底值和零步进。24 MHz × (66 + 87381/131072) ÷ 2 约为 **799.99997 MHz**。启动补丁在训练前配置 PLL，Linux CCU 识别同一模式。上板先核对 UART0 约 667 ns 位宽、DDR 冷启动训练及全容量读写，再在启动远端核后读取 `/sys/kernel/debug/clk/clk_summary` 的 `pll-ddr0`、`psi-ahb`、`apb0`、`apb1`、`riscv`、`riscv-axi` 和 `dsp`，验证持续采集及 Windows 录音。 [T113-i 用户手册](https://whycan.com/files/202304/T113-I/T113-i_User_Manual_V1.5.pdf) · [SPL 设置](../software/os/u-boot/patches/0003-sunxi-ddr3-800.patch) · [Linux CCU 补丁](../software/os/linux/patches/0014-sunxi-ddr3-800-sdm.patch)

## CPU DVFS

DVFS 使用单独的 `sun8i-t113i-kvmpanel-dvfs.dtb` 和 `kvmpanel-dvfs.fragment`。常规三份 DTB 的 PWM 控制器保持禁用。测试配置以 `userspace` governor 启动，在读到的启动频点上做初测。逐档验证后可切换到 `schedutil`，由 Linux 随负载选档。 [测试设备树](../software/os/linux/dts/sun8i-t113i-kvmpanel-dvfs.dts) · [配置片段](../software/os/linux/configs/kvmpanel-dvfs.fragment)

六个频点与电压来自 T113-i Tina 5.4 的 OPP 表。驱动读取 SID 偏移 `0x00` 的封装标记和 `0x28[15:12]` 的电压分档。已知 BGA 标记 `0x6400/0x7000/0x7c00` 按 Tina 规则选择 `a0` 或 `a1`，`a2` 的各档电压与 `a1` 相同。QFN 标记 `0x6000` 走 `b0`，最高频点 1104 MHz。未知标记或 SID 读失败时保持启动频点，SID 尚未就绪时由内核延期探测。 [Tina OPP](https://github.com/DongshanPI/T113i_DevKitF_Tina5SDK/blob/72afcd3/kernel/linux-5.4/arch/arm/boot/dts/sun8iw20p1.dtsi#L137-L207) · [Tina 分档逻辑参考](https://github.com/iLotusK9/linux_kernel_aw_t113/blob/master/drivers/cpufreq/sun50i-cpufreq-nvmem.c#L251-L291)

PE16 先保持无上下拉输入。驱动以 **200 kHz** 配好 PWM7，按标注值映射到 **1.05 V** 的启动目标，再切换引脚复用并等待 **8 ms** 后注册 regulator。这个目标用于现有 1008 MHz U-Boot 启动配置。后续电压切换也使用 8 ms 的等待值，按 C65 的一阶响应估算，到目标阶跃的 99% 约需 7.7 ms。PWM 提供者选择 HOSC 和 APB0 中较快的时钟，若 PWM6 已运行则沿用配对时钟配置。若有效计数时钟为 24 MHz，每个 PWM 计数约 2.98 mV，实际分辨率取决于实板时钟和分频。 [PWM 驱动来源](https://lore.kernel.org/linux-pwm/20260221183609.95403-1-privatesub2@gmail.com/)

占空比只依照图纸标注的 R25 15 kΩ、R28 13 kΩ、R24 100 kΩ、R22 20 kΩ 和 C65 100 nF（2026-12-09 网表位号，与 2026-12-07 版相同，阻容值与 2026-11-24 版相同）。按 0.600 V 的 FB 基准和 3.3 V PWM 高电平，`VDD_CPUFB ≈ 1.185 − 0.3575 × D`，`D` 为高电平占比。0.90、0.95、1.00、1.05、1.10 V 对应约 79.720%、65.734%、51.748%、37.762%、23.776%。实板以负载下的 `VDD_CPU` 校准，取样点与供电点之间还有标注 47–220 Ω 的 R29，PCB2 上位号为 R30，定为 100 Ω。 [Core 网表](../hardware/exports/2026-12-09/Netlist_Core_2026-12-09.enet)

构建沿用[组合内核](development.md#构建应用所需的内核模块和组合-dtb)的配置，追加应用补丁 0011–0013，最后叠加 `kvmpanel-dvfs.fragment`，编译 `sun8i-t113i-kvmpanel-dvfs.dts`。产物在 WSL 的 `~/work/KVMPanel/build/linux-kvmpanel-dvfs/`，内核为 `arch/arm/boot/zImage`。通过 ARM 内核和模块构建、四个相关驱动对象的 `W=1` 检查、相关 DT 绑定检查和四份 DTB 交叉检查。离线测试对照了六档 OPP 和三列电压，并以替代 SID 数据覆盖 81 个分档和错误用例。

上板前先核对 PE16 接管前的冷启动电压。按标注值计算，高阻时 `VDD_CPUFB` 约 **1.120 V**，高于 T113-i 的 **1.10 V** 推荐上限。Linux 接管发生在这段时间之后。供电确认后，从 UART0 查看 `T113 CPU VF table` 日志与 `/sys/devices/system/cpu/cpufreq/policy0/scaling_available_frequencies`。在 `userspace` 下逐档改变 `scaling_setspeed`，同步测 PE16 与 `VDD_CPU` 的启动、换档、纹波和负载波形，再验证自动调频。 [芯片电源规格](https://dl.100ask.net/Hardware/MPU/T113i-Industrial/T113-i_Datasheet_V1.4.pdf#page=62)

## C906、HiFi4 与 GPADC

C906 和 HiFi4 由 A7 上的 Linux remoteproc 加载。板级 DT 使用 CPUX mailbox 的通道 4 和 0，分别为 C906 和 HiFi4 预留固件、vring 和 RPMsg buffer。C906 固件从 `0x4fa00000` 加载，HiFi4 指令在 `0x00400000` 的 IRAM，数据在 `0x4fc00000` 起的 1 MB（2026-12-07 从 64 KB 扩大，见下文麦克风一节）。驱动沿用 MiniEVM 的寄存器、时钟和复位路径，内存分配使用本板的固定 DT carveout。默认手动启动。 [构建与上板命令](development.md#c906-和-hifi4) · [MiniEVM 驱动来源](https://github.com/nickfox-taterli/t113-linux/tree/4e1c29c35)

三个驱动通过 ARMv7 `W=1` 编译，最终内核和板级 DTB 已生成。已核对两份 ELF 的加载段、RPMsg resource table 与 DT 的地址和大小，预留区和本次 FEL 镜像互不重叠。QEMU 的板外测试通过，覆盖 Buildroot 镜像启动、固件目录、诊断程序和既有基础服务。两个核的复位、时钟和 RPMsg 收发待在实板验证。

Key 板经 H2 送来的 `KEY_ADC` 直连 STC 的 P3.2，经 Q3 连到 T113-i 的 `GPADC0`（`T113_ADC`），`GPADC1` 悬空。板级 DT 和内核配置开放 GPADC0 供 Linux 读取。GPADC0 的 IIO 设备名为 `sun20i-gpadc`。驱动每次读取 `in_voltage0_raw` 时发起一次转换，用数据就绪中断等待结果。驱动的 scale 为 1800 mV / 4096 计数。运行中的 `kvmd` 以 20 ms 周期读取，同全松开基准作比分类，设备树沿用现有 GPADC0 定义。首次接入时重编译了基础、DSI 和组合 DTB，产物与接入前逐字节一致。FUNC 单按才派发动作，双键开关机仍由 STC 独立处理。 [Core 网表](../hardware/exports/2026-12-09/Netlist_Core_2026-12-09.enet) · [路径覆盖与窗口](../software/app/ipkvm/README.md#机箱物理按键)

2026-11-23 E12 版按键使用三路 2.2 kΩ 上拉，BCLK+、BCLK−、FUNC 加权分别为 33 kΩ、15 kΩ、6.8 kΩ，下拉电阻（PCB2 为 R56）仍为 2.49 kΩ，全部 1%。`STC_5V=5.25 V` 时全松开最高为 1.75493 V，距 AVCC 推荐下限 1.782 V 约 27.07 mV。GPADC 的输入量程为 0 至 AVCC，推荐 AVCC 为 1.782–1.818 V。更高的 `STC_5V` 可能使松开读数截幅，`kvmd` 将 4095 作为全松开样本并保留基准。 [T113-i 数据手册 §2.11.10、表 5-2](../hardware/reference/datasheets/T113-i_Datasheet_V1.4.pdf) · [按键电阻和标称电压](../hardware/T113_signal_allocation.csv)

## MIPI DSI

2026-12-13 起显示栈换成全志 disp2 厂商驱动（[补丁 0016](../software/os/linux/patches/0016-sunxi-t113-disp2.patch)），不再用主线 sun4i-drm。来源是 AvaotaSBC/linux 7c2a339 的 5.15 BSP，只编 sun8iw20 用到的部分（`lowlevel_v2x`、DSI 4.0 的 `de_dsi.c`、`de_lcd_sun50iw10.c`）。驱动在 `drivers/video/fbdev/sunxi`，选项 `AW_DISP2`，要求关掉 `DRM_SUN4I`。用户态接口是 `/dev/fb0` 和厂商 `/dev/disp` ioctl，没有 DRM 设备。

- **解锁的硬件**（按驱动的 sun8iw20 特性表）：DISP0 接 LCD，一路 VI、一路 UI 通道，每通道 4 层，两路都能缩放（行缓冲 2048），VI 通道带 FCE/BWS/LTI/peak 增强和 LBC 压缩输入；DISP1 接 TCON TV，一路 VI 通道。两路都能写回（截屏或离屏合成），另有 PQ 调参接口、TCON LCD0、TCON TV 和 DSI 4.0 主控。特性表里 T113 不支持 SMBL，`AW_DISP2_SUPPORT_SMBL` 只编进代码，不起作用。T113 的 HDMI、eDP、e-ink 没有硬件，只编了 disp2 核心需要的空实现。
- **设备树**：[`kvmpanel-display.dtsi`](../software/os/linux/dts/kvmpanel-display.dtsi) 用一个 `allwinner,sunxi-disp` 节点包下 DE、显示 TOP、TCON LCD0/TV 和 DSI+D-PHY，时钟、复位换成主线 sun20i-d1 CCU 的编号，`iommus = <&iommu 2>`（DE 是 IOMMU 主设备 2，依赖补丁 0009）。面板参数写在 `allwinner,sunxi-lcd0` 节点，沿用厂商属性名。主线的 `display_clocks`、`mixer0/1`、`tcon_top`、`tcon_lcd0/tv0`、`dsi`、`dphy` 全部禁用：sunxi_defconfig 里的 DE2 CCU 驱动会在 `clk_disable_unused` 时关掉 disp2 直接写寄存器打开的 DE 门控，D-PHY 驱动会独占 DSI 复位。补丁里新加了两个绑定（`display/allwinner,sunxi-disp.yaml`、`allwinner,sunxi-lcd.yaml`），给厂商属性定了类型。
- **显存**：帧缓冲和 `DISP_MEM_REQUEST` 的内存都走 DMA API（`dma_alloc_coherent`），经 IOMMU 映射，`smem_start` 和 `DISP_MEM_GETADR` 返回的是 DE 的 IOVA，只能用驱动自己的 `mmap`。厂商代码原本在 `CONFIG_DMABUF_HEAPS` 打开时改用 `system-uncached`/`reserved` 两个 dma-heap，主线没有，已改成恒走 DMA API，与下节打开的主线 heap 互不影响。
- **旧路径**：[DSI 设备树](../software/os/linux/dts/sun8i-t113i-kvmpanel-dsi.dts)、`kvmpanel-dsi.fragment` 和补丁 0001、0002、0004 是主线 sun6i DSI 的实现，保留备查，组合 DTB 和板级配置不再用。0001–0004 仍可照常应用，`DRM_SUN4I` 关掉后不参与编译。
- [卖家参考包](../hardware/reference/display/TD4322.zip) 的面板采用 4 lane、RGB888、1080×1920、140.640 MHz 像素时钟和 Command Mode，初始化发送 Generic Long Write。参考包针脚图的四组数据对和时钟对与 CN2 网表的信号名称、lane 顺序和极性相符。2026-12-09 版 MIPI1 换成反向的 WP7B-P040VA1-R8000，针脚号整体镜像，DISP_RST、DISP_TE、DISP_ERR 分别经 MIPI1.13、15、14 连到 PD19、PD14、PD16。面板类型、供电时序和复位方式需要结合拆机屏实物确认。

### 用户态 DMA 缓冲区

[显示配置片段](../software/os/linux/configs/kvmpanel-display.fragment) 打开主线的 dma-buf heap 和 udmabuf，用户态用它们分配缓冲区，再把 fd 交给 `/dev/disp`、G2D、Cedrus 或 CSI：

| 来源 | 设备节点 / 调用 | 内存 | 适用 |
|---|---|---|---|
| system heap | `/dev/dma_heap/system`，`DMA_HEAP_IOCTL_ALLOC`（`<linux/dma-heap.h>`） | 零散页，CPU 映射带缓存 | IOMMU 后面的设备：DE（master 2）、G2D（3）、Cedrus（0） |
| CMA heap | `/dev/dma_heap/default_cma_region`，旧名 `reserved` 也在 | 物理连续，取自 32 MiB CMA | 不经 IOMMU 的 CSI；不够时用 `cma=` 启动参数加大 |
| udmabuf | `/dev/udmabuf`，`UDMABUF_CREATE`（`<linux/udmabuf.h>`），memfd 须加 `F_SEAL_SHRINK` | 已有 memfd 的页 | 把应用现成的共享内存交给 IOMMU 设备 |
| 帧缓冲 | `/dev/fbN`，`FBIOGET_DMABUF`（`<video/sunxi_display2.h>`） | fb 显存，写合并 | 让 G2D 直接往 fb 写，或把 fb 当图层源 |

- **送进显示**：`/dev/disp` 的 `DISP_LAYER_SET_CONFIG2`（参数 `{screen, &cfg[0], n, 0}`）里图层 `info.fb.fd` 填 dma-buf fd，`info.fb.size[]`、`align[]`、`format` 描述平面，驱动按格式从缓冲区起点算出各平面地址。每次提交都会重新映射并在下一帧换下旧缓冲时解除映射，所以用户态可以在提交前随意写，提交后不要再改正在显示的缓冲区。接 LCD 的 DISP0 有一路 VI 通道（YUV/RGB）和一路 UI 通道（RGB），都能缩放，每通道 4 层，共 8 层。
- **导入规则**：补丁 0016 让 disp2 以 `DMA_BIDIRECTIONAL` 映射导入的缓冲区（厂商原来的 `DMA_FROM_DEVICE` 在 ARMv7 上会作废 CPU 刚写进缓存的内容，system heap 的画面会花），改用 6.18 要求的 `_unlocked` 映射调用，并把最大段长调到 4 GiB，让 IOMMU 把零散页映成一段。DE 和 G2D 每个平面只认一个起始地址，映射后不是一段连续 DMA 地址的缓冲区会被拒绝，例如没有 IOMMU 时的 system heap 缓冲区。G2D 在补丁 0015 里做了同样的修改。V4L2 设备（G2D 前端、Cedrus、CSI）走 vb2 自己的 dma-buf 导入，不受这里影响。
- **缓存**：system heap 和 udmabuf 的 CPU 映射带缓存，CPU 写完由设备读时靠导入方映射时的清缓存保证；设备写完 CPU 要读（G2D 输出、写回截屏），读之前用 `DMA_BUF_IOCTL_SYNC` 的 `DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ`。fb 和 CMA heap 不需要。
- **uAPI 头文件**：`include/uapi/video/sunxi_display2.h` 补丁后可直接给用户态编译（用户态下自带 `stdbool.h`、`stdint.h`，驱动内部的函数表放进 `__KERNEL__`）。`FBIOGET_DMABUF` 原先定义在驱动 `.c` 里，没有厂商 heap 时返回成功却不给 fd；现在导出 fb 的 DMA 内存，结构 `fb_dmabuf_export` 和 ioctl 号移到 uAPI 头。
- **没有 DRM**：disp2 不注册 DRM/KMS 设备，没有 plane、atomic 或 page flip 接口。双缓冲用 `/dev/fb0` 的 `FBIOPAN_DISPLAY` + `FBIO_WAITFORVSYNC`，多图层用 `/dev/disp` 图层 ioctl 和 `DISP_VSYNC_EVENT_EN`。

2026-12-13 验证（只有构建，没有运行）：0001–0016 在干净的 6.18.64 上依次应用，结果与构建树一致。带全部板级片段的 ARM `zImage` 0 错误 0 警告，disp2 单独编成模块（`disp.ko`）也能链接。disp2 目录用默认告警构建 0 警告；厂商代码缺原型的告警在该目录关掉了。dma-buf 相关改动的文件（`disp_private.c`、`fb_core.c`、`fb_platform.c`、G2D 的 `g2d.c`）再用 `W=1` 编，只有 G2D 原有的 `g2d_fops` 未用一条。用户态程序包含导出的 `video/sunxi_display2.h`、`linux/dma-heap.h`、`linux/udmabuf.h` 能用 `-Wall -Wextra` 编过。组合 DTB 编译时只有两条重复单元地址告警（禁用的主线 `clock-controller@5000000`、`lcd-controller@5461000` 与 disp2 节点同址）。`dt-validate` 只剩 4 条既有告警，两个新绑定的示例通过。checkpatch 新写的文件（td4322 面板、绑定、Kconfig）0 问题，其余是厂商代码风格，另有缺 Signed-off-by。QEMU 没有 DE 模型。实板待测：disp2 探测和 IOMMU、PLL_VIDEO0 实际频率、`lcd_used=1` 后的 TE 与看门狗、`/sys/class/backlight/lcd0`、fb0 显示、heap 缓冲区作为图层和 G2D 输入、`FBIOGET_DMABUF`。

### TD4322 刷新与背光

面板驱动是 disp2 框架里的 `lcd/td4322.c`（`LCD_SUPPORT_TD4322`），初始化序列、延时和 0x3A/0x2A/0x2B 地址窗口与原 drm_panel 驱动一致。上电顺序：VCI（`lcd_power`）、VDDI（`lcd_power1`）、DSI 引脚和 VCC-DSI（`lcd_pin_power`），20 ms 后 PD19 复位拉低 120 ms、释放后再等 120 ms，然后发初始化命令、打开 TCON。关机先停 TCON，再发 Display Off 和 Sleep In，最后复位、断电。

lcd0 的时序：`lcd_ht` 1302、`lcd_hbp` 82（含 12 的同步宽度）、`lcd_vt` 1957、`lcd_vbp` 21（含 5）。disp2 的 `lcd_dclk_freq` 只能写整 MHz，填 141。PLL_VIDEO0 按 24 MHz × N / M 出频，846 MHz 的 lane 速率凑不出来，实际会落到 840 或 852 Mbit/s/lane，帧率约 55 Hz，上板实测。

TE 接在 PD14，不是 TCON 的 io0 触发脚，硬件 TE 触发用不上。补丁给 disp2 加了 `lcd_dsi_te = 3`（`LCD_TE_GPIO`）：TCON 不开内部触发，PD14 的边沿中断（`GPIO_ACTIVE_HIGH` 取上升沿）提交影子寄存器并启动一帧（TCON 触发 + DSI HSTX）；半帧内的重复边沿丢弃，上一帧还在传就跳过；连续两个名义帧周期没有 TE 时，hrtimer 看门狗按帧周期补发，并限频打印警告。LP 命令（DCS/Generic 写、DCS 读）开始前会等在途帧结束并暂停新帧，因为厂商的 `dsi_dcs_wr` 等 5 ms 不到空闲就强行复位 DSI 指令引擎，会切断正在传的帧。

亮度用 DCS 0x51 写，disp2 为每个启用的 LCD 注册 `/sys/class/backlight/lcd0`（0–255，默认 184）。kvmd 在只有一个背光设备时会自动选它。厂商的 ESD 检测（`DISP2_LCD_ESD_DETECT`）依赖 TCON 中断，GPIO TE 下不适用，没有打开。

PD12（CTRL）、PD13（EN_VO3）和 MIPI1 经 R1/R2 共用 SGM3851A 的两条控制线路。2026-11-24 起的网表都是这样接的，此前设备树和说明把两脚写反，2026-12-07 已改正。lcd0 节点 `lcd_used = <0>`，与原 panel@0 禁用的意图相同：确认面板型号、VCI/VDDI、复位脉宽和 TE 极性后改成 1。没有启用 LCD 时 `/sys/class/backlight` 为空；`/dev/fb0` 预期仍按 1080×1920 ARGB8888 分配，未验证。上板后测频，验证黑白与色条、亮度、持续翻页、TE 丢失时的看门狗和休眠恢复。 [卖家参考包](../hardware/reference/display/TD4322.zip) · [disp2 来源](https://github.com/AvaotaSBC/linux/tree/7c2a33957cb82e522885992ec26331d1c1c6db28/bsp/drivers/video/sunxi/disp2/disp)

### SGM3851A 电源和 SWIRE

组合 DTB 下，驱动请求 3V3_DISP，保持 PD13（EN_VO3）和 PD12（CTRL）同时为低至少 100 µs，再先后拉高两脚。关机时将两脚拉低至少 100 µs。芯片 VIN 冷启动的默认输出为 ELVDD +4.6 V、ELVSS −2.5 V、AVDD +6.1 V。板级设备树省略可选的 `sgmicro,swire-pulses`，启动时没有编程脉冲。

通过 `/sys/bus/platform/devices/pmic/voltages_uv` 一次写入三个有符号微伏值，顺序为 `ELVDD ELVSS AVDD`。驱动先按手册表 1 校验整组，再只为变化的输出发命令。读取返回驱动记录的目标电压。若 I/O 失败造成设定状态未知，读取返回错误。 [驱动与绑定](../software/os/linux/patches/0007-regulator-sgm3851a.patch) · [SG Micro 手册](https://www.sg-micro.com/rect/assets/28610e17-9fe0-4f6d-afeb-2e8defd416f3/SGM3851A.pdf)

| 输出 | 运行时支持值 | 出厂默认 |
|---|---|---|
| ELVDD | +4.7～+5.0 V，步进 0.1 V | +4.6 V |
| ELVSS | −5.4～−1.4 V，步进 0.1 V | −2.5 V |
| AVDD | +5.8～+7.9 V，步进 0.3 V | +6.1 V |

```sh
cat /sys/bus/platform/devices/pmic/voltages_uv
printf '%s\n' '4600000 -2500000 6100000' > /sys/bus/platform/devices/pmic/voltages_uv
```

示例保持出厂设定。只要 ELVDD 仍为 +4.6 V，就可沿用该值并调整其他两路。调高 ELVDD 后，表 1 没有恢复到 +4.6 V 的 SWIRE 命令，需要让 SGM3851A 的 VIN 重新上电。若刚调整过电压，热重启或重新绑定驱动前先让 VIN 完整掉电，保证硬件回到驱动的默认起点。首次验证先断开面板，因为 CN2 与 PMIC 经 R17/R13 共用控制线。驱动在使能后等待至少 450 µs，帧内高低电平各 10 µs，帧间保持高电平至少 80 µs。实板用逻辑分析仪核对 PD13 的脉宽及上升沿数，同时测三路输出电压。离线编码测试覆盖表 1 的全部 53 个命令、ELVDD 默认值及 65 个非法输入。

## USB0 gadget

板上运行 `kvmpanel-gadget --help` 查看组合与镜像参数。默认键盘、相对鼠标、绝对鼠标各一个 HID，存储使用一个 bulk 功能。LUN0 是只读光驱，LUN1 是虚拟 U 盘，LUN2 是共享盘。介质路径可留空，两个磁盘槽默认只读。启用写入前应先卸载同一镜像的本地文件系统。

每个绝对鼠标 Input 报告都是 7 字节，首字节为 report ID `0x02`，后接 6 字节鼠标数据；单独或合并鼠标、开关遥测时均相同。每个厂商遥测 Output 报告都是 64 字节，首字节为 `0x03`，后接 63 字节数据。启用绝对鼠标时两者共用接口。关闭绝对鼠标且启用遥测时，遥测独占一个 IN，相对鼠标保持无编号的 boot 报告（subclass 1、protocol 2）。默认组合仍使用独立的无编号 boot 相对鼠标。HID 的 `no_out_endpoint=1` 使主机的 SET_REPORT 走 EP0。QEMU host 读到三个独立 LUN 的标记，并从 hidraw 到 /dev/hidgN 逐字节比对了默认的 64 字节报告。NCM、RNDIS、ACM 的合法组合已解绑重建并配置成功。

T113-i 手册 USB2.0 OTG 一节给出 EP1–EP5 各一个 IN、一个 OUT，FIFO 共 8 KiB + 64 B。默认组合启用麦克风时占 5 IN / 1 OUT。6.18.64 的 sunxi MUSB 五端点表按每方向 512 B 单缓冲配置。脚本在绑定前计算预算，dummy_hcd 无法测出 T113-i 的端点上限或 FIFO 行为。MUSB、冷启动 BIOS、Windows hidapi 和实际多 LUN 主机兼容性待实板验证。

### USB0 升级模式

主机连接 Download / COMM 的 USB0。升级请求确认后，独立 systemd 服务摘除正常 USB 组合，再在同一个 UDC 上绑定只有一个厂商接口的维护设备 `1d6b:0105`。FunctionFS 提供一个 Bulk IN 和一个 Bulk OUT，高速最大包为 512 B。Windows 使用 Microsoft OS 1.0 的 `WINUSB` 兼容 ID 和 `DeviceInterfaceGUID` 属性发现设备。内核启用 `CONFIG_USB_CONFIGFS_F_FS`。 [FunctionFS 描述符](https://cdn.kernel.org/doc/html/latest/usb/functionfs-desc.html) · [WinUSB 自动安装](https://learn.microsoft.com/en-us/windows-hardware/drivers/usbcon/automatic-installation-of-winusb)

以太网升级期间 USB0 保持解绑。升级服务在切换前检查实际 LUN，主机仍连接可写虚拟盘时拒绝切换。正常 USB 组合及只读 LUN 的实际挂载路径保存在运行时，维护进程退出后先恢复设备，再通知 `kvmd` 重新打开 HID 和音频。应用试启动时维护服务跨 `kvmd` 重启保留 USB0 状态。USB2 继续提供 UART0 调试。 [升级和主机操作](../software/os/debian/usb-update.md)

ARM QEMU 的 dummy_hcd 通过 USB 控制请求核对了高速描述符、`WINUSB` 兼容 ID 和接口 GUID。验证还覆盖可写 LUN 拒绝切换、只读 LUN 恢复、维护进程被强制终止后的清理，以及以太网升级进程退出后等待应用试启动完成。实际 Windows 驱动枚举和 T113-i MUSB 的持续吞吐待实板验证。

### USB/IP 透传

操作者电脑用 USB/IP 服务端（Windows 用 usbipd-win，Linux 用 usbipd）导出设备，KVM 上的 `kvmpanel-usbproxy` 通过 TCP 导入，挂到本机 `vhci_hcd`（`CONFIG_USBIP_VHCI_HCD`），再用 libusb 认领选中的接口，把它们作为 USB0 gadget 的附加功能交给被控 PC。VHCI 根集线器的 `interface_authorized_default` 先写 0，只授权被选中的接口，本机的 usbhid 等驱动不会抢占远端设备。kvmd 按事务切换 USB0：先存快照，再释放端点（释放顺序为麦克风、ACM、网卡、合并鼠标、存储）、带 `PASSTHROUGH_DIR` 重建组合；失败、远端断开或 kvmd 重启后都按快照恢复原组合。 [透传设计](superpowers/specs/2026-12-07-usb-passthrough-design.md)

后端按接口选择。只有一个中断 IN、最多一个中断 OUT 的普通 HID 接口（FIDO2/U2F 即属此类）用 `f_hid`，6.18.64 的 `HIDG_MINORS` 是 4，默认组合最多已用 3 个；`f_hid` 用满时 kvmd 把 HID 接口改走 FunctionFS。其他接口用 FunctionFS，挂载时加 `no_disconnect=1`，代理关闭 ep0 不会解绑整个 gadget；描述符带 `FUNCTIONFS_ALL_CTRL_RECIP`，发给设备本身的厂商请求也交给代理。以下接口直接拒绝：等时端点、boot 键鼠、大容量存储、智能卡（暂不做 CCID）、音视频、集线器、包长超过 512 B 或带高带宽位、非零控制端点、多个备用设置（f_fs 不论备用设置都启用全部端点，也不把 SET_INTERFACE 告诉用户空间，代理没法转发切换），以及 f_fs 不接受的类描述符（只收 HID、CCID、DFU 接口的 0x21 描述符，丢掉其他描述符会让主机驱动缺信息）。

FunctionFS 的几处行为决定了代理的写法：不设 `FUNCTIONFS_VIRTUAL_ADDR` 时端点文件按描述符顺序叫 `ep1..epN`，发给端点的 SETUP 里 wIndex 是这个序号，发给接口的 SETUP 里 wIndex 是函数内接口号，代理换回远端的端点地址和接口号再转发；f_fs 不设 `req->zero`，传输恰好是整包时由代理补零长度包；OUT 带数据阶段的控制请求在读出数据时就已应答，远端失败后无法再 STALL。代理两头都只看得到包，看不到对方的传输长度，所以每次读最多一个 gadget 包（远端 IN 侧在全速设备上可攒到一个高速包，遇短包提前结束）：读多了，主机发恰好整包又不带零长包时读会一直挂着。代价是批量吞吐不高，按包走一次 USB/IP 往返。

远端读取不设超时。vhci_hcd 上取消传输是异步的：UNLINK 到达服务端前设备已经给出的数据仍会完成这次被取消的传输，libusb 报超时、rusb 丢掉已收的字节。HID 搬运原来每 100 ms 超时重读，QEMU 里 CTAPHID 应答因此稳定丢失，真实网络往返更长，丢得更多。现在中断 IN 和批量 IN 都一直等，会话结束时进程直接退出。

QEMU 端到端用 `software/os/linux/qemu-passthrough-smoke.sh zImage rootfs.cpio.gz bindir [log]`，`bindir` 放 ARM 构建的 `kvmpanel-usbproxy` 和 `usbip_fake_fido`、`usb_bulk_echo` 两个示例（`cargo build --release --target armv7-unknown-linux-musleabihf --bin kvmpanel-usbproxy --examples`，链接参数同 Buildroot 的 `kvmd.mk`），gadget 脚本取当前源码。来宾内依次跑：假服务器（接口 0 是 CTAPHID，接口 1 是厂商类批量回环）→ `kvmpanel-usbproxy run` 导入到 `vhci_hcd`，接口 0 选 `hid`、接口 1 选 `ffs` → 照 kvmd 的释放计划合并鼠标腾出一个 IN 端点，带 `PASSTHROUGH_DIR` 重建组合 → 在 dummy_hcd 主机侧找用途页 0xF1D0 的 hidraw，发 CTAPHID INIT 并核对 nonce → 对 gadget（按默认 VID:PID 找，VHCI 那侧的远端设备也有同样的接口）的回环接口发 512、1000、64 字节并读回比对 → 杀掉服务器，代理报 `stopped` 后非零退出、VHCI 端口已空 → 用默认组合重启并到 `configured`。内核按 [组合验证](development.md#buildroot-与-qemu-的组合验证) 的四个片段配置即可（`kvmpanel-gadget.fragment` 带 VHCI，`qemu-gadget.fragment` 带 dummy_hcd 和 hidraw）。服务器断开时 VHCI 已自行卸下端口，代理再卸会打印 `detach port 0: Invalid argument`，属正常。

验证记录（2026-12-08）：WSL 交叉构建代理和示例，`linux-pt-qemu` 内核（6.18.64）加 Buildroot plan2 rootfs。0b59052 只有 `f_hid` 时四个 PASS；加入 FunctionFS 后五个 PASS，连跑三次稳定。只用了全速远端设备和高速 gadget，未上实板。

实板待测：YubiKey 经 usbipd-win 导出、经 KVM 接回同一台 PC，在 Windows 浏览器里完成 WebAuthn 注册、登录和 U2F；T113-i MUSB 上的端点和 FIFO 预算。

## 麦克风与 USB 音频

按 2026-12-07 网表，Key 板 4 颗 ICS-41351 共用 PB12（DMIC_CLK），PB11（DMIC_DATA0）上是 U3（SELECT 接 GND）和 U2（接 3.3 V），PB10（DMIC_DATA1）上是 U13（接 GND）和 U1（接 3.3 V）。四颗在 Key 板上从左到右依次为 U1、U13、U2、U3，间距约 21.5 mm。Core U6 也接在 DATA1，SELECT 接 3.3 V，与 U1 占同一时隙，按不贴处理；以后需要参考麦克风时再启用。板级 DTS 不再设 `allwinner,data-lane`，驱动按 4 声道使能 DMIC_EN 的 bit 0–3，`CH_MAP` 保持复位值 `0x76543210`，PCM 通道 0/1 来自 DATA0 的两个时隙，2/3 来自 DATA1。沿用原假设，SELECT 接 3.3 V 的麦克风在每条数据线的前一个时隙，对应通道 0 为 U2、1 为 U3、2 为 U1、3 为 U13，实板待确认。补丁 0010 保留，单数据线的板子仍可用 `allwinner,data-lane`。板级内核配置禁用 GPIO 和 PWM 蜂鸣器驱动。 [麦克风手册](https://invensense.tdk.com/wp-content/uploads/2020/07/DS-000157-ICS-41351-v1.4.pdf) · [DMIC 驱动补丁](../software/os/linux/patches/0010-sunxi-dmic-data-lane.patch)

音频桥以 48 kHz 让 T113-i DMIC 使用 64× 硬件抽取，PB12 的目标 PDM 时钟是 3.072 MHz。这是 T113-i 标准采样档位的最高 PDM 时钟，也是在麦克风 2.97–3.3 MHz 高性能模式内的典型值。麦克风由时钟选模式，SELECT 用来选声道。Linux 输出 48 kHz 四声道 S24_LE，每 30 帧（480 字节）经一个 RPMsg 包送到 HiFi4，约 1600 包/秒。HiFi4 用 [阵列处理库](../software/firmware/micarray/README.md) 处理后输出 16 kHz 单声道 S24_3LE，再送入 UAC2。沿用 DMIC 驱动的硬件高通设置。 [T113-i 用户手册 §8.2.5.3](https://www.scribd.com/document/995591368/T113-i-Series-User-Manual-V2-2) · [麦克风手册表 2、6](https://invensense.tdk.com/wp-content/uploads/2020/07/DS-000157-ICS-41351-v1.4.pdf)

2026-12-07 起 HiFi4 固件和 `kvmd` 音频桥都用新协议，旧的 `KVA1` 包按未知包原样回显：

| 请求 | 回复 |
|---|---|
| `KVA2` + 30 帧 × 4 声道 S24_LE（480 字节） | `KVO2` + 10 个 16 kHz 样本 S24_3LE（30 字节） |
| `KVC1` + `{1, directional, denoise_auto, strength, layout, postfilter}` | `KVK1` + `{full_supported, effective_strength, flags}` |

- 长度不对、`KVC1` 版本不是 1、未知标签：不处理，按原 echo 回显。
- `KVC1` 和当前设置相同时不重新配置，音频桥可以每秒重发一次来读强度。固件启动时用库的默认设置（指向性开、自动降噪、强度 40、`key4`、Wiener 后滤波）。
- `postfilter`（第 9 字节，原为保留的 0）：0 为 Wiener，1 为 GTCRN。版本号仍是 1，旧 `kvmd` 发 0，照旧用 Wiener。固件不含 GTCRN 时忽略 1。`flags` 的 bit0 表示固件含 GTCRN，bit1 表示 GTCRN 正在使用。旧固件的 `KVK1` 没有这个字节，`kvmd` 两种长度都接受，按 `flags` = 0 处理。
- `full_supported` 为 0 表示固件只有原始路径（GCC 构建）。完整处理要用 XCC 构建：`make -C software/firmware/t113-amp XCC=1 O=<输出目录> <输出目录>/hifi4-echo.elf`（默认含 GTCRN，`GTCRN=0` 只有 Wiener），前提是装好 XtensaTools RI-2020.4 并运行过 `software/firmware/micarray/hifi4/xcc.sh ndsp`。Buildroot 里跑不了 XCC，构建镜像时把 `KVMPANEL_AMP_HIFI4_ELF` 设为这个 ELF 的路径，包会装它而不是 GCC 版本。
- 板级 DT 的 `dsp_data` 从 64 KB 扩到 1 MB（`0x4fc00000`–`0x4fcfffff`），放约 100 KB 的处理状态和 32 KB 栈；已重编组合与 DVFS DTB，反编译对比只有这一项变化，基础和 DSI DTB 不变。不与 vring、buffer 和 FEL 镜像重叠。
- 固件新增窗口溢出向量、数据缓存初始化和 0x60000000 区的写回缓存映射，私有数据经缓存访问，vring 和 buffer 仍不缓存。启动时写 CPENABLE（全开）、FCR、FSR 和 PREFCTL，这几个寄存器在这颗核的配置里没有确定的复位值。内存布局和模拟器验证见库的说明。
- 异常记录：HiFi4 遇到意外异常或中断时停住，并在不缓存的 `0x4fc00f00` 写 6 个字：`0x5845564b`（"KVEX"）、向量偏移（`0x1fc` 为内核异常，`0x23c` 为双重异常）、EXCCAUSE、EPC1、EXCVADDR、DEPC。启动时清零。HiFi4 不响应时在 Linux 上用 `devmem 0x4fc00f00 32`（依次加 4）读取；EPC1 可用 `xt-addr2line` 或 `nm` 对照固件 ELF。
- 待实板验证：HiFi4 在新地址映射和缓存下能启动并收发，1 MB 预留生效，XCC 固件的实际负载（模拟器理想值约 36–37 MHz，峰值块约 50 MHz，DDR 缓存未命中约再多 3.6–5.6%），以及 1600 包/秒下不丢包。

在 KVM 的「USB 功能」启用麦克风并应用后，Windows 10 1703 及以上可用内置 USB Audio 2.0 驱动识别 KVMPanel 麦克风。首次启动默认启用麦克风，默认组合合计 **5 IN / 1 OUT**。麦克风功能占一个等时 IN，USB 音频 OUT 和控制中断端点均关闭。合并鼠标后，麦克风与 NCM、RNDIS 或 ACM 同开仍需 6 个 IN，须再释放一个 IN。Dashboard 显示音频桥的启动、就绪和不可用状态。「就绪」表示桥已向 USB 音频播放进程送出 PCM。 [Windows USB Audio 2.0 驱动](https://learn.microsoft.com/en-us/windows-hardware/drivers/audio/usb-2-0-audio-drivers)

使用包含本次 HiFi4 固件和 ALSA 工具的镜像。首次上板先测 PB12，用 `arecord -c 4` 分别对着四个声孔录音，核对 PCM 声道顺序、纯风扇和说话时的电平，并确认 1600 包/秒的 RPMsg 交换不丢帧。随后在 Windows 选择 KVMPanel 输入，验证录音、停止重开、USB 重枚举和默认组合的键鼠、遥测、虚拟介质。HiFi4 按方向跟踪、MVDR 和后滤波处理（见库的说明），指向性关时输出四路平均后抽取的原始路径。Core U6 和 Key U1 在 DATA1 的同一时隙，二者只贴一颗：贴 U1 时布局用 `key4`，拆 U1、贴 U6 时用 `key3_ref`，ch2 变成背面参考麦，它在 2 kHz 以下作为 MVDR 的一路，用来抵消显卡噪声。布局必须和实际贴的麦克风一致；库不再自动检测坏掉或没贴的通道，布局设错时 MVDR 会用错误的几何。装好外壳后，用四路实录比较原始路径和指向性处理，并用 Whisper 对比原始、指向性和几档强度下的识别结果，再定参数。指向性、自适应降噪、强度和布局在 Windows 上位机里设置（经 HID 的 `config.patch`），`kvmd` 每秒经 `KVC1` 发给 HiFi4，并从 `KVK1` 读回实际强度。 [镜像准备](../software/os/debian/README.md)

## LT8619C 和并行 CSI

U26 的 D8–D15 接到 CSI_D0–7，控制 I²C 使用 PE14/PE15、七位地址 0x32。Linux 探测时保持 PC3（LT_RESET_N）为低 100 ms，释放后等待至少 50 ms，再通过 I²C 识别芯片、初始化接收器、写入 EDID，并控制 HPD 和 BT.656 输出。默认 EDID 1.3 首选 1080p30，另含 720p60 和 VGA。寄存器 0x6089 选择内部参考，REXT 接 1.8 V。配置随驱动启动写入芯片寄存器和 EDID RAM。 [Rockchip 源码](https://github.com/rockchip-linux/kernel/blob/develop-6.1/drivers/media/i2c/lt8619c.c) · [Lontium 产品资料](https://www.lontiumsemi.com/uploadfile/202410/9301611728be52d.pdf)

GPIO15 复用成低有效全局中断，接到 T113 的 PE17。线程通过 I²C 读取并清除视频时钟、同步和 VIC 标志，再通过 V4L2 子设备上报时序变化。驱动在连续清除失败或中断没有匹配标志时停用 IRQ，用户空间仍可查询时序。GPIO13 设为输入，接 HDMI 5 V 分压，V4L2 的 `rx_power_present` 每次读取当前电平。已取得的寄存器表没有 GPIO13 的独立事件，5 V 有无通过该只读控件查询。清除位的低有效脉冲根据寄存器复位状态推断，上板先核对 PE17 的极性及清除后的电平。 [接收器驱动](../software/os/linux/patches/0003-2-media-capture-drivers.patch) · [寄存器表与参考程序归档](https://gitcode.com/open-source-toolkit/082c0)

独立的 sun20i-csi 采用社区 D1 CSIC 驱动，经 Tina VIN 和手册核对 TOP、parser、DMA、IRQ；DMA0/1 的 GIC SPI 为 95/96，parser0 为 100。板级链路用单通道 BT.656 嵌入同步、8 位 SDR 和 UYVY8_2X8，捕获队列使用 VB2 DMA 连续缓冲。开始上板验证时可从 CMA 32 MiB、4 个 VGA 缓冲起步。[CSIC 原补丁系列](https://lore.kernel.org/linux-media/20260930154835.402684-1-tien.nguyenminh@embeddedlinux.blog/) · [寄存器手册 §6.1](https://dl.linux-sunxi.org/T113-S3/T113-S3_User_manual_v1.1_20210830.pdf)

8 位 SDR 在一个 PCLK 周期传 1 字节，YUV 4:2:2 每像素占 2 字节。T113-i 手册表 5-21 的时钟上限 148.5 MHz 对应 148.5 MB/s 或 74.25 Mpixel/s。以下用十进制 MB，标准 CTA 总时序为 2200×1125。[本板 SoC 数据手册](../hardware/reference/datasheets/T113-i_Datasheet_V1.4.pdf)

| 模式 | 有效画面载荷 | 含消隐所需字节时钟 | 结论 |
|---|---:|---:|---|
| 1920×1080p60 | 248.832 MB/s | 297 MHz | 超过上限，削减软件帧率也不能接收这一输入时序 |
| 1920×1080p30 | 124.416 MB/s | 148.5 MHz | 理论可行，正好到上限；边沿裕量、像素顺序、丢帧待实板验证 |

上板先用 `media-ctl -p` 识别 LT 子设备和捕获节点。插拔 HDMI 时对照 `v4l2-ctl -d /dev/v4l-subdevN --get-ctrl=rx_power_present`、`/proc/interrupts` 和 PE17 波形。读取 `v4l2-ctl -d /dev/v4l-subdevN --query-dv-timings`，锁定后执行 `--set-dv-bt-timings query`。以实际宽高设置 CSI sink，例如 `media-ctl -V '"sun20i-csi-bridge":0 [fmt:UYVY8_2X8/640x480 field:none]'`，再用 `v4l2-ctl -d /dev/videoN --set-fmt-video=width=640,height=480,pixelformat=NV12 --stream-mmap=4 --stream-count=120 --stream-to=/dev/null` 验证。应用可订阅接收器子设备的 `V4L2_EVENT_SOURCE_CHANGE`，拔线或换模式后查询 DV timings，再 STREAMOFF、释放缓冲、重新设置时序和格式、重新排队。

## JPEG/MJPEG 编码

T113-i VE 的 JPEG/MJPEG 编码规格为最高 1080p60。本板 HDMI 输入受 LT8619C 至 CSI 的 8 位总线限制，默认 EDID 首选 1080p30。上游 Linux 6.18.64 的 Cedrus 提供解码路径。[Cedrus 队列实现](https://github.com/gregkh/linux/blob/v6.18.64/drivers/staging/media/sunxi/cedrus/cedrus_video.c)

本项目从 T113 Linux 6.18.39 补丁移植 JPEG 编解码和 D1/T113 IOMMU。组合 DTB 启用 VE 电源域、时钟、复位、IRQ 和 IOMMU。编码与解码节点共享 VE，驱动对同时打开两类节点的操作返回 `EBUSY`。`kvmd` 自动查找 `cedrus-enc`，将 CSI 的 YU12 帧转换为带对齐填充的 NV12，通过 V4L2 M2M 输出独立 JPEG 帧。现有截图和视频流共同使用该路径，设备缺失或编码失败时回退 libjpeg-turbo。 [本项目移植补丁](../software/os/linux/patches/0009-sunxi-t113-cedrus-jpeg.patch) · [公开 JPEG 编码提交](https://github.com/sunxi-mainline/t113-linux-6.18.39/commit/e61479adcc4df0e462e2e4548f095082a0b190dd) · [软件配置](../software/app/ipkvm/README.md#板端接口)

已核对补丁顺序，构建 ARM `zImage`、组合 DTB 和静态 `kvmd`，VE 与 IOMMU 节点通过绑定检查。离线检查覆盖 1366×768 等模式的 NV12 填充和非编码节点的拒绝。Debian 实板测试镜像已打包，使用 QEMU virt 内核直启验证了用户态启动、KVM 健康接口、USB gadget 和模拟 STC 关机。软件编码路径此前已在 QEMU Cortex-A7 核对 JPEG 尺寸和颜色。

实板先在 `/sys/class/video4linux/video*/name` 找到 `cedrus-enc`，确认该节点的输出队列列出 NV12，采集队列列出 JPEG。用低分辨率测试帧核对 JPEG 尺寸、颜色和 VE 完成中断，再走 HDMI → CSI → `kvmd` → KVM 网页。验证 720p60 和 1080p30 的稳定帧率、CPU 占用、无信号重连和质量切换，用 `KVMD_MJPEG_DEVICE=off` 对照软件编码。QEMU 无 T113 VE 模型，硬件 JPEG、IOMMU DMA 和实际吞吐待实板验证。

## G2D 2D 加速

T113 的 G2D（`0x05410000`，GIC SPI 89，IOMMU master 3）能做填充、拷贝、混合、缩放、格式转换和 90°/180°/270° 旋转。驱动取自 sunxi-mainline 的 6.18.39 快照 `78e6518e7`，只保留 T113 实际编译的 `g2d_rcq` 后端，其他 SoC 的 `g2d_driver.c`、`g2d_bsp_*.c` 没带。来源树里这套驱动已在 T113 实板上验证过 NV12 1080p→720p 缩放、90° 旋转后整屏扫描输出，以及 Cedrus 解码缓冲经 DMA-BUF 输入。依赖补丁 0009 的 D1/T113 IOMMU。 [本项目移植补丁](../software/os/linux/patches/0015-sunxi-t113-g2d.patch) · [来源树](https://github.com/sunxi-mainline/t113-linux-6.18.39/tree/78e6518e7)

相对来源的改动：

- 核心驱动在 probe 里注册 V4L2 前端，前端又调用核心的 `sunxi_g2d_acquire()` 等函数，两边互相引用。所以 `VIDEO_SUNXI_G2D` 改成 bool，要求 `SUNXI_G2D=y`；不开前端时头文件给空实现，核心可单独编成模块。
- 前端的 `rotate_find_format`、`rotate_enum_fmt` 与 sunxi_defconfig 内建的 sun8i-rotate 重名，链接报重复定义，改名为 `sunxi_g2d_*`。来源树的配置没开 sun8i-rotate，所以没暴露。
- 关时钟由 `clk_disable()` 改为 `clk_disable_unprepare()`，与打开时的 `clk_prepare_enable()` 配对。
- 只在本文件用的函数改成 `static`（6.18 默认开 `-Wmissing-prototypes`，原先 11 条警告；全局 `g2d_open` 还会和 exynos 驱动撞名），去掉没人用的 `g2d_open`/`g2d_release` 导出；加 `MODULE_IMPORT_NS("DMA_BUF")`，否则编成模块时 modpost 报错。
- LBC 旋转里判断 V 翻转用了 `0xf00` 掩码，永远不成立，改为 `0xf000`（LBC 本身仍禁用）。
- fd 方式导入 dma-buf（旧接口的混合、旋转用）改用 6.18 要求的 `_unlocked` 映射调用，映射后不是一段连续 DMA 地址的缓冲区直接拒绝，并把最大段长调到 4 GiB，让 IOMMU 把 system heap 的零散页映成一段。规则与 disp2 相同，见[用户态 DMA 缓冲区](#用户态-dma-缓冲区)。2026-12-13 补进 0015，重新构建通过。
- 新增 `media/allwinner,sunxi-g2d.yaml` 绑定，compatible 沿用来源的 `allwinner,sunxi-g2d`。

用户接口是 V4L2 mem2mem 设备 `sunxi-g2d`（`/sys/class/video4linux/video*/name`）：OUTPUT 队列输入 NV12，CAPTURE 队列输出 NV12，宽高 8–4096，`V4L2_CID_ROTATE` 选 0/90/180/270，旋转 0° 且两边尺寸不同时走缩放。HFLIP/VFLIP 控件能设但驱动不用。多层合成、RGB 填充和混合只在厂商 `/dev/g2d` ioctl 里有，由 `SUNXI_G2D_LEGACY_API` 控制，[配置片段](../software/os/linux/configs/kvmpanel-g2d.fragment)里关着：它的 `mmap` 按用户给的页号直接映射物理内存，任何能打开设备的进程都能读写全部内存。Dashboard 将来要用 G2D 画 RGB 时，再决定是打开它还是给前端补格式。LBC 压缩旋转没有可验证的输入，驱动直接返回 `EOPNOTSUPP`。同样关掉的还有 hwspinlock（来源用它和 C906 争用 G2D，本板 C906 和 HiFi4 都不用 G2D）和 sync fence。

2026-12-13 验证：0001–0015 在干净的 6.18.64 上依次应用，结果与构建树一致；带全部板级片段和 G2D 片段的 ARM `zImage` 构建 0 警告，G2D 改成模块（不带 V4L2 前端）也能链接。G2D 目录 `W=1` 剩 6 条警告，都在厂商代码：5 处变量设置未用，以及旧接口关闭时 `g2d_fops` 未用。模块方式带 `DMA_BUF` 命名空间。组合 DTB 中 G2D 节点为 okay，`dt-validate` 只有 4 条既有告警（根 compatible、PHY、msgbox、STC 断电属性），绑定示例通过。checkpatch 只报缺 Signed-off-by，其余是厂商代码风格。QEMU 没有 G2D 模型，探测、中断和 IOMMU 访问待实板。

实板先看 `dmesg | grep -i g2d` 有没有 `registered as /dev/videoN`，确认 `/sys/class/video4linux/videoN/name` 是 `sunxi-g2d`。用 NV12 测试帧（例如 PC 上 `ffmpeg -f lavfi -i testsrc=size=1920x1080 -frames 1 -pix_fmt nv12 -f rawvideo in.nv12`）先测缩放：

```bash
v4l2-ctl -d /dev/videoN \
    --set-fmt-video-out=width=1920,height=1080,pixelformat=NV12 \
    --set-fmt-video=width=1280,height=720,pixelformat=NV12 \
    --stream-out-mmap --stream-mmap --stream-from=in.nv12 \
    --stream-to=out.nv12 --stream-count=1
```

拿回 PC 用 `ffplay -f rawvideo -pixel_format nv12 -video_size 1280x720 out.nv12` 看画面，再加 `--set-ctrl=rotate=90`（采集格式会变成 1080×1920）测旋转。同时看 `/proc/interrupts` 里 G2D 中断计数增加，`dmesg` 没有 IOMMU fault 或 `G2D irq pending flag timeout`。

## 触摸、SD 和 GPIO

I²C2 的 PD20/PD21 分别通过 U3.W18/V18 接 SCL/SDA。总线经 R3/R4 上拉到 Q2 切换后的 `VCC_PD_1V8`。软件已关闭 BH1750 驱动并移除 0x23 节点。S3508 卖家参考地址为 0x20，采用 RMI4 I²C/F12。按 2026-12-09 网表，MIPI1.6 TOUCH_IT 接 PD18，MIPI1.36 TOUCH_RST 接 PD15。触摸节点已写入 `interrupts-extended = <&pio 3 18 IRQ_TYPE_LEVEL_LOW>`（RMI4 ATTN 低有效，也是驱动缺省），节点仍禁用。板上 TOUCH_IT、TOUCH_RST、DISP_TE、DISP_RST 都没有外部上下拉，触摸节点的 pinctrl 用两组内部上拉（PD 组 80–120 kΩ，[数据手册 V1.4 表 5-4](../hardware/reference/datasheets/T113-i_Datasheet_V1.4.pdf) 的 RPU）：`touch-irq-pin` 把 PD18 复用为 `irq`，ATTN 若为开漏也能保持高电平；`touch-rst-pin` 把 PD15 设为输入，靠上拉释放 TOUCH_RST，因为 6.18 的 `rmi_i2c` 不处理 `reset-gpios`。sunxi pinmux 是 strict 模式，PD15 被该组占用时任何驱动都不能再把它申请为 GPIO，以后要由驱动控制触摸复位，先去掉 `touch-rst-pin` 再写 `reset-gpios`。面板侧若有比 100 kΩ 更强的下拉，上拉拉不起来，实板量 TOUCH_RST 电平确认。TD4322 是触摸显示一体芯片，触摸要等面板上电初始化后才能访问，所以随 panel@0 一起启用。待实板核对 S3508 型号、IRQ 电平、触点方向。

中断分配（2026-12-09 组合 DTB 核对）：GPIO 中断只有 PC7（RTL8211F，低电平）、PE17（LT8619C，低电平），启用面板和触摸后再加 PD14（TE，边沿）和 PD18（触摸，低电平），四脚分属三个 PIO 组，各脚的 EINT 触发方式独立配置。PD 组的所有 EINT 共用一路 GIC（SPI 73，手册 IRQ 105 GPIOD_NS）和一套去抖时钟设置（未设 `input-debounce`，沿用复位值 32 kHz LOSC），由 sunxi pinctrl 在软件里分发，不冲突。PD14、PD15、PD18、PD19 不在任何 pinmux 组里（DSI 用 PD0–PD9，I²C2 用 PD20/PD21），PD18 的 PWM2、DMIC 复用也未启用。其余外设的 GIC 号与 T113 手册中断表一致且互不重复，只有 DSI 与 D-PHY 同为 SPI 92，来自上游 dtsi，D-PHY 驱动不申请该中断。

CARD1 的数据、时钟和命令接 PF0–PF5，CD 接 PF6。组合 DTB 启用 `mmc0`，用轮询检测插拔，待确认 CD 极性后可改用 PF6。卡电源 `vmmc` 固定为 `3V3_MAIN`，U3.F4（VCC-PF）接 `1V8`。板级 pinctrl 的 `pf-vqmmc` 选择 PF 信号电压，由 MMC 栈在卡时钟停止后请求。

SDC0 的 CLK 和 CMD/DAT 引脚从 SD 启动的 SPL 起统一为 Level 2，U-Boot 和 Linux 的设备树均写 `drive-strength = <30>`，全志 GPIO 模型下典型 60 Ω。2026-12-07 按 [PCB2 的 7628 仿真](../hardware/si-pcb2.md) 从 Level 3 降档，Level 3 在标称和 +20% 阻抗角过冲 0.31–0.41 V。RGMII 的 PG 引脚组维持 `<40>`（Level 3，典型 45 Ω），TX 侧由 33R 串联电阻压过冲，仿真中 L2 档的 TXC 在 −20% 角余量不足。实板复测 SD High Speed 冷启动和 UHS，以及 RGMII 千兆链路和收发。 [全志用户手册图 9-69](https://whycan.com/files/202304/T113-I/T113-i_User_Manual_V1.5.pdf#page=1091) · [SD 节点](../software/os/linux/dts/kvmpanel-peripherals.dtsi) · [RGMII 节点](../software/os/linux/dts/sun8i-t113i-kvmpanel.dts)

卡从 3.3 V 初始化。只有卡接受 1.8 V 协商且完成 CMD11 时才切低，并用 PIO 0x0348 校验 PF 电压状态。切换超时会尝试恢复旧档并返回失败。卡的 VDD 直连 3.3 V，切换中断后若卡需要完整掉电复位，需拔插卡。SDR104 尝试最高 150 MHz，扫描 64 个采样延迟档位并重验最长通过窗口的中点。调谐失败时以最高 100 MHz、50 MHz 继续试同一 UHS 模式。普通卡继续按其支持的默认速度或 High Speed 运行。

下面保留实现前的 PF 电路查证。实板先读 `/sys/kernel/debug/mmc0/ios`，同时测 CMD/DAT 电平和 SD_CLK。FEL 和 initramfs 启动可用于独立验证 SD。

Linux 6.18.64 的 `zImage`、模块和组合 DTB 已构建，已检查 SD 与 SGM3851A 的设备树绑定及内核符号。PF 电压、SD 调谐窗口及 PMIC 波形待实板测量。

PF 组 IO 电源在片内可切换。T113-S3 用户手册 V1.5 第 9.7.5.67 节有 `PIO_POW_VOL_SEL_CTL`（PIO 基址 0x0200_0000 + 0x0350），bit0 为 VCC-PF Power Voltage Select，0 为 1.8 V，1 为 3.3 V，复位默认 1。第 9.7.5.64 节 0x0340 的 PF_PWR_MOD_SEL（bit5）和 0x0348 的 PF_PWR_VAL 都注明“PF 口电源源选 VCC_IO 时该位无效”，但 PC/PD/PE/PG 各位有同一句话，是通用注释，不能单独说明 PF 有片内电源切换。手册没有画内部电路，也没写 1.8 V 来自哪里。“3.3 V 档接片内 VCC-IO、1.8 V 档用 VCC-PF 球”是推断，依据是 0x0350 只针对 VCC-PF、默认 3.3 V、硬件指南写 T113-S3 的 VCC-PF 片内接 VCC-IO，以及 Tina `sun8iw20p1.dtsi` 的 `vcc-pf-supply = 1.8 V`、`vcc-pfo-supply = 3.3 V`（`pfo` 含义无文档）。公开参考板（T113-i EVB、NezhaSTU 核心板）都把 VCC-PF 接 3.3 V，没有接 1.8 V 的先例。T113-S3 无 VCC-PF 球，PF 只能走 VCC-IO；T113-i 的 EVB 把 VCC-PF 也接 3.3 V，只用 3.3 V 档。[T113-S3 用户手册](../hardware/reference/datasheets/T113-S3_User_Manual_V1.5.pdf)

手册里与 PF 供电相关的其他内容：
- 电源域：硬件指南 1.16 节写有独立电源脚的 GPIO 组用该脚供电，没有的（PB）用 VCC-IO。T113-i datasheet 表 4-2 写 PF0–PF6（球 C2、C1、D2、D1、E3、E2、D3）的 IO buffer 电源都是 VCC-PF（球 F4）。表 5-3 写 VCC-PF 可用 1.8 V（1.62–1.98）或 3.3 V（2.97–3.63），表 5-4 写最大 50 mA。上电时序图把 VCC-PF 和 VCC-IO、PD/PE/PG 放在同一组，只要求 VCC-IO 比 VDD-SYS/VDD-CPU 早至少 2 ms。T113-S3 用户手册表 9-20 写 PF 只有 3.3 V，因为 S3 封装里 PF 接 VCC-IO。
- 引脚结构：用户手册图 9-67/9-68/9-69 是所有 GPIO 共用的结构图。输入是带 En_in 的施密特缓冲；输出是 4 路并联推挽，每路典型 180 Ω，驱动等级 0–3 对应 180/90/60/45 Ω；上拉 Rpu 经开关接本组的“VCC”，下拉 Rpd 经开关接 GND。图里的 VCC 指本组 IO 电源，没有画 VCC-PF 与 VCC-IO 之间的切换开关。datasheet 写每个 GPIO 最大驱动 6 mA，DC 参数 VIH 为 0.7 × 电源、VIL 为 0.3 × 电源、VOH 为电源 − 0.3 V。
- SDIO 电平：datasheet 表 5-5/5-6 给出 3.3 V 档 VCCQ 为 2.7–3.6 V，1.8 V 档 VCCQ 为 1.7–1.95 V，两档卡 VDD 都是 2.7–3.6 V。

若 0x0350 按上面推断工作，现版上电默认 3.3 V 档，BootROM 与普通 SD 初始化按 3.3 V 信号工作，SMHC0 最高 HS 50 MHz。UHS（SDR50/SDR104，手册写 SDR 150 MHz@1.8 V）需按 SD 3.0 流程切换：ACMD41 带 S18R，卡回 S18A 后发 CMD11（SMHC 命令寄存器 VOL_SW 位），停卡时钟，把 0x0350 bit0 清 0、0x0340 bit5 置 1，等至少 5 ms 再恢复时钟。主线 6.18 的 sunxi pinctrl 只按 `vcc-pf-supply` 写 0x0340/0x0344，sunxi-mmc 不写 0x0350，要用 UHS 需自写一个把 0x0350 当作 vqmmc 的 1.8/3.3 V 稳压器驱动。新版 CARD1 的 VDD 已接 3.3 V。芯片没有 PF 电源切换后的输出引脚（datasheet 电源脚只有 LDOA/LDOB 等是输出），外部上拉接哪个轨都有一档不对：接 3.3 V 在 1.8 V 档倒灌，接 1.8 V 在 3.3 V 档给出的高电平低于卡的 VIH。片内上拉随 PF 域切换：PF3（CMD）和 PF6 为 15 kΩ（12–18），其余 PF 为 100 kΩ（80–120），见 datasheet 表 5-4。SD 规范要求 CMD/DAT 上拉 10–100 kΩ，只用于空闲防浮空，数据传输时两端推挽驱动，速度由走线、串阻和 ESD 电容决定，与上拉无关。T113-i EVB 的 TF 卡 CMD 上拉 RC2、CD 上拉 RC3 都标 NC，DAT 线没有外部上拉，CLK 串 0 Ω、ESD 用 ESD9B5VL。硬件指南要求 CLK 串 33 Ω 靠 SoC，CMD 上 ESD 寄生电容不超过 10 pF。片内切换的实际电平需实板测 PF 脚高电平确认。核对 PF 信号电压和 CD 极性后再启用节点。

参考板都只跑 3.3 V 的 SD。T113-i EVB 有 TF 卡，VCC-PF 接 3.3 V。百问网 NezhaSTU 核心板把 VCC-PF 接 3.3 V，板载 SD NAND（MKDV2GCL-AB）挂在 PC 口的 SDC2，SDC0 引到邮票孔；DevKit 底板的 TF 卡 CMD/DAT 外部上拉 47 kΩ、CD 10 kΩ 到 VCC_3V3，CLK 串 33 Ω，只能用 3.3 V。邮票孔另有 1V8_OUT 脚。Tina 的 T113-i board.dts 中 SDC0 写 `max-frequency = <150000000>`、`cap-sd-highspeed`，三种 `sd-uhs-*` 全注释，实际停在 HS 50 MHz；DevKit 出厂 sys_config 的 card0 为 `card_high_speed = 1`。百问网 Tina 文档的 MMC 开发指南（适用列表为 A133、H616、V853、R853、F133）只列出 `sd-uhs-sdr50/ddr50/sdr104`、`vqmmc18sw/33sw-supply`（“按实际 PMU 供电方案修改”）和 `sunxi-dis-signal-vol-sw`（“关闭电压切换”），没有切换时序、无 PMU 方案或 VCC-PF 的说明。T113 的 SD UHS 没有可抄的公开参考设计。飞凌 OK113i-S（FET113i-S 核心板，T113-i）的产品页和规格书都写“SDC0 仅支持3.3V IO 电平，默认配置为SD 卡，SDC1 仅支持3.3V IO 电平”，没写 VCC-PF 和 SD 速率，代码资料需登录。[飞凌 OK113i-S](https://www.forlinx.com/product/t113-169.html) · [FET113i-S 规格书](https://www.forlinx.com/activity/FET113i-S_Product_spec.pdf)

Tina 的 PF 电压切换做在 pinctrl 里，MMC 驱动只切 pinctrl 状态：
- 板级 DTS（overlay `evb1_auto/linux-5.4/board.dts`，DevKit 出厂 sys_config 与之相同）给 SDC0 定义两组 PF0–PF5 引脚状态：`default` 的 `power-source = <3300>`，`mmc_1v8` 的 `power-source = <1800>`。SoC dtsi 的 `pinctrl-names` 为 `"default","mmc_1v8","sleep","uart_jtag"`。
- 厂商 sunxi-mmc 的 `sunxi_mmc_signal_voltage_switch()`：有 `sunxi-dis-signal-vol-sw` 就直接返回；内核开了 CONFIG_REGULATOR 时 `sunxi-signal-vol-sw-without-pmu` 被忽略、视为真。切 1.8 V 时先对 vqmmc 设 1.8 V（没有就跳过），再选 `mmc_1v8` 状态；切 3.3 V 时选 `default`。CMD11 由命令寄存器 VOL_SW 位发出。
- 厂商 pinctrl 只允许 PF 组用 `power-source`。5.4 版写 0x0350（3300 写 1、1800 写 0），并按对应稳压器设 0x0340 耐压档：1800 用 `vcc-pf-supply`，3300 用 `vcc-pfo-supply`（日志称 “bank PF optional regulator”），两个稳压器在 PF 引脚申请时都会被使能。5.15 BSP 的 `sunxi_power_switch_pf()` 升压时先把 0x0340 设 3.3 V 档、0x0344 PF 位写 1（代码注释为 “Disable self-adaption”）、0x0350 写 1，再轮询 0x0348 PF 位变 0；降压顺序相反。轮询失败直接 `panic("PF voltage switching failed")`。
- Tina SoC dtsi 中 `vcc-pf` 为 1.8 V、`vcc-pfo` 为 3.3 V 的固定稳压器；sun8iw20 的 pinctrl 描述设 `pf_power_source_switch = true`。PF 引脚初始化时跳过耐压设置（注释 “we don't know which voltage to use now”）。
- 所有板级 DTS 的 SDC0 只开 `cap-sd-highspeed`，`sd-uhs-*` 全部注释，`max-frequency` 是 150 MHz 上限；`sunxi-dis-signal-vol-sw` 也注释掉。MMC 核心只有主机声明 UHS 能力才在 ACMD41 带 S18R，所以电压切换代码虽然开着，实际不会触发，SD 停在 HS 50 MHz。
- 代码来源：[AvaotaSBC/linux linux-5.15 的 bsp/drivers](https://github.com/AvaotaSBC/linux/tree/linux-5.15/bsp/drivers)（`mmc/sunxi-mmc.c`、`pinctrl/pinctrl-sunxi.c`、`pinctrl/pinctrl-sun8iw20.c`），[orangepi-xunlong/linux-orangepi orange-pi-5.4-sun50iw9](https://github.com/orangepi-xunlong/linux-orangepi/tree/orange-pi-5.4-sun50iw9/drivers)（同一套厂商 5.4 驱动，`pinctrl/sunxi/pinctrl-sunxi.c`、`mmc/host/sunxi-mmc.c`）。2026-11-21 查阅，未存入仓库。

由此可得的推断（均无原厂文字确认）：
- PF 域在片内确有两路电源，由 0x0350 选择。厂商驱动把它建模为 `vcc-pf`（1.8 V 档）和 `vcc-pfo`（3.3 V 档）两个同时使能的电源，并用 0x0348 的电压检测确认切换完成。T113-i 只有 VCC-PF 一个 PF 电源球，所以另一路在片内，最可能是 VCC-IO。1.8 V 档对应 VCC-PF 球这一点有 5.4 代码的映射支持，比只看手册更可信。
- 原厂期望的 UHS 接法是 VCC-PF 球接 1.8 V、VCC-IO 接 3.3 V，两路同时上电，由片内开关选择。两路同时存在是设计工况，原 1V8 接法本身可能就是这种接法，倒灌风险低于此前估计，但仍无实测。
- 三块参考板 VCC-PF 都是 3.3 V（EVB、NezhaSTU 原理图；飞凌为“仅支持 3.3V IO”的推断）。此时两档都是 3.3 V，选 `mmc_1v8` 后 PF 仍是 3.3 V：5.15 BSP 会因 0x348 检测不到低压而 panic，5.4 会在 CMD11 后继续用 3.3 V 信号，卡初始化失败。这解释了所有参考 DTS 都关掉 UHS，以及飞凌写“仅支持 3.3V IO 电平”。
- 0x0344 的写法与手册不一致：手册说该位置 1 只用于 2.5 V，驱动切换 PF 时却总写 1 并称为关闭自适应。照抄时以驱动为准，实板再确认。

决定（2026-11-21）：VCC-PF（U18.F4）保留 1V8，按上面推断的原厂 UHS 接法，为以后 SD UHS 留余地。SD 先跑 HS 50 MHz（0x0350 复位为 3.3 V 档）。片内切换的拓扑无文档，若推断有误，3.3 V 可能倒灌进共用的 1V8 轨（包括 LT8619C 的 1.8 V 电源和 CN2 的 1.8 V 供电脚），首次上电先测 1V8 轨、PF 高电平和 0x0348；有问题时把 U18.F4 手工改接 3V3_MAIN。

补丁 0006 将 PF 片内选择器接为 MMC 的 `vqmmc`。DT 含 `pf-vqmmc` 时，pinctrl 跳过普通 PF 耐压设定，由这个调压器按 Allwinner BSP 顺序保护 pad 并更新 0x0350。通用 MMC 栈负责 CMD11 前后检查 DAT0 和控制卡时钟。[Tina MMC 开发指南](https://tina.100ask.net/SdkModule/Linux_MMC_DevelopmentGuide-02/)

按 2026-12-07 网表，主板电源键 PE3、复位键 PE13 和电源灯输入 PE12 都为高有效，分别对应主 PIO gpiochip 的 line offset 131、141、140。旧版电源键和复位键为 PE13、PE3，两者对调。HDD 灯在 H3/H4 间直通。Key 板实体键经 H2 走 KEY_ADC。本版删除了 SAFEBOOT（PB2）和 BCLK±（PB7、PB4）光继电器，软件不使用这三个引脚。内核已启用 GPIO 字符设备及 libgpiod 1.x 所需的 v1 ABI。

THS 位于 0x02009400，GIC SPI 58，校准读取 SID 偏移 0x14 的 8 字节。以 thermal_zone 暴露 SoC 温度，100 °C 临界阈值取自公开的 T113 DTS 提案。系统 WDT @0x020500a0 用于当前 ARMv7 FEL/U-Boot 组合；改用持有看门狗的固件时应保留 reserved。启动后检查校准、温度变化及 watchdog 身份；超时复位须单独安排实板验证。[THS 节点与校准来源](https://lists.openwall.net/linux-kernel/2026/01/13/2046)

### WS2812

PG13 的 Function 6 将 LEDC 输出到 LED1，后续依次为 LED2、LED4、LED5。组合 DTB 启用上游 `leds-sun50i-a100`，采用 D1/T113 的 GIC SPI 20 和 24 MHz DCXO。四颗 LED 由控制器 FIFO 一次装入，线上以 GRB、最高位优先发送。按驱动的整数换算及寄存器的 `N+1` 周期编码，0 位约为 333 ns 高及 958 ns 低，1 位约为 667 ns 高及 667 ns 低，帧后拉低约 315 µs。 [上游驱动](https://github.com/torvalds/linux/blob/v6.18/drivers/leds/leds-sun50i-a100.c) · [T113-S3 手册 §9.11.6](https://dl.linux-sunxi.org/T113-S3/T113-S3_User_manual_v1.1_20210830.pdf) · [WS2812B-2020-V6 手册](https://www.tme.com/Document/f57342b0dc3e7d573aa1f8b6b5942fcf/WS2812B-2020-V6_V1.2_EN.pdf)

Linux 为每颗灯提供 `/sys/class/leds/rgb:indicator-{1,2,3,4}`。`multi_index` 为 `red green blue`，`multi_intensity` 写三个 0–255 的通道值，`brightness` 写整颗灯的亮度。下面以低亮度检查第一颗灯，随后关闭。

```sh
led=/sys/class/leds/rgb:indicator-1
cat "$led/multi_index"
echo '255 0 0' > "$led/multi_intensity"
echo 16 > "$led/brightness"
echo 0 > "$led/brightness"
```

ARM zImage 已构建并链接 LEDC 驱动，组合 DTB 通过 LEDC 绑定检查。实板待检查 PG13 的实际波形、四颗灯的顺序和三色输出。

## 参考

- https://github.com/gregkh/linux/tree/v6.18.64
- https://github.com/DongshanPI/T113i_DevKitF_Tina5SDK
- https://github.com/rockchip-linux/kernel/blob/develop-6.1/drivers/media/i2c/lt8619c.c
- https://forum.armbian.com/topic/26551-video-encoder-using-mainline-kernel/
