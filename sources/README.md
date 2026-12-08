# 已下载源码

2026-11-20 下载，都是完整源码快照，只有浅历史。

| 名称 | 版本/参考分支 | 来源 |
|---|---|---|
| Linux | 6.18.64 | https://github.com/gregkh/linux |
| U-Boot | 2026.10 | https://github.com/u-boot/u-boot |
| Buildroot | 2025.02.20 LTS | https://github.com/buildroot/buildroot |
| Tina 框架 | master，当日快照 | https://github.com/100askTeam/Tina5-LinuxSDK |
| T113-i overlay | 当日快照 | https://github.com/DongshanPI/T113i_DevKitF_Tina5SDK |

D 盘本地镜像在 `repos/<名称>.git`；Ubuntu WSL 中对应的源码目录在 `~/work/KVMPanel/upstream/<名称>`，名称分别为 `linux`、`u-boot`、`buildroot`、`tina-framework`、`tina-t113i-overlay`。

`donors/` 保存参考代码和厂商资料。`donors/tina-t113i-devkit-default/` 中是从百问网 T113i DevKit 默认固件提取的 Boot0、FES1、U-Boot 和配置文件，提取来源见该目录的 `source-url.txt`。

Tina 框架和 overlay 不是完整 SDK，尚缺配套 kernel、brandy/DDR、platform、prebuilt 等包。后续需要时再补，不影响先研究 6.18。

辅助核参考保存在 WSL 的 `~/work/KVMPanel/upstream/`。`t113-amp-reference` 对应 MiniEVM 6.18 内核，`t113-amp-demos` 对应同一开发板的回环示例，`t113-c906` 对应 C906 启动与 FreeRTOS 示例。交叉工具链放在同级的 `riscv64-elf-cross` 和 `xtensa-hifi4-cross`。 [MiniEVM 6.18 移植](https://github.com/nickfox-taterli/t113-linux/tree/4e1c29c35) · [MiniEVM 回环示例](https://github.com/nickfox-taterli/t113-utils) · [C906 启动与 FreeRTOS 示例](https://github.com/nickfox-taterli/t113-c906)

`donors/tina5-sdk-100ask/` 保存百问网 100ASK_T113s3-PRO Tina5 SDK 分卷压缩包（2026-12-07 由用户提供，MD5 见同目录 `md5.txt`），解压在 WSL 的 `~/work/KVMPanel/upstream/tina5-sdk/100ASK_T113s3-PRO_TinaSDK5`（约 17 GB）。这是 Linux 侧 SDK（linux-5.4、brandy、buildroot、openwrt、prebuilt 工具链），不含 HiFi4 的 RTOS 工程、Xtensa 核心配置包、XCC 和许可证；DSP 相关只有 remoteproc 驱动 `bsp/drivers/remoteproc/sunxi_rproc_hifi4_boot.c` 和预编译固件 `device/config/chips/t113/bin/amp_dsp0.bin`（已剥离符号的 FreeRTOS ELF）。

HiFi4 资料（2026-12-07 下载）：

| 名称 | 版本 | 来源 | 位置 |
|---|---|---|---|
| T113 HiFi4 FreeRTOS 工程 | 38fa249 | https://github.com/pdscomp/oc-freertos-dsp-xt | `donors/xtensa-dsp/` 压缩包，解压在 WSL `oc-freertos-dsp-xt` |
| 核心配置包 aw_axi_cfg0 | RI-2020.4，LX7.1.4 | 同上仓库 LFS 文件 `freertos/XtDevTools/downloads/aw_axi_cfg0_linux.tgz` | `donors/xtensa-dsp/`，解压在 WSL `xtensa-config/` |
| NatureDSP HiFi4 | 8ec7552 | https://github.com/foss-xtensa/ndsplib-hifi4 | WSL `ndsplib-hifi4` |
| NNLib HiFi4 | fade051 | https://github.com/foss-xtensa/nnlib-hifi4 | WSL `nnlib-hifi4` |
| GTCRN | 502ebfa（MIT） | https://github.com/Xiaobin-Rong/gtcrn | WSL `gtcrn`；`checkpoints/model_trained_on_dns3.tar` 的权重导出在 `software/firmware/gtcrn/gtcrn_dns3.c` |
| sunxi-mainline HiFi4 | 2c65654 | https://github.com/sunxi-mainline/t113-hifi4 | WSL `t113-hifi4` |
| sunxi-mainline Linux | 6.18.39，78e6518 | https://github.com/sunxi-mainline/t113-linux-6.18.39 | WSL `t113-linux-6.18.39` |

WSL 路径都在 `~/work/KVMPanel/upstream/` 下。XtensaTools RI-2020.4（XCC、`xt-run`）2026-12-07 由用户自行安装在 WSL `~/opt/xtensa-ri-2020.4/RI-2020.4-linux/`，含 `XtensaTools` 和核心 `aw_axi_cfg0`，不提交到仓库。NatureDSP 5.10 用它构建的方法见 [麦克风阵列库](../software/firmware/micarray/README.md#hifi4xcc)。

核心配置包核对结果：单精度 FPU（`XCHAL_HAVE_FP 1`，含除法、倒数、开方），HiFi4 VFPU，无双精度；I/D cache 各 32 KB；IRAM0 `0x00400000`、DRAM0 `0x00420000`、DRAM1 `0x00440000`，各 128 KB；构建类型 Evaluation。浮点指令 `add.s`、`madd.s` 等使用 HiFi4 的 `AE_DR` 寄存器堆，不是 GCC 支持的 `FR` 寄存器堆，所以包内 GCC overlay 写的是 `XCHAL_HAVE_FP 0`，用它重编 GCC 仍是软浮点。要用硬件浮点，需要 XCC，或者用包内 binutils overlay 手写汇编内核。这些浮点指令作用在 64 位 `aed` 的两半，即 2 路单精度。数据手册（T113-i V1.4 第 2.2 节）写 HiFi4 有 64 KB I-RAM 和 64 KB D-RAM，与核心配置的 128 KB 不一致，待核实。HiFi4 最高 600 MHz（用户确认）。

上游源码不提交到主仓库；改驱动时把自己的补丁放 `software/os/`。
