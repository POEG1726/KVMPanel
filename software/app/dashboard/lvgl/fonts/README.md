# Geist 字体

AI 页和全局默认字体用 Geist / Geist Mono，和 Basalt 网页一致，并补上 Montserrat 缺的 `·`、`—`、`…`、`↑`、`↓`。许可证 SIL OFL 1.1，见 [OFL.txt](OFL.txt)（取自 vercel/geist-font main）。

- 来源：Basalt v0.6.2 发行包自带的 `serve/web/fonts/geist-latin-wght.woff2`（Geist 1.800）和 `geist-mono-latin-wght.woff2`（Geist Mono 1.701），上游 <https://github.com/vercel/geist-font>。
- 转换：fontTools 的 `varLib.instancer` 把可变字体固定到 400 / 500 / 700 字重并存为 TTF，再用 `lv_font_conv` 1.5.3 生成 4 bpp、不压缩的 LVGL 字体。每个 `.c` 头部的 `Opts` 行就是生成参数。
- 字表：常规字号是 ASCII 加 `° · × — … ↑ ↓`；大号数字字体只含要用的字符（56 px：空格 `%,-./0-9k—`；96 px：空格 `,-./0-9k—`；200 px：空格 `-./0-9—`），72 px 粗体只有空格和英文字母，换别的字符会显示不出来。

| 文件 | 字体 | 用途 |
| --- | --- | --- |
| `geist_22` | Geist 400 | 全局默认、图例 |
| `geist_28` | Geist 500 | 额度卡片标题 |
| `geist_40` | Geist 500 | 停机状态的说明、按钮、圆环里的 `%`，加载弹窗的 `in`、`s` |
| `geist_bold_44` | Geist 700 | Basalt 字标 |
| `geist_bold_72` | Geist 700 | 停机状态标题 |
| `geist_mono_24` | Geist Mono 500 | 大写标签、说明行、刻度 |
| `geist_mono_32` | Geist Mono 500 | 状态、模型名、图例和额度百分比、单位 |
| `geist_mono_56` | Geist Mono 500 | slot 解码速度 |
| `geist_mono_96` | Geist Mono 500 | 加载百分比、加载耗时 |
| `geist_mono_200` | Geist Mono 500 | 解码速度 |
