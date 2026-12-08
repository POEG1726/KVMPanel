# GTCRN 降噪在 HiFi4 上

GTCRN 降噪网络的 C 移植（DNS3 预训练权重，与 PyTorch 对照）、接入阵列库，以及在 XtensaTools 的周期精确模拟器 `xt-run`（核心 `aw_axi_cfg0`）上的周期和 DDR 代价。没有硬件，全部是主机和模拟器结果。后半部分是移植前用随机权重和 NNLib 内核做的算力估算，保留作对比。XCC 环境见 [阵列库 README 的 HiFi4 一节](../micarray/README.md#hifi4xcc)。

## C 移植（DNS3 预训练权重）

`gtcrn.c`/`gtcrn.h` 是上游流式模型（`stream/gtcrn_stream.py`，502ebfa，MIT）的纯 C 版，一次处理一帧 STFT，不调 C 库，也不依赖 NNLib，HiFi4 固件可直接链接。权重来自 `checkpoints/model_trained_on_dns3.tar`，由 `export.py` 折叠 BatchNorm 后生成 `gtcrn_dns3.c`（23 089 个浮点，92 KB；ERB 稀疏表 382 个系数）。

```bash
# 一次性：torch 环境 ~/work/KVMPanel/build/gtcrn-venv，上游仓库 ~/work/KVMPanel/upstream/gtcrn
~/work/KVMPanel/build/gtcrn-venv/bin/python software/firmware/gtcrn/export.py weights software/firmware/gtcrn/gtcrn_dns3.c
software/firmware/gtcrn/xcc-gtcrn.sh vectors            # mix.wav 逐帧过 PyTorch 流式模型，存输入、输出和前 4 帧各块输出
software/firmware/gtcrn/xcc-gtcrn.sh host               # 主机 gcc：C 与 PyTorch 对照
software/firmware/gtcrn/xcc-gtcrn.sh port ideal 0 611   # 模拟器：同样对照，另报每帧和各级周期
software/firmware/gtcrn/xcc-gtcrn.sh port ddr 60 120    # 权重、状态放系统 RAM，60 周期等待
```

**对照 PyTorch**（上游 `test_wavs/mix.wav`，611 帧）：主机输出 SNR 133.9 dB，最大误差 1.3e-5；模拟器 -O3 下 611 帧 SNR 134.3 dB，DDR 版 120 帧 135.9 dB，没有非有限值。流式模型与离线模型最大差 1.05e-5。前 4 帧逐块比对，误差都在 1e-4 以内（解码器幅度到 40）。

实现要点：

- 卷积按（通道，频点）排布，步长 2 的卷积拆成奇偶相位，转置卷积先补零，内层循环连续、无分支。GTConv 的时间轴膨胀卷积用每块 2×膨胀 帧的环形历史。
- GRU 批处理：时间向 GRU 的 66 个单元（33 频点 × 2 组）一次算完，频点向双向 GRU 的 4 条序列并排走 33 步，门的 sigmoid、tanh 成块调用。
- sigmoid、tanh 用 Eigen 的 13/6 次有理逼近（|x| ≤ 7.9 截断，一次除法，最大误差 3e-7），sigmoid(x) = 0.5 + 0.5 tanh(x/2)。HiFi4 上用 VFPU 双路浮点，每步 4 组互不依赖，再用倒数种子加两次牛顿迭代代替除法：每个值 13.8 周期，而 NNLib 和 NatureDSP 的向量 sigmoid/tanh 是 31/48 周期（数组再长也一样）。只有一组时每值 30 周期，浮点指令延迟串在一条链上。
- XCC 的 -O3 隐含 fast-math，早期版本用 `expf` 做 sigmoid 时 `1/(1+inf)` 得 NaN；现在没有 `expf`，测试程序把非有限值单独计数。
- 试过 NNLib 的 `xa_nn_matmul_f32xf32_f32` 做批量矩阵乘：这些小形状上反而慢（每帧 1.147M 对 1.102M 周期），已去掉。

**周期**（模拟器，62.5 帧/s；理想 = 不开内存模型，DDR = 权重和状态在系统 RAM，经 32 KB 缓存，首字等待 60 周期）：

| 级 | 理想 | DDR-60 |
|---|---:|---:|
| 特征与 ERB | 20 455 | 23 737 |
| 编码卷积 1（9→16） | 95 470 | 114 682 |
| 编码卷积 2（分组） | 53 029 | 61 154 |
| 编码 GTConv ×3 | 66 787 / 66 770 / 66 770 | 77 543 / 75 725 / 77 851 |
| DPGRNN ×2 | 222 221 / 222 213 | 243 899 / 245 049 |
| 解码 GTConv ×3 | 70 084 ×3 | 79 923 / 81 351 / 82 266 |
| 解码转置卷积 1 加 PReLU | 44 108 | 52 240 |
| 解码转置卷积 2 加 tanh | 25 167 | 29 941 |
| ERB 还原与复数掩码 | 8 531 | 9 381 |
| **每帧** | **1 101 815** | **1 254 786** |
| **MHz** | **68.9** | **78.4** |

比下面随机权重的 NNLib 估算（112 MHz 理想、119 MHz DDR-60）少约三成。优化过程：纯 C 4.59M 周期/帧（287 MHz）→ 批处理 GRU 加 NNLib 激活和矩阵乘 1.36M → 有理逼近激活 1.15M → 去掉 NNLib 1.10M。

内存：权重 92 KB；`struct gtcrn_state` 161 KB（时间轴历史 66 KB、GRU 状态 4.6 KB、每帧工作区 87 KB，工作区不跨帧，可以和别的模块共用但现在没有）。代码约 17 KB。

## 接入阵列库（`MICARRAY_GTCRN`）

编译开关 `MICARRAY_GTCRN=1`（默认 0）时，阵列库同时带 Wiener 和 GTCRN 两种后滤波，由 `micarray_settings.postfilter` 在运行时选择，默认 Wiener（`micarray/src/neural.c`）。切到 GTCRN 时网络的流式缓存从复位开始；切回 Wiener 时没有残留状态，因为 Wiener 后滤波一直在运行。固件通过 `KVC1` 第 9 字节切换，`KVK1` 的 `flags` 回报是否含 GTCRN、是否正在用，`kvmd` 配置项是 `microphone.postfilter`，Windows 上位机在麦克风分组里选。不开编译开关时选 GTCRN 无效，仍用 Wiener。阵列库的 STFT 与 GTCRN 训练时完全相同（16 kHz、512 点、跳 256、sqrt-Hann、正变换不缩放、输入 [-1, 1]），波束输出频谱直接送进网络，只乘输入增益 `NN_IN_GAIN`（+40 dB）。复数掩码 M 按强度 s 混合：`g = b + (1 - b) M`，`b` 为 −30·s dB，和 Wiener 后滤波一样把降噪上限定为 30·s dB。Wiener 后滤波照常运行，提供自动强度和啸叫陷波（陷波频点再乘它的增益）。s = 0 时不跑网络，恢复时从复位开始。

```bash
make -C software/firmware/micarray neural                    # 主机：test_postfilter 和试听文件，选 GTCRN
make -C software/firmware/micarray neural NN_GAIN=400 O=...  # 换输入增益
make -C software/firmware/t113-amp XCC=1 O=<目录> <目录>/hifi4-echo.elf   # XCC 构建默认含 GTCRN，GTCRN=0 不含
software/firmware/gtcrn/xcc-gtcrn.sh micarray-build && software/firmware/gtcrn/xcc-gtcrn.sh micarray nn-ddr 60 60 2 3
```

`test_postfilter` 的仿真场景（Windows TTS 语音，60 dB SPL，在麦克风处约 −71 dBFS，加模拟的显卡噪声和啸叫）选 GTCRN 时原有 8 项都通过，数值与运行时开关之前相同。新增的 `postfilter_switch` 在流中途从 Wiener 切到 GTCRN 再切回：切换前与纯 Wiener 逐样本相同；GTCRN 段与 Wiener 差 −8.0 dB（确实换了后滤波）；切回 0.5 s 后与纯 Wiener 差 −101 dB，只剩叠加和高通的尾巴；第二次选 GTCRN 与第一次选的输出逐样本相同，说明缓存已复位（去掉复位时只有 −30.5 dB）；切换后 0.1 s 内峰值比稳态低 22.2 和 8.9 dB。和 Wiener 后滤波比（同一场景）：

| | Wiener | GTCRN（增益 +40 dB） |
|---|---:|---:|
| 停顿处噪声，s = 0.4 / 0.8 / 1 比 s = 0 | 11.4 / 23.7 / 29.5 dB | 11.9 / 23.3 / 28.4 dB |
| 语音 SDR，10 dB 信噪比，s = 0.4 | 15.5 dB | 23.3 dB |
| s = 0.8 啸叫 / 宽带衰减 | 33.6 / 12.7 dB | 38.1 / 7.6 dB |

降噪量相同时，GTCRN 保留的语音多约 8 dB。输入增益 +24、+40、+52、+64 dB 的 SDR 分别为 22.1、23.3、23.4、21.5 dB，取 +40 dB。场景是合成的，真实显卡噪声和人声下要重新比较、再定增益和强度对应关系。

固件（XCC，默认 `GTCRN=1`）：`.text` 52 KB（IRAM 64 KB），`.rodata` 94 KB，`.bss` 353 KB（阵列库状态 290 KB 放在 320 KB 的缓冲里，另 32 KB 栈），`dsp_data` 共用约 450 KB，1 MB 够用。`GTCRN=0` 时 `.text` 35 KB、`.bss` 161 KB。选 Wiener 时不运行网络，只多占内存；选 Wiener 时的周期没有单独测。

模拟器启动和收发（2026-12-08）：`xt-gdb` 的 `target sim` 运行 `GTCRN=1` 的固件 ELF，从复位向量把 CPENABLE 清零后跳到 `_start`，按 Linux 的方式准备 vring（ISS 不清零未写过的内存，vring、邮箱寄存器先写 0），再发 344 个包：`KVC1`（Wiener）、60 个 `KVA2`、`KVC1`（GTCRN）、200 个 `KVA2`、同样的 `KVC1` 再发一次、40 个 `KVA2`、`KVC1`（Wiener）、40 个 `KVA2`。四个 `KVK1` 的 `flags` 依次为 1、3、3、1，与主机上直接调用固件包处理的结果逐字节相同。`KVO2` 都是 34 字节，与主机结果比的残差：Wiener 段 −91.8 dB，GTCRN 段（2000 个样本）−74.2 dB，重发后 −77.8 dB，切回 Wiener 后 −89.6 dB；GTCRN 段最大差 78 LSB，来自 HiFi4 的融合乘加和 NatureDSP，与 `replay` 的差异同一量级。异常记录为 0。同样流程跑 `GTCRN=0` 的固件：`flags` 一直为 0，选 GTCRN 被忽略，各段残差 −92.8 ～ −95.1 dB。这次没有打开缓存模型，驱动脚本没有入库（项目不建 tools 目录），按上面的步骤可以重写。

阵列库整体周期（`micarray/hifi4/bench.c`，噪声加单音输入，60 块统计后 30 块，NatureDSP；状态和 GTCRN 权重在系统 RAM，阵列库只读表在 DRAM0；600 MHz 下每 10 ms 块的占用，峰值块是正好做一次 STFT 帧的块）：

| 模式 | Wiener 理想 | Wiener DDR-60 | GTCRN 理想 | GTCRN DDR-60 |
|---|---:|---:|---:|---:|
| 指向性 s = 40 | 36.3（峰值 50.8） | 38.8（54.7） | 107.1（162.6） | 120.2（183.4） |
| 自动 + 参考麦 | 37.4（50.0） | 39.6（53.5） | 108.2（161.8） | 120.9（182.1） |

GTCRN 多约 71 MHz（理想）到 81 MHz（DDR-60），合计约 120 MHz，占 600 MHz 的 20%；峰值块 1.83M 周期 = 3.1 ms，10 ms 块里余量充足。

## 运行（随机权重的算力估算）

```bash
software/firmware/gtcrn/xcc-gtcrn.sh nnlib                 # NNLib（浮点内核）→ ~/work/KVMPanel/build/gtcrn/nnlib，约 3 分钟
software/firmware/gtcrn/xcc-gtcrn.sh gtcrn ideal           # 一帧 GTCRN，理想内存
software/firmware/gtcrn/xcc-gtcrn.sh gtcrn ddr 60          # 数据在系统 RAM，经缓存，首字等待 60 周期
software/firmware/gtcrn/xcc-gtcrn.sh memtest ddr 60        # 模拟器对缓存缺失的收费
software/firmware/gtcrn/xcc-gtcrn.sh micarray-build        # 阵列库 bench.c，状态在 DRAM1 / 系统 RAM 各一份
software/firmware/gtcrn/xcc-gtcrn.sh micarray ddr 60 100   # 阵列库，状态在系统 RAM，100 块
python software/firmware/gtcrn/gtcrn_count.py              # 逐层形状、乘加数、参数量
```

`micarray` 子命令只读用 `../micarray` 的源码和 `hifi4/bench.c`（用 `sed` 把 `.dram1.bss` 换成 `.sram.bss` 得到 DDR 版），NatureDSP 用 `micarray/hifi4/xcc.sh ndsp` 已编好的库。NNLib 的编译问题：Makefile 在 `-j` 下不先建 `objs/nnlib`，脚本先 `mkdir`；`WARNING_AS_ERROR=0`；链接要加 `-Wl,--gc-sections`，否则整库 800 KB 代码放不进 IRAM。

## 模型（源码：上游 gtcrn.py，502ebfa）

- STFT：`torch.stft(x, 512, 256, 512, hann(512).sqrt())`（gtcrn.py 第 337 行），16 kHz，257 个频点，每帧 256 样本，**62.5 帧/s**。因果，逐帧流式。
- 特征 3 通道（幅度、实部、虚部）→ ERB：前 65 点原样，后 192 点经 `erb_fc` 合成 64 个子带 → 129 点 → SFE 展开成 9 通道。
- 编码器：卷积块 9→16（核 1×5，步长 2）、16→16（分 2 组，步长 2），再 3 个 GTConv 块（时间膨胀 1、2、5）。中间 2 个分组双路 GRU（DPGRNN）。解码器 3 个 GTConv 反卷积块（膨胀 5、2、1）、2 个转置卷积。最后掩码为复数比值掩码。
- GTConv 块（频点 33，16 通道）：SFE+点卷积 24→16、3×3 深度卷积（时间轴膨胀）、点卷积 16→8、TRA（GRU 8→16 加全连接 16→8 加 sigmoid）、通道混洗。
- DPGRNN：频点方向双向 GRU（2 组，8→4）加全连接加 LayerNorm（33×16），时间方向 GRU（2 组，8→8，每个频点一份状态）加全连接加 LayerNorm。

每帧乘加（只计卷积、全连接、GRU；`gtcrn_count.py` 逐层列出）：

| 部分 | 乘加/帧 |
|---|---:|
| 编码器两个卷积块 | 67 920 |
| 6 个 GTConv 块（每块 22 928） | 137 568 |
| 2 个 DPGRNN（每个 61 248） | 122 496 |
| 解码器两个转置卷积 | 31 520 |
| **合计（ERB 按稀疏，不计）** | **359 504 = 22.5 M/s** |
| ERB 稠密矩阵（3 通道 192→64、2 通道 64→192） | 61 440（稠密实现时合计 26.3 M/s） |

参数量 23 670（含 BatchNorm、PReLU、LayerNorm），float32 = **94.7 KB**。ERB 滤波器不是可学习参数，是 64 个三角形，只有 320 个非零系数（脚本按上游公式生成并游程编码）。

**与 TODO 的出入**：上游 README 第 19 行写论文值 23.7K 参数、39.6 MMACs/s，现版本改为 **48.2K 参数、33.0 MMACs/s**（把两个 192×64 的 ERB 矩阵也计入参数）。TODO 里的"约 190 KB 浮点权重"就是 48.2K×4；去掉不可学习的 ERB 矩阵，权重只有 **95 KB**。33.0 M 与我数出的 22.5 M 差 10 M 左右：上游用 ptflops 统计，估计把 BatchNorm、激活、LayerNorm 和 GRU 门运算也算进去了，本机没有 torch，**未核对**。以下周期是实测，不依赖这个数。

## 方法

`bench_gtcrn.c` 按上面的真实形状逐层调用 NNLib 浮点内核，权重随机，BatchNorm 视为已折进卷积权重，状态（时间轴卷积历史、GRU 隐状态）每帧更新。用 `rsr.ccount` 夹住每次调用，丢掉 4 帧热身后平均 20 帧。输出做了有限值检查，数值**没有**与 PyTorch 对比。

| 层 | 内核 |
|---|---|
| 编码卷积 9→16、16→16（2 组各调一次） | `xa_nn_conv2d_std_f32` |
| GTConv 点卷积 | `xa_nn_conv2d_pointwise_f32` |
| GTConv 深度卷积 3×3 | `xa_nn_conv2d_depthwise_f32`（取 t-2d、t-d、t 三帧拼成 3 行输入） |
| 解码转置卷积（2 组各调一次） | `xa_nn_transpose_conv_f32`（不支持 groups，按组拆开） |
| 全连接 16→16 | `xa_nn_conv2d_pointwise_f32` |
| GRU 单步 | 自己组合：`matXvec_f32xf32_f32_sigmoid`（r、z 合并一次）、`matXvec_f32xf32_f32`×2、`elm_mul`、`elm_add`、`vec_tanh`、`elm_sub`、`elm_mul_acc`，共 8 次调用 |
| TRA sigmoid、解码 tanh、跳连加 | `vec_sigmoid`、`vec_tanh`、`elm_add` |
| PReLU、SFE 展开、混洗、LayerNorm、ERB、复数掩码 | 没有内核，自己写的 C 循环（表中记作 C） |

NNLib 里有 GRU 层 API（`xa_nnlib_gru_*` 支持 float32），但每个单步要设状态和形状，这里没用。`xa_nn_matXvec_v2_f32xf32_f32` 在这版 NNLib 里是直接返回 -1 的桩，改用双矩阵版并把第二矩阵置空。

**内存模型**：`xt-run --mem_model` 模拟 32 KB 4 路数据缓存（64 B 行，写回）、本地 RAM 和一个简单延迟的系统总线（`--read_delay`、`--read_repeat`、`--write_delay`）；不加这个选项所有访问 1 周期。数据放系统 RAM 的 `0x60000000`（自己的链接脚本，代码仍在 IRAM，栈和只读表在 DRAM0），缓存可用。用 `bench_mem.c` 验证模拟器的收费：

| 首字等待（周期） | 8 KB 指针追逐（命中） | 512 KB 指针追逐（每次缺失） | 256 KB 顺序求和 |
|---|---:|---:|---:|
| 无 `--mem_model` | 2.0 | 2.0 | 4.00 周期/浮点 |
| 0 | 2.0 | 10.0 | 4.25 |
| 60 | 2.0 | 69.9 | 4.26 |
| 120 | 2.0 | 129.9 | 4.30 |

即一次缺失约为 **等待 + 10 周期**（64 B 行 = 4 个 128 位传输，每个多 1 周期）；顺序访问的硬件预取（模拟器统计里有 DCache prefetch）几乎藏住了延迟，只有依赖型访问才付全价。

**延迟假设**：DDR3-1600、32 位总线，DSP 600 MHz。60 周期 = 100 ns，120 周期 = 200 ns，作为经 AXI 互联到 DDR 控制器的常见与偏差情形；`--write_delay` 取 lat/2，`--read_repeat` 取 1。T113 的真实 DDR 延迟、与 A7、显示和视频主设备的带宽争用**没有量过**，模拟器也不建模争用。

## 结果：GTCRN 每帧周期（NNLib 浮点，一帧 16 ms）

| 层 | 理想 | DDR 等待 0 | DDR 等待 60 | DDR 等待 120 |
|---|---:|---:|---:|---:|
| 特征与开方（C） | 13 879 | 14 249 | 14 369 | 14 489 |
| ERB bm（稀疏，C） | 7 108 | 8 005 | 8 043 | 8 223 |
| SFE 9 通道（C） | 3 233 | 4 052 | 4 052 | 4 728 |
| 编码卷积 1（9→16） | 116 262 | 119 579 | 121 054 | 123 214 |
| 卷积 1 PReLU（C） | 9 218 | 9 231 | 9 350 | 9 470 |
| 编码卷积 2（分组，含拆分合并） | 74 113 | 77 159 | 78 788 | 81 031 |
| 编码 GTConv 0 / 1 / 2（d=1/2/5） | 71 040 / 70 945 / 71 099 | 80 295 / 78 697 / 78 967 | 83 355 / 84 240 / 83 764 | 90 461 / 92 521 / 91 443 |
| DPGRNN0 频点向 GRU（132 步） | 240 261 | 241 791 | 243 399 | 245 031 |
| DPGRNN0 时间向 GRU（66 步） | 186 725 | 187 816 | 189 117 | 190 577 |
| DPGRNN0 全连接、LN、加 | 49 116 | 51 490 | 52 448 | 53 772 |
| DPGRNN1 频点向 GRU | 240 261 | 241 670 | 243 696 | 245 754 |
| DPGRNN1 时间向 GRU | 186 725 | 187 867 | 189 335 | 190 947 |
| DPGRNN1 全连接、LN、加 | 49 116 | 51 146 | 52 386 | 53 992 |
| 解码 GTConv 0 / 1 / 2（d=5/2/1） | 71 059 / 71 054 / 70 896 | 80 097 / 78 623 / 78 838 | 83 454 / 83 513 / 83 516 | 90 738 / 91 019 / 91 371 |
| 跳连加（5 次） | 4 945 | 6 158 | 7 777 | 13 845 |
| 解码转置卷积 4（分组）含 PReLU | 107 532 | 112 118 | 116 333 | 121 298 |
| 解码转置卷积 5 加 tanh | 63 095 | 64 135 | 64 727 | 65 327 |
| ERB bs 与复数掩码（C） | 8 565 | 10 721 | 12 333 | 14 585 |
| **合计 周期/帧** | **1 786 247** | **1 862 704** | **1 909 049** | **1 983 836** |
| **占用 600 MHz 的 MHz（62.5 帧/s）** | **111.6** | **116.4** | **119.3** | **124.0** |

"理想" = 同一程序不开内存模型，等价于容量不限的本地 RAM。DDR 比理想多 4%（零等待，只是行填充）、7%（60）、11%（120）。

占用分布（理想）：两个 DPGRNN 的 GRU 共 854 k 周期，**占 48%**，是 396 个很小的 GRU 单步（H=4、8），每步约 8 次内核调用，开销主要在调用而不是乘加。其次深度卷积 7.6%、卷积 1 6.5%、点卷积 8.6%。自己写的 C 胶水合计 190 k（10.6%）。算术下限：360 k 乘加，HiFi4 双路浮点理想约 180 k 周期，当前实现约为其 10 倍，GRU 批处理（时间向 GRU 的 33 个频点互相独立，可用 `xa_nn_matmul_f32xf32_f32` 一次算）和合并胶水还有明显余地，**这些没有做，也没有量**。

## 结果：阵列库放 DDR

`micarray/hifi4/bench.c`，噪声加单音输入，100 块（统计后 70 块），NatureDSP；状态当时 110 KB（`micarray_state_size()`，删坏通道检测和优化后为 102680 B，约 100 KB）放 `.sram.bss`。DRAM1 版复现了文档里的数字。这一节在阵列库 HiFi4 优化之前测量；优化后理想值约 39–40 MHz，DDR 代价按同样比例估算。

| 模式 | 本地 DRAM1（文档/复测） | DDR 等待 60 | DDR 等待 120 |
|---|---|---|---|
| 原始 | 60.8 MHz，峰值块 84.4 | 63.0，87.9（+3.6%） | 64.2，89.8（+5.6%） |
| 指向性 s = 0 | 60.1，84.0 | 62.3，87.4 | 63.5，89.4 |
| 指向性 s = 40 | 63.4，89.2 | 65.7，92.7 | 66.9，94.6 |
| 自动 + 参考麦 | 61.8，84.1 | 63.9，87.3 | 64.9，89.0 |

代价 +3.6%（60）到 +5.6%（120），比 GTCRN 小，因为阵列库每块只扫一遍状态，访问是顺序的，预取起作用。只读表（窗、旋转因子）仍在 DRAM0，没有放 DDR。

## 内存（float32）

| 项 | 大小 | 依据 |
|---|---:|---|
| 权重 | 94.7 KB（+ ERB 游程表 1.3 KB） | 23 670 个参数 |
| 时间轴卷积历史 | 67.6 KB | 6 个 GTConv 块各保留 2×膨胀帧：(2+4+10)×2 = 32 帧 × 16 通道 × 33 × 4 B |
| GRU 状态 | 4.6 KB | 时间向 GRU 2 块 × 33 频点 × 16 × 4 B = 4.2 KB；TRA 6 × 16 × 4 B = 0.4 KB |
| 激活（跳连、临时） | 实测程序约 76 KB（不复用）；复用后估计 35–40 KB | 估计，未实现 |
| 内核暂存 | 8.6 KB（卷积 1 最大） | `xa_nn_conv2d_std_getsize` 实测 |
| **常驻（权重 + 状态）** | **约 167 KB** | |
| **峰值合计** | **约 210 KB**（实测程序不复用为 276 KB） | |

另需：STFT 重叠和输入输出环形缓冲，约 2–4 KB，没计；16 kHz 的 512 点 FFT/IFFT 每帧约几万周期（估计 < 1 MHz），没量。代码：程序 `.text` 104 KB（含 libc 的 printf），阵列库 56 KB；IRAM 如果实际只有 64 KB，要走指令缓存。

## 假设与未核实

- 周期是模拟器结果，随机权重，**数值没有与 PyTorch 对照**，层的内核参数（权重排布）按 NNLib 习惯随便放，不影响周期。
- DDR 延迟是假设（60 和 120 周期），没有在 T113 上量；争用、刷新、DDR 频率不建模。
- 两路负载没有一起仿真：阵列库和 GTCRN 交替运行会互相挤出缓存。上界：每次处理从全冷缓存开始，GTCRN 一帧触及约 250 KB = 3 900 行，按每行缺失 70–130 周期最多多 270 k–510 k 周期 = 17–32 MHz（实测多 7–12 MHz）；阵列库一块约 100 KB = 1 600 行，最多多 11–20 MHz（实测多 2–3 MHz）。
- 本地 RAM 实际容量待上板核实（数据手册 64 KB 加 64 KB，核心配置 128 KB × 3）。无论哪种，95 KB 权重加 72 KB 状态都放不进 64 KB D-RAM。
- 只测了 float32；没有试 float16、int8，也没有试 A7 的 NEON。
- NNLib 的 GRU 层 API、批量 GRU 没有试。

## 结论（移植前的估算）

**能装下。**（实际移植后的数字见上面「C 移植」和「接入阵列库」，比这里低。）按优化后的阵列库，阵列路径约 38–39 MHz（DDR，理想值约 36–37 MHz 加 3.6–5.6%）加 GTCRN 约 119–124 MHz（DDR），合计约 **157–163 MHz，占 600 MHz 的约 27%**；按全冷缓存上界再加约 40 MHz，也只有约 200 MHz（34%）。优化前（阵列约 64 MHz）合计约 185–190 MHz。时序上，GTCRN 一帧约 3.3 ms（16 ms 周期），阵列库峰值块约 1.6 ms（10 ms 周期），即使互不抢占也各自留有 2 倍以上余量。当前 GRU 实现很粗糙（占 48%），有优化余地，但不必为了装下而优化。

**放置**：权重（95 KB）和状态（72 KB）放 DDR 保留区，开数据缓存；代价是 GTCRN 多 7–11%，阵列库多 3.6–5.6%，都很小。本地 D-RAM 如果有，留给激活和内核暂存（约 45 KB）更划算，但这是优化，不是前提。DDR 保留区按阵列库约 100 KB（现在 `micarray_state_size()` 为 102680 B） + GTCRN 约 210 KB，再加余量，1 MB 足够。
