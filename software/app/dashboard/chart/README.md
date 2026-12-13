# kchart：Dashboard 曲线

两个界面原型（LVGL、Qt）共用的曲线绘制代码。直接把曲线画进 kdisp 的 ARGB8888 画布，不再先画到每条曲线自己的图像里再贴上去。纯 C，没有依赖，各原型把它静态编进自己的程序，上板时仍各自独立运行。

## 画什么

一次 `kc_draw` 画一整张曲线卡：圆角底、1 像素边框、横向网格、各条曲线下的填充、各条折线。几何按设计稿 `pages.html` 的 SVG：

| 预设 | 用途 | viewBox | 折线宽 | 圆角 | 网格 |
|---|---|---|---|---|---|
| `kc_spark` | 指标行小曲线 | 84×18，x 1→83，y 16→2，填充到 17 | 1.4 | 5 | 无 |
| `kc_big` | Home 大曲线 | 200×58，x 0→200，y 55→3，填充到 58 | 2 | 8 | 四等分 |
| `kc_decode` | AI 页解码速度 | 600×300，y 296→4，填充到 300 | 2.5 | 8 | 四等分 |

- 数据最新的在前，画在最左边，和两个原型现有的顺序一致。`NAN` 是缺测，前后两段都断开。超出 `lo..hi` 的值压到上下边。
- 填充透明度从折线最高点的 `fill_top` 渐变到底部的 `fill_bottom`，两者相同就是平涂。设计稿里大曲线和小曲线是平涂（`0x1f`、`0x2e`），解码曲线是 `.45→.03`（115→8）。
- `kc_chart` 的字段都可以在预设之后改，比如 `opa` 是整张卡的透明度，给界面的淡入淡出用。

## 怎么接

```c
kc_target t = {canvas->px, canvas->stride, canvas->w, canvas->h, premultiplied};
kc_chart c = kc_big((kc_rect){x, y, w, h});
kc_series s = {.v = hist, .n = 60, .lo = 0, .hi = 100, .color = 0x5ec4ff, .fill_top = 0x1f, .fill_bottom = 0x1f};
kc_draw(&t, clip, &c, &s, 1);
```

- `clip` 是框架这次要重画的区域。按任意方式切成小块分别画，结果和一次画完逐像素相同，所以可以直接放进 LVGL 的分块重绘和 Qt 的脏区重绘。
- 目标可以是直通 alpha（LVGL）或预乘 alpha（Qt 的 `Format_ARGB32_Premultiplied`）。直通模式的反预乘用倒数表，不做逐像素除法。
- 没有加锁，用静态缓冲，只能在一个线程里调用。两个原型都只在 UI 线程里画。
- 卡片宽高按 2048 像素以内处理，更大的部分不画。

## 实现

每行先按列分类：哪些列完全在某条曲线的填充下面、哪些列碰到折线或填充边缘、哪些在圆角里。平的部分按段一次合成后批量混合，底下是同一种颜色（卡片玻璃）时混合结果也复用。只有圆角、填充上沿和折线附近的像素逐个算覆盖率；折线按到线段的距离算抗锯齿，端点和拐角是圆的。

## 构建

```sh
cmake -S . -B build -G Ninja && ninja -C build && build/kc_test
# 交叉编译（测试程序也编，可用 qemu-arm 跑）
cmake -S . -B build-arm -G Ninja -DCMAKE_TOOLCHAIN_FILE=<armhf 工具链>
```

前端里用 `add_subdirectory(<到 chart 的路径> kchart)` 再链接 `kchart`，此时不编测试。

## 验证

2026-12-13，只在 PC 上：

- **x86-64**：`kc_test` 全部通过，覆盖三种预设在直通和预乘两种目标下分块绘制等于整体绘制、框外不改像素、预乘结果颜色不超过 alpha、裁剪区外不改像素、空裁剪和画布外裁剪、最新数据在最左、超范围值压到上沿、缺测处不画、2 像素线宽、`opa` 为 0 时不画。
- **ARM 交叉编译**：`arm-linux-gnueabihf-gcc 13.3`，`-mcpu=cortex-a7 -mfpu=neon-vfpv4`，0 警告。ARM 版 `kc_test` 在 qemu-arm 下全部通过。
- **PC 计时**：单核，Zen 5，卡片玻璃底上画 21 条 220×28 的小曲线加 3 张 600×320 的双线大曲线（比 Home 实际用到的面积大），每次更新约 2.4 ms，其中只画卡片底和边框 0.5 ms。A7 上要以实板为准。
