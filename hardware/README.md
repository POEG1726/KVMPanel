# 硬件

- `eda/`：存放原生工程。
- `exports/`：存放原理图、网表和 BOM。
- `reference/`：芯片手册和外部参考资料。
- `enclosure/`：3D 打印外壳的建模和构建脚本，见 [外壳说明](enclosure/README.md)。
- [PCB2 改 7628 板材的信号仿真](si-pcb2.md)：3313 与 7628 及 ±20% 阻抗公差对比，以及要改的串联电阻和驱动档位。
- [PCB2 MIPI DSI 信号仿真](si-mipi-pcb2.md)：按当前走线和 843.84 Mbit/s，四个 lane 加时钟的眼图、对时钟的建立/保持余量、LP 模式，以及 D3 偏长等整改方向。
- [PCB2 三颗 PMIC 的热回路仿真](pmic-return-pcb2.md)：用 FastHenry 提取 U5、U10、U1 每路热回路电感和底层、In2 电流分布，以及几次改板的效果和结论。
- [PCB2 在 5 V 输入下的电–热仿真](thermal-pcb2.md)：典型和满载工况下主要支路的电流密度、铜损、源到负载压降和全板温升，放在 GPU 出风里的实际温度，以及整改方向。

[TD4322.zip](reference/display/TD4322.zip) 是卖家提供的拆机屏参考包，含面板及 S3508 触摸驱动示例、SGM3851A 手册和连接器针脚图。实际面板型号待确认。

## 2026-12-09 PCB2 版本

| 板卡 | 原理图 | 嘉立创 EDA 网表 |
| --- | --- | --- |
| Core 主板（Schematic2 / PCB2） | [PDF](exports/2026-12-09/Core_Schematic_2026-12-09.pdf) | [ENET](exports/2026-12-09/Netlist_Core_2026-12-09.enet) |
| Key 按键板（Schematic3 / PCB3） | [PDF](exports/2026-12-09/Key_Schematic_2026-12-09.pdf) | 本次未导出 |

2026-12-09 从嘉立创 EDA 工程 `KVMPanel` 导出（文件原名 `SCH_Schematic2/3_2026-12-09.pdf`、`Netlist_Schematic2_2026-12-09.enet`）。下表按这版网表整理，位号与 2026-12-07 版相同，与 2026-11-24 版不同。Key 原理图文字与 2026-12-07 版逐字相同，需要网表时可取 `git show f82cd06:hardware/exports/2026-12-07/Netlist_Key_2026-12-07.enet`。旧版导出已从工作区删除，按需从 Git 历史取回。历史 [T113 引脚分配表](T113_signal_allocation.csv) 记录早期分配和按键理论值，现行接线以本节为准。

| 接口 | 图纸和网表中的接线 |
| --- | --- |
| 调试串口 | U3 的 UART0 PB8/TX、PB9/RX 分别接 U4（CH343P）的 RXD、TXD，U4 的 VBUS 接 `AUX_5V`。调试口是 USB2。 |
| FEL | BOOT1 键将 U3.A18（FEL）拉到 GND，RST1 键接 U3.M2。USB3（`Download / COMM`）的 D+/D− 直连 SoC USB0，同时接到前面板 USB 插针 JAF1。 |
| DDR | U2 是单颗 `K4B4G1646D-BCK0`，有 16 根 DQ。U2.L2（CS#）固定接地，U3.R12（SCS0）悬空。CK 差分终端 R9 为 100 Ω，两颗 ZQ 电阻 R6、R8 为 240 Ω。U2 与 SoC VCC-DRAM 同接 `1V5`。 |
| 存储 | microSD CARD1 的 DAT0–3 接 PF1、PF0、PF4、PF5，CLK/CMD/CD 接 PF2/PF3/PF6。卡座 VDD 接 `3V3_MAIN`，VCC-PF 接 `1V8`。 |
| USB 供电 | USB3 和 JAF1.1 接 `MB_5V`，USB2 接 `AUX_5V`。TPS2116 U7 从两路输入选择板上 `5V`，USB-A USB1 用该输出供电。 |
| MIPI DSI 与触摸 | MIPI1（WP7B-P040VA1-R8000，反向座）接 PD0–PD9 的四组数据对和一组时钟对。DISP_RST/TE/ERR 分别经 MIPI1.13/15/14 接 PD19/PD14/PD16，TOUCH_RST/IT 分别经 MIPI1.36/6 接 PD15/PD18。VCC-PD 和触摸 I²C 上拉（R3、R4）接 Q2 切换后的 `VCC_PD_1V8`。PD12 接 SGM3851A U1 的 CTRL，PD13 接 EN_VO3，分别经 R1、R2 接到 MIPI1 的 ELON2、VDDP_EN。 |
| HDMI 采集 | LT8619C U11 的 D8–D15 接 PE4–PE11，控制 I²C 接 PE14/PE15。RESET_N 接 PC3 并经 R86 下拉，GPIO15 接 PE17。CSI 的 11 根线在 U11 侧串联电阻：数据线、HSYNC、VSYNC 用 33R（R69、R72、R73、R75、R77、R78、R80、R83、R84、R85），PCLK 用 15R（R68）。 |
| 网络和 USB Host | RTL8211F U8 接 RGMII，PG14/PG15 分别为 MDC/MDIO，X3 提供本地 25 MHz 参考时钟。TX 串联电阻 R11–R16、RX 串联电阻 R40–R45 均为 33R。PHY_RESET_N 接 PC1 并有 RC，PHY_INT_N 接 PC7。SoC USB1 接 USB-A USB1。 |
| 主板控制 | GAQY212GSX 光继电器 U13、U14 分别由 PE3 电源键、PE13 复位键经 R82、R76 驱动，均为高有效。电源灯输入 PE12 由 U12 输出拉高，R81 下拉。HDD 灯线路在 H3/H4 直通。本版删除了 SAFEBOOT 和 BCLK± 光继电器，PB2、PB4、PB7 只保留网络标签，不接器件。 |
| 实体键和 STC | Key 板 H1 经 Core H2 连接。KEY_ADC 直连 STC U9 的 P3.2，经 Q3 接 T113-i 的 GPADC0。PB0/PB1 通过 D5/D6 连接 STC UART。PG11 输出 UPDATE_HOLD，经 D2、D3 和 Q1 接入保持电路。Key 板保留 BCLK+、BCLK−、FUNC 三个分压键（2.2 kΩ 上拉，33 kΩ、15 kΩ、6.8 kΩ 加权）和直连主板的 PWR、RST1，删除了 OC_SAFE 键。 |
| 数字麦克风 | PB12 为 DMIC_CLK，PB11 为 DMIC_D0，PB10 为 DMIC_D1，经 Core H2 和 Key H1 跨板连接。Key 板 4 颗 ICS-41351：DATA0 上 U3（SELECT 接 GND）和 U2（接 3.3 V），DATA1 上 U13（接 GND）和 U1（接 3.3 V）。Core U6 也接在 DATA1 且 SELECT 接 3.3 V，与 Key U1 占同一时隙，按不贴处理，需要参考麦克风时再启用。 |

和 2026-12-07 版相比，Core 只改了两处：MIPI1 由 WP7B-S040VA1-R8000 换成反向的 WP7B-P040VA1-R8000，1–40 针脚整体镜像（原 n 号脚的信号移到 41−n 号）；T113-i 的 PD14/PD15/PD18/PD19 由 DISP_RST/TOUCH_IT/DISP_TE/TOUCH_RST 改为 DISP_TE/TOUCH_RST/TOUCH_IT/DISP_RST。另有 USB1 换料号（10.0 QHHTZB6.3），接线不变。

2026-12-07 版和 2026-11-24 版相比，T113-i 引脚只有三处变化：PE3 与 PE13 的电源键、复位键对调，PB11 新增 DMIC_D0。其余变化为 CH343K 换 CH343P、32.768 kHz 晶体换 X1（Q13FC13500004）、删除蜂鸣器插座、前面板 USB 插针改为 2×2 的 JAF1，以及上面列出的串联电阻和按键。

## 2026-11-24 首个正式硬件版本

这一版有 Core 主板和 Aux 按键板两份原理图和网表，已由 PCB2 版取代，文件已从工作区删除（Git 历史中 `hardware/exports/2026-11-24/`）。接线表不再维护，主要差别见上节末段。
