# OCR 资源对比（PP-OCRv6）

为 MCP 的 `screen_text` 选 OCR 方案。对比内存、延迟和识别准确率：

- 路线 1：检测和识别分开，tiny 先认，置信度低的行交给更大的识别模型（small 或 medium）。
- 路线 2：同一档模型做检测和识别，例如全用 small 或全用 medium。
- 混合：tiny 检测，全部行用 small 识别（不按置信度升级）。

**选定混合方案：tiny 检测 + small 识别**，检测长边 960，不开内存池。理由见下面「准确率」和「结论」。

候选是 PP-OCRv6 tiny、small、medium（2026-06，Apache-2.0，[论文](https://arxiv.org/abs/2606.13108)）。PP-OCRv6 只有检测 + 识别两段，没有单模型同时做两件事。

## 运行

在 WSL 里：

```bash
software/ocr-bench/fetch.sh venv     # ~/work/KVMPanel/build/ocr-venv（uv）
software/ocr-bench/fetch.sh models   # ~/work/KVMPanel/upstream/ppocrv6，版本固定在脚本里
P=~/work/KVMPanel/build/ocr-venv/bin/python
$P software/ocr-bench/gen_screens.py build/ocr-screens      # 合成 8 张画面和 truth.tsv
$P software/ocr-bench/count.py --json build/ocr-count.json  # 参数、乘加、激活、HiFi4 估算
software/ocr-bench/run_all.sh                               # 全部配置，结果 build/ocr-results.jsonl
$P software/ocr-bench/summary.py build/ocr-results.jsonl --markdown
$P software/ocr-bench/score.py build/ocr-screens/truth.tsv build/ocr-results.jsonl  # 准确率
```

- `gen_screens.py`：BIOS 设置、Windows 对话框、终端、密集中英文四种画面，各有 1920×1080 和 1280×720。字体取 Windows 的 `msyh.ttc`、`consola.ttf`、`arial.ttf`，同一参数输出逐字节相同。
- `bench.py`：每个配置一个进程，先装好需要的全部模型，再读 `/proc/self/status` 的 VmRSS/VmHWM；计时去掉第一轮热身。检测按 DB 后处理，识别按 CTC 解码，置信度取保留时间步最大概率的平均。级联时低于阈值的行用兜底模型重认，取置信度高的结果。
- `score.py`：按 `truth.tsv` 打分。每张图的真值行和识别行都去掉空白，在行内取字符 n 元组，两边的多重集求交，算查全、查准和 F1。与行的顺序无关，一行被拆成两段或和邻行连在一起只丢掉切口处的 n 元组，所以主要量识别，不太受分行影响。
- `count.py`：用 ONNX 形状推断（small/medium 识别模型的注意力部分要借 ONNX Runtime 的实际形状）统计参数、按算子分类的乘加数、最大激活张量，并按 HiFi4 粗估耗时。

## 结果（2026-12-07，WSL，Ryzen 9950X3D，ONNX Runtime CPU，单线程）

延迟只用来比较相对大小，T113 上会慢得多；内存里有约 63 MB 是 Python、numpy、OpenCV 和 ONNX Runtime 本身（导入后、装模型前的 RSS）。8 张画面平均每张约 60–80 行文字。

关闭 ONNX Runtime 内存池（`--no-arena`），检测长边限 960：

| 方案 | 峰值 RSS | 模型装好后 | 模型文件 | 每张耗时 | 检测 | 识别 | 兜底 | 升级行 |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| tiny / tiny | 229 MB | 91 MB | 6 MB | 426 ms | 59 ms | 343 ms | — | — |
| 路线 1：tiny → small（0.9） | 279 MB | 131 MB | 26 MB | 485 ms | 60 ms | 352 ms | 50 ms | 6.3% |
| 路线 1：tiny → medium（0.9） | 348 MB | 227 MB | 79 MB | 633 ms | 78 ms | 330 ms | 201 ms | 6.3% |
| **混合：tiny 检测 + small 识别** | 287 MB | 126 MB | 23 MB | 1470 ms | 38 ms | 1413 ms | — | — |
| 路线 2：small / small | 318 MB | 132 MB | 30 MB | 2035 ms | 122 ms | 1891 ms | — | — |
| 路线 2：medium / medium | 513 MB | 285 MB | 132 MB | 9476 ms | 568 ms | 8885 ms | — | — |

检测长边 1280 时峰值分别为 312、356、411、371、379、709 MB。混合方案那一行是后补的单独一次运行（`--det tiny --rec small`），计时和其他行不是同一批，只看量级。开内存池、原始分辨率（1920×1088）时 tiny 单档峰值 686 MB，medium 单档 1615 MB：内存池会留住检测的大张量，板上要关掉。

静态分析（`count.py`，fp32）：

| 档位 | 参数（检测 + 识别） | int8 权重 | 检测乘加（960×544 / 1920×1088） | 识别乘加（每行 48×320） | 检测最大激活（1920×1088） |
|---|---|---|---|---|---|
| tiny | 0.43 M + 1.10 M | 0.4 + 1.1 MB | 1.7 G / 6.8 G | 0.18 G | 64 MB |
| small | 2.45 M + 5.27 M | 2.4 + 5.1 MB | 5.5 G / 22 G | 1.1 G | 96 MB |
| medium | 15.5 M + 19.1 M | 15 + 18 MB | 43 G / 172 G | 5.7 G | 255 MB |

## 准确率（`score.py`，380 行真值）

检测长边 960，关内存池：

| 方案 | 3 元组 F1 | 查全 / 查准 | BIOS | 对话框 | 密集中英文 | 终端 |
|---|---:|---:|---:|---:|---:|---:|
| tiny / tiny | 95.3 | 93.5 / 97.3 | 99.4 | 92.5 | 96.9 | 91.2 |
| 路线 1：tiny → small（0.9） | 95.8 | 94.0 / 97.8 | 99.3 | 92.9 | 97.2 | 92.3 |
| 路线 1：tiny → medium（0.9） | 95.8 | 94.0 / 97.8 | 99.3 | 93.9 | 97.1 | 92.3 |
| **混合：tiny 检测 + small 识别** | **97.3** | 95.4 / 99.3 | 99.6 | 95.9 | 99.0 | 93.7 |
| 路线 2：small / small | 97.7 | 96.2 / 99.3 | 99.8 | 95.9 | 99.4 | 94.1 |
| 路线 2：medium / medium | 97.2 | 95.0 / 99.5 | 99.8 | 98.0 | 99.6 | 91.6 |

检测长边 1280 时依次为 96.0、96.5、96.6、98.0、98.1、98.1；原始分辨率（开内存池）tiny / tiny 96.0、tiny 检测 + small 识别 98.0、small / small 98.2、tiny 检测 + medium 识别 98.2、medium / medium 98.5。

- 级联基本无效：tiny 的错多是高置信度的错（例如把 `0.000000` 认成 `0.e0o000`），阈值 0.9 只升级约 6% 的行，大部分错行没被送去重认。
- 准确率主要看识别模型。tiny 检测加 small 识别与 small / small 只差 0.1–0.4，检测换 small 不值。
- medium 比 small 好得有限，长边 960 下终端画面反而更差，而慢 4–5 倍。
- 终端画面最难（91–96），错在 `0.000000` 这类数字串和被拆开的长行。画面是合成的，真实截图要在板上复核。

## 结论（WSL 数据，待 T113 复核）

- 内存主要花在检测的激活上，和输入尺寸成正比。检测长边从原始分辨率降到 960，tiny 的峰值从 449 MB 降到 229 MB（都不开内存池）。屏幕文字较大，960 下 tiny 检出的行数不比原始分辨率少（平均 67.5 对 62.8 行，多出的多半是长行被拆开）。
- 路线 1（tiny → small）比 tiny 单档多约 50 MB（多常驻一个 small 识别模型），延迟只多约 15%，但准确率几乎不变（见上）。
- 混合方案（tiny 检测 + small 识别）峰值 287 MB，和路线 1 差不多；准确率接近 small / small，比 small / small 省约 30 MB、快约 30%。代价是识别时间约为 tiny 的 4 倍。
- 路线 2 用 small 多约 90 MB、慢 4–5 倍；用 medium 峰值超过 500 MB，比 tiny 慢 20 倍以上，512 MiB 的板子放不下，延迟也不值。
- 选定 tiny 检测 + small 识别，检测长边 960，不开内存池，先在 T113 上验证。板上太慢时再考虑改进级联的触发条件（例如按逐字最低概率或数字混排规则升级），不用平均置信度。

## 放 HiFi4 的估算

### nnlib int8 单层实测（2026-12-07，`xt-run`，未上板）

在 HiFi4 模拟器上用 nnlib-hifi4 的 `sym8sxasym8s` int8 内核（per-channel 量化）跑 tiny 的真实层形状，权重和激活是随机数，只测速度：

```bash
P=~/work/KVMPanel/build/ocr-venv/bin/python
$P software/ocr-bench/layers.py                 # 逐层列出 Conv/ConvTranspose/MatMul，总乘加与 count.py 核对
software/ocr-bench/hifi4/xcc-ocr.sh build       # 生成 layers_gen.h 并编译 bench_int8（要先有 xcc-gtcrn.sh nnlib）
software/ocr-bench/hifi4/xcc-ocr.sh run ideal   # 访存不计停顿
software/ocr-bench/hifi4/xcc-ocr.sh run ddr 60  # 32 KB 数据缓存 + 系统内存 60 个等待周期，约 8 分钟
$P software/ocr-bench/hifi4/estimate.py --layers ~/work/KVMPanel/build/ocr-hifi4/layers.json \
    ~/work/KVMPanel/build/ocr-hifi4/run-ideal.log ~/work/KVMPanel/build/ocr-hifi4/run-ddr60.log
```

- `layers.py`：检测（960×544）85 个、识别（48×320）39 个带乘加的节点，总数 1.689 G / 0.184 G，与 `count.py` 一致。选层规则是每种类型取最大一层，再按大小补检测层，上限 16 层：检测选中 12 层，占检测乘加 62.8%；识别 4 层，占 24.3%。没测的层按同模型同类型的加权平均速度外推。超过约 2.5 亿周期的检测层只跑若干整行输出再按乘加数放大（`band`）。
- 每个内核只调一次，数据写完就测，DDR 模式下大张量基本是冷缓存。模拟器的访存模型没和 T113 实板对过。

| 类型（检测） | 理想访存 乘加/周期 | DDR-60 乘加/周期 |
|---|---:|---:|
| 普通卷积 | 0.9–5.5，加权 2.87 | 0.5–3.5，加权 1.50 |
| 逐点 1×1 | 1.9–3.0，加权 2.25 | 1.5–1.9，加权 1.63 |
| 深度可分离 | 1.12 | 0.34 |
| 转置卷积 | 1.32 | 0.51 |

只有 3×3、通道多的大卷积能到 4–5.5；第一层（3 通道输入）不到 1；逐点卷积通道少，只有 2–3；深度卷积和转置卷积在缓存不命中时掉到 0.3–0.5。识别模型的矩阵乘约 3 乘加/周期，逐点和普通卷积 2–4。

| 估算（600 MHz，只计乘加层） | 旧估算（4 乘加/周期） | 理想访存 | DDR-60 |
|---|---:|---:|---:|
| tiny 检测 960×544 | 0.70 s | 1.25 s | 2.29 s |
| tiny 识别一行 48×320 | 77 ms | 79 ms | 150 ms |
| 一整屏（检测 + 60 行识别） | 5.3 s | 6.0 s | 11.3 s |

激活、Resize、Softmax 等不带乘加的算子没算，实际还要再加。上表的识别是 tiny；选定的 small 识别每行 1.1 G 乘加，约是 tiny 的 6 倍，按同样速度外推一行约 0.5–0.9 s、60 行约 0.5–1 分钟（含注意力，未实测），放 HiFi4 不现实，识别要留在 A7。旧的 4 乘加/周期估算偏乐观约一倍：一整屏 tiny 在 HiFi4 上约 10 s 量级，只适合不着急的后台识别；和 A7 比要等 T113 实测。

### 旧的粗估

按 int8 每周期 4 次乘加、600 MHz、不计访存停顿粗估：tiny 一整屏（检测 1920×1088 加 60 行识别）约 7.4 s，检测降到 960×544 约 5.3 s；small 约 30–37 s；medium 约 160–210 s。可走 TFLite Micro 的 Xtensa 内核（底层 nnlib-hifi4），需要量化成 int8，并核对 GELU（`Erf`）、`Resize`、`ConvTranspose` 和识别模型里的注意力算子是否都有。内存上，tiny 的 int8 权重约 1.5 MB，但检测激活即使 int8、960×544 也有几 MB，DSP 保留区要扩到十几 MB 并分块处理。两核 A7 跑优化过的 int8 NEON 推理大概和 HiFi4 同一量级，HiFi4 的好处主要是不占 A7。

## 待做

- T113 实测：选 armhf 能用的推理框架（ONNX Runtime、ncnn 或 Paddle Lite），用同一套画面测 tiny 检测 + small 识别的峰值内存、延迟和准确率，以及对 MJPEG 推流的影响。
- 级联触发条件：按整行最低单字概率、数字与字母混排等规则升级到 small，看能否接近 tiny 检测 + small 识别的准确率而耗时更低。在 WSL 上就能做。
- 如果要放 HiFi4：单层速度已测（见上），下一步要真的把 tiny 量化成 int8，核对算子支持，再整网在模拟器上跑一遍。
