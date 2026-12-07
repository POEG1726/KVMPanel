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
