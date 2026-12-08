# 麦克风阵列处理库

4 路 48 kHz 麦克风进，16 kHz 单声道出。同一份 C 代码在电脑、Cortex-A7 和 HiFi4 上编译，不依赖 libm 和动态内存，状态由调用方提供一整块内存。设计见 [阵列拾音设计](../../../docs/superpowers/specs/2026-12-07-mic-array-design.md)。

## 构建和测试

在 WSL 中运行：

```bash
make -C software/firmware/micarray test
```

输出在 `build/micarray/`。

## 原始路径

指向性关闭时，库把 Key 板麦克风取平均：`key4` 平均 4 路，`key3_ref` 只平均 ch0、ch1、ch3，不含参考麦。平均值保留 4 位小数后经 72 抽头多相 FIR 抽取到 16 kHz。FIR 是 Kaiser 窗（β = 7）sinc，截止 7 kHz，Q15 系数在初始化时计算，四舍五入后调整中心抽头，保证直流增益为 1。之后乘 +24 dB 输出增益，超过 −1 dBFS 的部分按 tanh 形压缩到满幅以内。整条原始路径是定点运算，没有硬件浮点的 GCC 固件也能实时运行。

测试 `test_raw` 核对：1 kHz 增益误差 0.2 dB 以内，20 kHz 至少压低 50 dB，满幅方波不越界，`key3_ref` 不含参考麦。

## 阵列路径

`MICARRAY_FLOAT=1` 时 STFT 路径（512 点、帧移 256、sqrt-Hann，延迟 512 个 16 kHz 样本）一直运行，指向性开关只决定输出取哪条路径：

1. 每路先用同一组 FIR 系数做浮点抽取，再分帧做 FFT（`fft.c`、`stft.c`）。
2. 朝当前方向做延迟求和波束，在波束上按 Gerkmann 方法估计每个频点的语音存在概率和噪声谱（`spp.c`）。
3. 线圈啸叫检测：2–6 kHz 内比邻近频点中位数高 10 dB、连续 10 帧位置变化不超过 2 个频点的谱峰。被人声盖住时保持原频点最多 15 帧。检测到后，它和它的二次谐波不参与方向估计、协方差更新和投票门限。
4. 方向跟踪（`doa.c`）：
   - 网格的方位是侧向角 asin(u_x)，俯仰是 asin(u_y)，因为平面阵只测得到这两个分量。
   - 频带 500–5000 Hz。用 X_a·X_bᴴ − Rn 估计人声互谱，再做 PHAT。噪声互谱超过观测值一半的频点跳过。
   - 频带 SNR ≥ 4.8 dB 的帧取当帧峰值投一票，票重是峰值相干度的平方。方位和俯仰分别计票，每次投票衰减 0.92。新方向的票数高出当前方向 1 dB 才切换，所以静音段方向保持不变，换位时也不会滑过中间角度。
5. MVDR（`mvdr.c`）：
   - 噪声协方差按 (1 − p) 加权更新，时间常数约 0.15 s。
   - 对角加载为 1e-3·tr/M。不满足 ‖w‖² ≤ 10（白噪声增益 −10 dB）时，加载依次放大到 4、16、64 倍，仍不满足才把权重往延迟求和方向混合。
   - `key3_ref` 布局下，Core 背面参考麦在 2 kHz 以下作为 MVDR 的第 4 路，导向矢量按它的实际位置算。它在低频几乎和阵列一样听得到人声，无失真约束保住这部分人声，所以它只用来抵消显卡噪声。2 kHz 以上板子遮挡人声，参考麦不参与。
   - 没有坏通道检测。U6 和 U1 只贴一颗，“麦克风配置”选 `key4` 或 `key3_ref` 必须和实际贴的件一致。某一路没有信号时，MVDR 会把权重压到这路“没有噪声”的通道上，指向性输出几乎没声音（仿真 U1 全零：−49.5 dB），原始路径不受影响。
6. 后滤波（`postfilter.c`）：
   - 在 MVDR 输出上另跑一套 SPP 噪声估计，判决引导系数 0.98，上一帧的人声估计取实际施加的增益。
   - 强度 s：Wiener 增益 G 变成 max(G^(0.5+0.7s), −30s dB)，噪声按 1 + s 倍过估计。s = 0 时完全旁路。
   - 啸叫跟踪到的频点 ±4 个频点（二次谐波 ±8）压到下限，再额外压低 12s dB。比跟踪宽度宽，因为 sqrt-Hann 窗的旁瓣会把啸叫漏到相邻频点。
   - 自适应强度：300–3400 Hz 内 Σ(|Y|² − N) 与 ΣN 各自约 2 s 平滑，比值作为全局信噪比，s = clamp((25 − SNR)/25, 0.1, 0.8)。没有先挑有人声的帧，因为嘈杂时挑出来的只剩最响的音节，信噪比会被高估约 15 dB。
   - 编译开关 `MICARRAY_GTCRN=1`（默认关）时多一种后滤波：GTCRN 网络的复数掩码（`neural.c`），由 `micarray_settings.postfilter` 在运行时选择（`MICARRAY_POSTFILTER_WIENER`，默认，或 `MICARRAY_POSTFILTER_GTCRN`）。强度 s 同样把降噪上限定在 30s dB，啸叫陷波和自适应强度仍用上面的结果，所以 Wiener 后滤波一直在运行，切回时没有残留状态。选 GTCRN 时网络缓存从复位开始。不开编译开关时选 GTCRN 无效，仍用 Wiener。`micarray_postfilter_supported()` 和 `micarray_postfilter_active()` 回报能力和当前选择。仿真场景里降噪量相同时语音 SDR 高约 8 dB，HiFi4 上多约 70–80 MHz、状态多 167 KB、权重 92 KB。`make neural` 编译开关打开并选 GTCRN 跑 `test_postfilter` 和试听文件，详见 [GTCRN 说明](../gtcrn/README.md#接入阵列库micarray_gtcrn)。
7. 逆变换叠加后，过 80 Hz 四阶 Butterworth 高通，去掉阵列压不动的风扇低频隆隆声；再乘 +24 dB 增益，经软限幅输出。

原始路径在浮点构建里延迟 512 个样本，与 STFT 路径对齐。指向性开关切换时，两条路径在 256 个样本内交叉淡化，输出没有间隙，延迟也不变。布局切换重置方向跟踪、波束上的 SPP 和 MVDR，保留分帧和后滤波，所以也没有间隙。

状态块：浮点构建约 100 KB，定点构建约 1 KB。

HiFi4 的单精度浮点指令用 `AE_DR` 寄存器堆，开源 GCC 用不上（核心配置包自带的 GCC overlay 也是 `XCHAL_HAVE_FP 0`），见 [已下载源码](../../../sources/README.md)。因此 GCC 构建的 DSP 固件只编 `MICARRAY_FLOAT=0` 的原始路径，阵列路径要用 XCC 构建，见下节。

## HiFi4（XCC）

XtensaTools RI-2020.4 由用户安装在 WSL `~/opt/xtensa-ri-2020.4/RI-2020.4-linux/`（`XtensaTools` 和核心 `aw_axi_cfg0`），`xt-clang` 编译、`xt-run` 模拟都可用。`hifi4/xcc.sh` 收齐了下面几步：

```bash
software/firmware/micarray/hifi4/xcc.sh ndsp           # NatureDSP 5.10 → ~/work/KVMPanel/build/ndsp/v510
software/firmware/micarray/hifi4/xcc.sh bench 1 100    # 周期数，1 = 用 NatureDSP
software/firmware/micarray/hifi4/xcc.sh test test_raw  # 电脑端测试放到模拟器里跑
```

- `MICARRAY_NDSP=1` 时 FFT 用 NatureDSP 的 `fft_realf_ie`/`ifft_realf_ie`（twiddle 按 W^k、W^2k、W^3k 交错，逆变换已除以 512），`ma_sqrtf` 用 VFPU 开方。默认 0，电脑端构建和结果不变。
- NatureDSP 5.x 用不带 `XT_` 前缀的浮点接口名，RI-2020.4 的头文件没有，由 `hifi4/ndsp_compat.h` 补上。编译时 `-Wimplicit-function-declaration` 必须是错误，否则缺的接口会被当成外部函数编进库。4.30 能直接编但缺 `XT_LSX2XC1`，块 FIR 三个文件要去掉，不用。
- 这颗核有 2 路浮点：`madd.s` 等作用在 64 位 `aed` 寄存器的两半，反汇编里不显示 `.sx2`。XCC 不会把我们的 C 循环自动并成 2 路，用 `restrict` 的 `-O3` 标量点积约 1 次乘加/周期。
- xt-clang 6.0 在 `-O3` 下编小测试文件时卡死过一次、崩溃过一次，脚本给每次编译加了超时，测试文件用 `-O2`。
- 模拟器自带的 `sim` 内存布局把堆放在 128 KB DRAM0，测试场景放不下；`hifi4/sim-big.xmm` 另加 256 MB 系统内存。

`xt-run` 逐周期结果（`hifi4/bench.c`，噪声加单音输入，状态放 DRAM1，代码在 IRAM，100 块中统计后 70 块，600 MHz 下的平均占用，括号里是峰值块）：

| 模式 | 纯 C | NatureDSP，优化前 | NatureDSP，优化后 |
|---|---|---|---|
| 原始（STFT 照常运行） | 56.2 MHz | 57.2 MHz | 35.8 MHz（50 MHz） |
| 指向性 s = 0 | 55.6 MHz | 56.5 MHz | 35.2 MHz（50 MHz） |
| 指向性 s = 40 | 58.0 MHz | 59.8 MHz | 36.1 MHz（51 MHz） |
| 自动 + 参考麦 | 57.3 MHz | 58.7 MHz | 37.2 MHz（50 MHz） |

“NatureDSP”指 `MICARRAY_NDSP=1`：FFT 用 NatureDSP，开方、倒数开方用 VFPU，原始路径点积用 HiFi4 的 32×16 乘加，SPP 和后滤波的 exp/log 整块走 NatureDSP 向量函数。“纯 C”是同一份源码不开这些（含下面与平台无关的改动）。“优化前”是 2026-12-07 优化前在同一台机器上测的，比更早记录的 60–63 MHz 略低。峰值块是正好做一次 STFT 帧处理的 10 ms 块。指向性关闭时 STFT 路径照样运行，以便平滑切换（用户确认保留）。

优化项（电脑端测试结果不变，原始路径逐位不变）：

- MVDR：协方差只算上三角再镜像；Cholesky 里的除法改乘倒数开方；每个频点按 3 路或 4 路用常量展开；两个频点交错求解，让两条依赖链互相填空。4 路时每频点 1228 → 920 周期（`build/` 里的单独测量）。
- 抽取：72 抽头对称 FIR 折叠，乘法减半。原始路径是整数运算，结果与直接卷积逐位相同（`test_raw` 的 `folded_fir_exact`）。浮点路径的历史按样本存放（4 个通道连续），HiFi4 上通道 0–1、2–3 各占一个两路浮点寄存器；对称的两行各做一次乘加，按偶/奇抽头和近/远行分进 8 个累加器，纯 C 版按同样分组求和。每个 16 kHz 输出约 216 → 144 周期，整体省约 2.3 MHz。NatureDSP 的 `firdecf` 用不了：它要求每次输出 8 的倍数个样本，而固件每包只出 10 个。
- exp/log：每帧 257 个频点先算好参数，再整块调用 `vec_antilognf`/`vec_lognf`。
- 复数指令：一个 `cf` 正好是一个两路浮点寄存器（实部在高半）。协方差更新写成 `r = (1 - a) r + (a x_i) conj(x_j)`，每项一条 `XT_MADDCCONJ_S`（4 路时每频点 920 → 859 周期）；`mvdr_apply` 每个槽一条复数共轭乘加。两项合计约 1 MHz。

xt-clang（RI-2020.4）的坑：只要两路浮点加减的结果再喂给两路乘加，编译器就把循环里所有两路浮点运算串成一条依赖链。软件流水线的下界变成“每次乘加延迟 × 乘加个数”，比标量还慢；改编译选项（`-ffast-math`、`-fno-trapping-math` 等）都没用。所以抽取不先把对称两行相加，而是各乘加一次。同样的原因，Cholesky 双频点求解改成复数指令后反而从 859 变成 887 周期，保留标量写法：标量浮点运算编译器能自由交错两个频点。

剩下的大头：MVDR 约 14 MHz（主要是 Cholesky 和归一化，受上面这个限制），两条抽取约 6 MHz。再往下要手写汇编，现在已远低于 600 MHz 上限，暂不做。

模拟器结果：纯 C 的 XCC 构建 `test_raw` 4/4、`test_array` 4/4 通过。`test_postfilter` 原先在模拟器上要几个小时，大部分时间花在双精度场景生成上（这颗核没有双精度硬件），现在改用重放流程：电脑端（WSL）`make vectors` 生成 raw/s0/s40/auto/ref 五组 4 秒场景的输入和电脑端输出到 `build/micarray/vectors`，再用 `hifi4/xcc.sh replay 1`（或 `0`）在模拟器上只跑处理并和电脑端结果比对。判据：raw 路径逐位相同，其余各组残差 10·log10(Σdiff²/Σout²) ≤ −40 dB。实测 `replay 1` 和 `replay 0` 各约 8.5 分钟，五组全过：raw 差 0 LSB，其余残差 −90 ～ −94 dB，单点最大差 3 ～ 7 LSB。2026-12-07 抽取两路化和 MVDR 复数乘加之后重测 `replay 1`（7.5 分钟）：raw 0 LSB，s0 −77.1 dB（最大差 81 LSB）、s40 −84.7 dB、auto −86.1 dB、ref −91.5 dB。变大是因为 HiFi4 的复数乘加是融合运算，舍入和电脑端不同，差异在协方差的递归平均里累积；s0 没有后滤波，最敏感。仍远低于 −40 dB 判据。

周期数是理想情况。数据手册写 HiFi4 只有 64 KB I-RAM 和 64 KB D-RAM，核心配置写 IRAM0、DRAM0、DRAM1 各 128 KB，待核实。固件不用 DRAM，约 100 KB 的状态放 DDR 经 32 KB 数据缓存访问，实板周期会比上表多，待实测。

### 固件

`software/firmware/t113-amp` 的 HiFi4 固件链接本库，协议见 [麦克风与 USB 音频](../../../docs/linux-6.18.md#麦克风与-usb-音频)。默认 GCC 构建是 `MICARRAY_FLOAT=0`，只有原始路径，`KVK1` 的能力位为 0。完整阵列路径用 XCC 构建（`xt-clang`、`MICARRAY_FLOAT=1`、`MICARRAY_NDSP=1`，链接 NatureDSP；先运行 `hifi4/xcc.sh ndsp`）。XCC 构建默认 `GTCRN=1`，同时带 Wiener 和 GTCRN 后滤波，`GTCRN=0` 只有 Wiener。

协议：`KVC1` + `{1, directional, denoise_auto, strength, layout, postfilter}` → `KVK1` + `{full_supported, effective_strength, flags}`。`postfilter` 是原来保留为 0 的第 9 字节，0 为 Wiener，1 为 GTCRN，改变它算作设置变化。`flags` 的 bit0 表示固件含 GTCRN，bit1 表示 GTCRN 正在使用。

```bash
cd software/firmware/t113-amp
make O=../../../build/t113-amp/gcc XTENSA_CROSS_COMPILE=... RISCV_CROSS_COMPILE=...
make XCC=1 O=../../../build/t113-amp/xcc ../../../build/t113-amp/xcc/hifi4-echo.elf
make O=../../../build/t113-amp test   # 主机测试：MICARRAY_FLOAT=0、1，以及 1 加 GTCRN
```

内存布局（`firmware.ld.S`，与板级 DT 的 `dsp_data` 一致）：

| 地址 | 内容 |
|---|---|
| `0x00400000` IRAM，64 KB | 窗口异常向量、启动代码和全部指令 |
| `0x4fc00000`，4 KB，不缓存 | resource table（Linux 会改写其中的状态字）；`0x4fc00f00` 起 6 个字是异常记录 |
| `0x6fc01000`（物理 `0x4fc01000`），到 1 MB 为止，写回缓存 | 只读常量、状态缓冲区（浮点 128 KB，定点 2 KB）、栈（XCC 32 KB，GCC 4 KB） |

- `dsp_data` 从 64 KB 扩到 1 MB（`0x4fc00000`–`0x4fcfffff`）。下面紧挨的是 `0x4fb10000` 起的 HiFi4 vring 和 buffer，FEL 镜像在 `0x42000000`、`0x43000000` 和 `0x43400000` 起的 initramfs，都不重叠。
- 缓存：启动代码先按索引作废整个数据缓存，再把 0x40000000 区（DDR）设为不缓存，用于 vring、RPMsg buffer 和 resource table；再把 0x60000000 区映射到同一段 DDR，属性 4（写回）。固件私有数据都链接在后者，ELF 按物理地址加载，Linux remoteproc 用 `p_paddr` 写入。两个视图不访问同一行，共享数据不需要刷缓存。RPMsg 包按 32 位字从不缓存区读入。
- 只读常量不放 IRAM：IRAM 一般只支持 32 位字读写，字节读、`lsi` 和 HiFi 宽读写不保证可用。
- 这颗核只有 32 个地址寄存器，call8 四层就会溢出，库的调用更深。启动代码设置 `VECBASE` 并提供标准的窗口溢出/回填处理。`_start` 用 call4 进入 `echo_run`，根帧溢出时不读调用者的栈指针。
- 其他向量（中断、NMI、内核、用户、双重异常）把 `"KVEX"`、向量偏移、EXCCAUSE、EPC1、EXCVADDR、DEPC 写到 `0x4fc00f00`，然后停住。Linux 可用 `devmem` 读，见 [麦克风与 USB 音频](../../../docs/linux-6.18.md#麦克风与-usb-音频)。
- CPENABLE、FCR、FSR 和 PREFCTL 在核心配置里没有确定的复位值（模拟器恰好把 CPENABLE 复位成 0x3）。启动代码照 xtos 写 CPENABLE = 0xff（FPU 和 HiFi4 引擎是协处理器 1）、FCR = FSR = 0（就近舍入，不开浮点异常）、PREFCTL = 0x44（预取开，非激进）。没有这一步，第一条浮点或 HiFi 指令会触发 Coprocessor1Disabled。GCC 的汇编器不认识 FCR/FSR，这两条用字节写出。
- 栈：`xt-run` 的 stackuse 客户端测得测试程序在模拟器上最深用 9600 字节（含 printf 和测试框架）。另一分支给 `spp_update`、`postfilter_update` 加块缓冲后约再多 5 KB，32 KB 留有余量。

| 构建 | .text（IRAM 64 KB 内） | 常量 | resource table | bss（含状态和栈） |
|---|---|---|---|---|
| GCC，`MICARRAY_FLOAT=0` | 7098 B | 124 B | 88 B | 6672 B |
| XCC，`MICARRAY_FLOAT=1`、NatureDSP | 35233 B | 244 B | 88 B | 164368 B |

模拟器验证：
- 一个小程序在 `xt-run --mem_model` 中按启动代码的方式设置 TLB，确认 0x6 区读到 0x4 区写入的数据，写回前不缓存视图仍是旧值，`dhwb` 后可见，`dhi` 后重新读入。
- 主机测试 `test/mic_test.c` 用 xt-clang 编译后在 `xt-run` 中运行，全部通过。
- 用 `xt-gdb` 在模拟器里运行真实的 XCC 和 GCC 固件 ELF：从复位向量跳到 `_start`，并把 CPENABLE 先清零，按 Linux 的方式准备 vring，先发 `KVC1`（指向性关），再连续发 120 个 `KVA2`。两份固件的 `KVK1` 能力位分别为 1 和 0，最后一个 `KVO2` 回复 34 字节，30 字节样本与电脑上直接调用库的结果逐字节相同，异常记录为 0。这次运行没有打开缓存模型。
- 2026-12-08 用同样方法运行 `GTCRN=1` 和 `GTCRN=0` 的 XCC 固件，流中途用 `KVC1` 切换后滤波，结果见 [GTCRN 说明](../gtcrn/README.md#接入阵列库micarray_gtcrn)。
- 在 `echo_run` 入口把 CPENABLE 清零再继续，固件在 `decim_design` 的第一条浮点指令进入内核异常向量，异常记录为 `KVEX`、`0x1fc`、EXCCAUSE 33（Coprocessor1Disabled）、EPC1 = `decim_design+3`。

以下没有在实板验证：HiFi4 的 DTLB 区域映射和写回缓存、窗口向量、协处理器和 PREFCTL 的初始化、异常记录、1 MB `dsp_data` 预留，以及实际的处理负载。

`MICARRAY_TEST` 下的 `micarray_test_process()` 让人声和噪声分量按同样的权重单独处理，用来计算输出 SNR 和失真。

仿真场景在 `test/sim.c`：
- 人声来自 Windows 语音合成。先运行 `test/make_speech.ps1`，生成 `build/micarray/speech.wav`。
- 显卡噪声由三部分组成：板后 1–3 cm 的 9 个粉红气流点源，3 个风扇的叶片谐波（慢漂），以及 2.5–5.5 kHz 漂移的线圈啸叫。
- 板后声源传到正面麦克风时，2 kHz 以上衰减 6 dB。
- 麦克风底噪 30 dB SPL，人声在阵列中心为 60 dB SPL。

`test_array` 的结果（人声 45°/10°、0.8 m，SNR 0 dB，啸叫 −10 dB）：

| 项目 | 门限 | 结果（种子 1；种子 1–8 范围） |
|---|---|---|
| 3 s 后方位误差 | < 10° | 4.1°；4.1–9.1° |
| 5 s 换到 −30° 后跟上 | 2 s 内 | 1.14 s；1.11–1.15 s；期间不经过法线 |
| 空间增益（单麦与阵列都过 80 Hz 高通） | ≥ 4 dB | 4.2 dB；4.1–4.2 dB |
| 人声 SDR | ≥ 15 dB | 29.3 dB；28.9–30.1 dB |
| 分量之和与混合输出之差 | < −80 dB | −96 dB |

延迟求和在同一场景只有 0.6 dB 增益：显卡噪声集中在 1 kHz 以下，而且相干。空间增益主要靠 MVDR 的零陷。

`test_postfilter` 的结果（同一场景，另注明的除外；种子 1，种子 2–5 也全部通过）：

| 项目 | 门限 | 结果 |
|---|---|---|
| 停顿段噪声衰减（相对 s = 0） | 单调；s = 1 ≥ 15 dB | s = 0.4/0.8/1：11.4/23.7/29.5 dB |
| s = 0.4 人声 SDR（SNR 10 dB 场景，允许每频点一个固定增益） | ≥ 10 dB | 15.5 dB；SNR 0 dB 场景为 9.9 dB |
| s = 0.8 啸叫比宽带多压 | ≥ 6 dB | 33.6 dB 对 12.7 dB |
| 贴 U6（`key3_ref`）比贴 U1（`key4`），各自用对应配置 | ≥ 3 dB | 10.4 dB 对 5.2 dB |
| 自适应强度 | 20 dB ≤ 30，−5 dB ≥ 60 | 10，80 |
| 指向性开关、布局切换 | 无长于一帧移的静音，延迟不变 | 淡化区外逐样本等于纯路径；最长静音 2 个样本；延迟 512/513 |
| 某路全零、输入全零 | 输出有限，不越界 | 全零输入输出 0；U1 全零时输出有限，但电平低 49.5 dB（见上，靠配置避免） |
| 满幅 2 s 后恢复 | 6 s 后电平差 ≤ 3 dB | 0.2 dB |

人声 SDR 用 BSS Eval 的口径：允许每个频点一个固定复增益（相当于 512 抽头滤波），只把随时间变化的压制算作失真。用单个标量增益算时，后滤波的频谱整形也会被计入，同一项只有 14.0 dB。

试听：`make render` 输出 `build/micarray/out_{raw,s0,s40,auto}.wav`。
