# kdisp：副屏公用显示层

LVGL 和 Qt 两个前端共用的底层，接口见 [`kd.h`](kd.h)。板上走全志 disp2 厂商驱动（内核补丁 0016），PC 上用软件模拟同一套图层，供预览、截图和测试。

## 分层

T113 的显示引擎（DE2）在扫描输出时逐行做图层混合，不占 CPU。画面分两层，背景不由框架画：

| 层 | 通道 | 内容 | 更新 |
|---|---|---|---|
| 背景 | VI 通道 0 层 | E2 设计稿的三团模糊色光，每 8×8 像素一个样点（1080×1920 时 137×242，含一圈边距），XRGB8888 | CPU 每帧解析计算，DE 缩放器放大到全屏 |
| 前景 | UI 通道 0 层 | 框架画的卡片、文字，ARGB8888 全分辨率，透明处露出背景 | 只把框架报告的变化区域拷进后缓冲；横屏界面在这一步转成竖屏 |

- **背景算法**：来自 LVGL 原型的 `bg.c`。模糊后的圆盘用 `0.5·erfc` 直接算，三团光按 screen 混合，漂移按设计稿的 18/22/26 s 缓动往返。卡片下的 `backdrop-filter: blur(14px)` 合进同一个高斯（σ = √(90² + 14²)），由 `kd_bg_glass()` 传入卡片矩形。每帧按「距离平方」给每团光建一张 2048 项的表，样点上不再开平方。画面没变（强度为 0、暂停）时不提交。
- **横竖屏**：屏是竖屏原生 1080×1920。背景直接按屏的方向算，光斑中心在界面坐标里定位后再换算，所以背景每帧都不需要旋转。前景按 `kd_rotation`（界面顺时针转到屏上）在拷贝时按 16×16 分块旋转，只转变化区域。
- **双缓冲**：两层各两块缓冲。提交后等下一次垂直同步，旧缓冲才空出来。每块前景缓冲记着自己还缺哪些变化区域，轮到它时补齐。
- **息屏**：`kd_sleep(true)` 关掉两层，DE 不再读内存；`kd_frame()` 直接返回，什么都不算。醒来时重新提交。

## 板上后端（disp2）

- 缓冲区从 `/dev/dma_heap/system` 分配（Buildroot 工具链的内核头文件早于 5.6，没有 `linux/dma-heap.h`，`disp2.c` 这时用自带的同款定义）。页是零散的，DE 在 IOMMU 后面，会映成一段连续地址。CPU 写之前和写完后各做一次 `DMA_BUF_IOCTL_SYNC`。
- 用 `/dev/disp` 的 `DISP_LAYER_SET_CONFIG2` 按 dma-buf fd 提交，只提交换了缓冲的层。只有背景在动时，8 MiB 的前景不会每帧重新映射。
- 背景层 crop 为 `(1, 1, PW/8, PH/8)`（32.32 定点），screen_win 是全屏，由缩放器放大 8 倍。
- 前景用 UI 通道 0 层，就是 fbdev 给 `/dev/fb0` 用的那一层，kdisp 运行时会替换控制台帧缓冲。
- 帧节奏：每帧提交后调一次 `/dev/fb0` 的 `FBIO_WAITFORVSYNC`。LCD 没启用时这个调用会立即返回，此时改用 55 Hz 定时器，帧循环不会空转。
- 通道号默认背景 0、前景 1，可以用 `KD_DISP_BG_CHANNEL`、`KD_DISP_FG_CHANNEL` 覆盖，等实板确认。

## 构建

```sh
# PC：只有 soft 后端，带测试
cmake -S . -B build -G Ninja && ninja -C build && build/kd_test && build/kd_test --bench
# 板上：需要补丁 0016 headers_install 后的 video/sunxi_display2.h
cmake -S . -B build-arm -G Ninja -DCMAKE_TOOLCHAIN_FILE=<armhf 工具链> -DKD_DISP2_INCLUDE=<含 video/ 的目录>
```

`kd_demo [--seconds N] [--rotation 90] [--shot out.ppm]` 显示背景加三张半透明卡片，卡片里的条每秒变一次，每 5 秒打印帧率和进程 CPU。`KD_BACKEND=soft|disp2` 可以强制选后端。采样间距在编译时用 `-DKD_DS=16` 改成 16 像素，计算量减到四分之一，误差约 0.4 级灰度（8 像素时约 0.1 级）。前提是 DE 缩放器支持 16 倍放大，要上板确认。

## 验证

2026-12-13，只在 PC 上：

- **x86-64 soft 后端**：`kd_test` 全部通过，覆盖四个旋转方向的往返和落点、60 帧随机变化区域下前景缓冲与画布一致、区域合并、背景只取决于时钟、卡片模糊的差异、30 Hz 漂移每帧不超过 2 级、直通和预乘两种 alpha 混合、息屏不计算。`-DKD_DS=16` 也全部通过。
- **ARM 交叉编译**：`arm-linux-gnueabihf-gcc 13.3`，`-mcpu=cortex-a7 -mfpu=neon-vfpv4`，带 disp2 后端 0 警告。ARM 版 `kd_test` 在 qemu-arm 下全部通过。
- **PC 计时**：单核，Zen 5，1080×1920 横屏界面：只算背景每帧 0.27 ms，加 400×200 的卡片变化 0.30 ms，加整屏旋转 0.81 ms。A7 上要慢一二十倍，以实板为准。

**待实板**：
- disp2 的通道号和 zorder；
- VI 层 8 倍放大和小数 crop；
- 预乘标志；
- 同步等待是否真的跟着 TE；
- `kd_demo` 的帧率和 CPU；
- 息屏后 DE 是否不再取数。

## 还没做

- **前端适配**：
  - LVGL：E2 原型（`feat/panel-lvgl-e2` 的 `prototypes/lvgl/x11_out.c`）已接上，DIRECT 模式直接画进 `kd_canvas()`，每个刷新区域报一次变化，截图与原来自己合成的画面一致（数据抖动除外）；主线 LVGL 还走 fbdev；
  - Qt：用 `QQuickRenderControl` 渲染到包着 `kd_canvas()` 的 `QImage`，还没做。
- **G2D**：RGB 拷贝、旋转和混合要等内核那边定下接口，见软件进度。默认开放的 V4L2 前端只能处理 NV12。
- **空闲图层**：剩下 6 层（每通道 3 层）暂时不用。
