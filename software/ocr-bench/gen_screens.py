# SPDX-License-Identifier: GPL-2.0-only
"""Generate deterministic synthetic PC screen captures for the OCR benchmark.

Writes eight PNG scenes plus truth.tsv (file, x, y, w, h, text per drawn
text run) into <outdir>:
  bios_1920x1080.png      dark-blue two-column BIOS setup screen
  dialog_1920x1080.png    light desktop + Windows-style dialog + taskbar
  terminal_1920x1080.png  black background, 4-colour monospace log lines
  dense_1920x1080.png     white page, dense mixed Chinese/English paragraphs
The same four scenes are also rendered natively at 1280x720 (font sizes and
layout scaled by 2/3, not resized). Text heights are 14-28 px at 1080p.

Usage:
    python gen_screens.py <outdir> [--fonts DIR]

Default --fonts is /mnt/c/Windows/Fonts; requires msyh.ttc (Chinese/UI),
consola.ttf (mono), arial.ttf (BIOS-like sans); bold variants optional.
Run with the ocr-venv python (Pillow only). Output is fully deterministic.
"""

import argparse
import os
import random
import sys

from PIL import Image, ImageDraw, ImageFont

SEED = 20261207

# kind -> (regular file, optional bold file)
FONT_FILES = {
    "ui": ("msyh.ttc", "msyhbd.ttc"),
    "mono": ("consola.ttf", "consolab.ttf"),
    "sans": ("arial.ttf", "arialbd.ttf"),
}


def is_cjk(ch):
    o = ord(ch)
    return (
        0x2E80 <= o <= 0x9FFF      # CJK radicals, ideographs, kana block area
        or 0x3000 <= o <= 0x303F   # CJK punctuation
        or 0xF900 <= o <= 0xFAFF   # compatibility ideographs
        or 0xFE30 <= o <= 0xFE4F   # CJK compatibility forms
        or 0xFF00 <= o <= 0xFFEF   # fullwidth forms
    )


def split_runs(s):
    """Split a string into maximal runs of CJK / non-CJK characters."""
    runs = []
    for ch in s:
        if runs and is_cjk(runs[-1][0]) == is_cjk(ch):
            runs[-1] += ch
        else:
            runs.append(ch)
    return runs


class Fonts:
    def __init__(self, font_dir):
        self.dir = font_dir
        self.reg = {}
        self.bold = {}
        missing = []
        for kind, (reg, bold) in FONT_FILES.items():
            p = os.path.join(font_dir, reg)
            if not os.path.isfile(p):
                missing.append(p)
            self.reg[kind] = p
            bp = os.path.join(font_dir, bold)
            self.bold[kind] = bp if os.path.isfile(bp) else p
        if missing:
            sys.exit("ERROR: required font file(s) missing:\n  " + "\n  ".join(missing)
                     + "\nInstall fonts or pass --fonts DIR (default /mnt/c/Windows/Fonts).")
        self._cache = {}

    def path_of(self, kind, bold=False):
        return (self.bold if bold else self.reg)[kind]

    def get(self, kind, size, bold=False):
        key = (kind, size, bold)
        if key not in self._cache:
            self._cache[key] = ImageFont.truetype(self.path_of(kind, bold), size)
        return self._cache[key]


class Screen:
    """Drawing helpers; all coordinates/sizes are given in 1920x1080 base
    units and scaled by self.scale, so scenes render natively at both sizes."""

    def __init__(self, w, h, scale, fonts, name):
        self.w, self.h, self.scale = w, h, scale
        self.fonts = fonts
        self.name = name
        self.img = Image.new("RGB", (w, h))
        self.d = ImageDraw.Draw(self.img)
        self.rows = []  # (x, y, w, h, text) in real pixels

    def px(self, v):
        return int(round(v * self.scale))

    def fill(self, color):
        self.d.rectangle([0, 0, self.w, self.h], fill=color)

    def rect(self, x0, y0, x1, y1, fill=None, outline=None, width=1):
        self.d.rectangle([self.px(x0), self.px(y0), self.px(x1), self.px(y1)],
                         fill=fill, outline=outline, width=max(1, self.px(width)))

    def polygon(self, pts, fill=None, outline=None):
        self.d.polygon([(self.px(x), self.px(y)) for x, y in pts], fill=fill, outline=outline)

    def font_run(self, s, kind, size, bold):
        return self.fonts.get(kind, max(8, self.px(size)), bold)

    def text(self, x, y, s, kind, size, fill, bold=False, anchor="la", truth=True):
        if not s:
            return
        f = self.font_run(s, kind, size, bold)
        x, y = self.px(x), self.px(y)
        bb = self.d.textbbox((x, y), s, font=f, anchor=anchor)
        self.d.text((x, y), s, font=f, fill=fill, anchor=anchor)
        if truth:
            self.rows.append((bb[0], bb[1], bb[2] - bb[0], bb[3] - bb[1], s))

    def mixed(self, x, y, s, size, fill, bold=False, truth=True):
        """Draw a mixed Chinese/English string: CJK runs in the UI font,
        other runs in the sans font. Records one truth row for the line."""
        if not s:
            return
        x, y = float(self.px(x)), float(self.px(y))
        f_sans = self.font_run(s, "sans", size, bold)
        f_ui = self.font_run(s, "ui", size, bold)
        x0 = y0 = 1e9
        x1 = y1 = -1e9
        for run in split_runs(s):
            f = f_ui if is_cjk(run[0]) else f_sans
            bb = self.d.textbbox((x, y), run, font=f)
            self.d.text((x, y), run, font=f, fill=fill)
            x0 = min(x0, bb[0]); y0 = min(y0, bb[1])
            x1 = max(x1, bb[2]); y1 = max(y1, bb[3])
            x += self.d.textlength(run, font=f)
        if truth:
            self.rows.append((int(x0), int(y0), int(x1 - x0), int(y1 - y0), s))

    def measure_mixed(self, s, size, bold=False):
        f_sans = self.font_run(s, "sans", size, bold)
        f_ui = self.font_run(s, "ui", size, bold)
        total = 0.0
        for run in split_runs(s):
            f = f_ui if is_cjk(run[0]) else f_sans
            total += self.d.textlength(run, font=f)
        return total

    def save(self, outdir):
        path = os.path.join(outdir, self.name + ".png")
        self.img.save(path)
        return path


# ---------------------------------------------------------------- scenes

def scene_bios(scr):
    BG = (0, 0, 168)
    BAR = (200, 200, 200)
    WHITE, YELLOW, GRAY, BLACK = (255, 255, 255), (255, 255, 0), (168, 168, 168), (0, 0, 0)
    scr.fill(BG)

    # top title bars
    scr.rect(0, 0, 1920, 30, fill=BAR)
    scr.text(960, 6, "Aptio Setup Utility - Copyright (C) 2026 American Megatrends, Inc.",
             "sans", 22, BLACK, anchor="ma")
    scr.rect(0, 34, 1920, 60, fill=BAR)
    menu = ["Main", "Advanced", "Chipset", "[Boot]", "Security", "Save & Exit"]
    for i, item in enumerate(menu):
        scr.text(int(1920 * (i + 0.5) / 6), 39, item, "sans", 20, BLACK)

    # help bar at bottom
    scr.rect(0, 1016, 1920, 1080, fill=BAR)
    scr.text(10, 1020, "+/-: Change Opt.   Enter: Select   ↑↓: Select Item   ←→: Select Screen"
             "   F9: Optimized Defaults   F10: Save & Exit   ESC: Exit", "sans", 20, BLACK)
    scr.text(10, 1048, "Version R1.2.3   Board: T113-I KVM Panel Rev C   2x Cortex-A7 1.008 GHz"
             "   512 MiB DDR3-552   CMOS RAM: 256 B", "sans", 20, BLACK)

    top = 76
    bottom = 1008
    rx = 1160
    # left panel: system information
    scr.rect(16, top, rx - 16, bottom, outline=WHITE)
    scr.text((rx - 16 + 16) // 2, top + 6, "Boot Configuration", "sans", 20, WHITE, anchor="ma")
    y = top + 42
    lx, rr = 34, 1904
    for label, value in [
        ("System Language", "English"),
        ("System Date", "[Mon 12/07/2026]"),
        ("System Time", "[18:30:42]"),
        ("Access Level", "Administrator"),
        ("CPU Temperature", "+45 C"),
        ("CPU Voltage", "1.312 V"),
        ("CPU Fan Speed", "2140 RPM"),
    ]:
        scr.text(lx, y, label, "sans", 20, WHITE)
        scr.text(rx - 32, y, value, "sans", 20, YELLOW, anchor="ra")
        y += 30
    y += 12
    for line in [
        "This screen sets the system boot order. Use the",
        "cursor keys to select an entry and Enter to open",
        "its device list; +/- changes the priority of the",
        "selected boot option.",
        "CAUTION: a wrong boot order may stop the system",
        "from starting the operating system.",
        "Capture: /dev/video0 1920x1080p60 via HDMI-in",
        "KVM link: USB-C, HID composite, 1000 Hz poll",
    ]:
        scr.text(lx, y, line, "sans", 20, GRAY)
        y += 30

    # right panel: boot option list
    scr.rect(rx, top, 1904, bottom, outline=WHITE)
    scr.text((rx + 1904) // 2, top + 6, "Boot", "sans", 20, WHITE, anchor="ma")
    y = top + 42
    scr.text(rx + 16, y, "Boot Option Priorities", "sans", 20, WHITE)
    y += 30
    for label, value in [
        ("Boot Option #1", "[Windows Boot Manager]"),
        ("Boot Option #2", "[UEFI: NVMe SSD 980 PRO]"),
        ("Boot Option #3", "[UEFI: USB Disk 3.0]"),
        ("Boot Option #4", "[SATA: WDC WD10EZEX]"),
        ("Boot Option #5", "[Disabled]"),
        ("Fast Boot", "[Enabled]"),
        ("Boot Logo Display", "[Enabled]"),
        ("CSM Support", "[Enabled]"),
        ("Launch PXE OpROM", "[Do Not Launch]"),
        ("Launch Storage OpROM", "[Legacy]"),
        ("Network Stack", "[Disabled]"),
        ("Secure Boot", "[Standard]"),
        ("Boot Mode Select", "[UEFI]"),
    ]:
        scr.text(rx + 16, y, label, "sans", 20, WHITE)
        scr.text(rr, y, value, "sans", 20, YELLOW, anchor="ra")
        y += 30


def scene_dialog(scr):
    scr.fill((216, 228, 240))
    scr.rect(0, 392, 1920, 470, fill=(226, 236, 247))
    scr.rect(0, 760, 1920, 880, fill=(206, 220, 236))

    icons = [
        ("回收站", (120, 168, 120)),
        ("此电脑", (90, 130, 190)),
        ("Microsoft Edge", (60, 150, 210)),
        ("控制面板", (150, 120, 190)),
        ("设备管理器", (110, 140, 160)),
        ("KVM 面板", (230, 150, 60)),
        ("终端 Terminal", (70, 70, 80)),
        ("网络", (100, 170, 140)),
    ]
    for i, (label, color) in enumerate(icons):
        ix, iy = 30, 26 + i * 86
        scr.rect(ix + 6, iy, ix + 50, iy + 44, fill=color, outline=(40, 40, 40))
        # white label with a dark shadow so it stays visible on light wallpaper
        # (left-aligned under the icon; centring pushes wide labels off-page)
        scr.text(ix + 3, iy + 51, label, "ui", 16, (70, 70, 70), truth=False)
        scr.text(ix + 2, iy + 50, label, "ui", 16, (255, 255, 255))

    # taskbar
    tb = 1032
    scr.rect(0, tb, 1920, 1080, fill=(32, 48, 64))
    scr.rect(8, tb + 8, 40, tb + 40, outline=(200, 200, 200))
    scr.text(52, tb + 14, "开始", "ui", 16, (235, 235, 235))
    for i, item in enumerate(["搜索", "Microsoft Edge", "设备管理器", "KVM 面板"]):
        scr.mixed(220 + i * 150, tb + 14, item, 16, (220, 220, 220))
    scr.text(1868, tb + 6, "18:30", "ui", 18, (240, 240, 240), anchor="ra")
    scr.text(1868, tb + 27, "2026/12/07", "ui", 16, (200, 200, 200), anchor="ra")

    # dialog box
    dw, dh = 560, 300
    dx, dy = (1920 - dw) // 2, (1080 - dh) // 2 - 40
    scr.rect(dx, dy, dx + dw, dy + dh, fill=(240, 240, 240), outline=(90, 90, 90))
    scr.rect(dx, dy, dx + dw, dy + 32, fill=(0, 120, 215))
    scr.mixed(dx + 10, dy + 6, "设备管理器 - 系统属性", 20, (255, 255, 255), bold=True)
    scr.text(dx + dw - 20, dy + 6, "×", "ui", 20, (255, 255, 255), anchor="ma", truth=False)

    scr.polygon([(dx + 44, dy + 50), (dx + 18, dy + 98), (dx + 70, dy + 98)],
                fill=(255, 196, 0), outline=(120, 90, 0))
    scr.text(dx + 44, dy + 64, "!", "ui", 24, (60, 40, 0), bold=True, anchor="ma", truth=False)

    lines = [
        ("设备管理器检测到新的硬件更改。", (10, 10, 10)),
        ("Device Manager found a hardware change (kvm-hid).", (70, 70, 70)),
        ("是否要重新启动计算机？", (10, 10, 10)),
        ("Unsaved data may be lost (0x8007F003).", (70, 70, 70)),
    ]
    for i, (t, c) in enumerate(lines):
        scr.mixed(dx + 84, dy + 48 + i * 28, t, 18, c)

    bw, bh = 110, 34
    by = dy + dh - bh - 24
    for i, label in enumerate(["确定", "取消"]):
        bx = dx + dw - 2 * bw - 40 + i * (bw + 24)
        scr.rect(bx, by, bx + bw, by + bh, fill=(228, 228, 228), outline=(100, 100, 100))
        scr.mixed(bx + bw // 2, by + bh // 2, label, 16, (20, 20, 20))


TERM_COLORS = {
    "G": (80, 255, 80),    # shell prompts
    "W": (220, 220, 220),  # plain output
    "C": (140, 205, 255),  # kernel log lines
    "Y": (255, 230, 120),  # warnings
}

TERM_LINES = [
    ("G", "root@t113-i:~# dmesg | grep -iE 'cpu|memory|boot|kvm'"),
    ("C", "[    0.000000] Booting Linux on physical CPU 0x0000000000 [0x410fd034]"),
    ("C", "[    0.000000] Linux version 5.10.198 (builder@buildhost) (arm-linux-gnueabi-gcc 10.2.1) #1 SMP Mon Dec 7 09:12:33 CST 2026"),
    ("C", "[    0.000000] CPU: ARMv7 Processor [410fd034] revision 4 (ARMv7), cr=50c5383d"),
    ("C", "[    0.000000] Machine model: T113-i KVM Panel board rev C"),
    ("C", "[    0.000000] Memory: 503124K/524288K available (6144K kernel code, 302K rwdata, 848K rodata)"),
    ("C", "[    0.000000] Kernel command line: console=ttyS0,115200 root=/dev/mmcblk0p2 rootwait rw cma=64M"),
    ("C", "[    0.000000] CPU: Testing write buffer coherency: ok"),
    ("C", "[    0.000000] CPU0: thread -1, cpu 0, socket 0, mpidr 80000000"),
    ("C", "[    0.000000] CPU1: thread -1, cpu 1, socket 0, mpidr 80000001"),
    ("C", "[    0.010234] smp: Bringing up secondary CPUs ... done (2 CPUs online)"),
    ("C", "[    0.123456] clocksource: timer: mask: 0xffffffff max_cycles: 0xffffffff, max_idle_ns: 190895546245 ns"),
    ("C", "[    0.248012] sunxi_iommu 3010000.iommu: device added to group 0"),
    ("C", "[    0.301244] sun20i-mbus 2001000.syscon: DRAM rate 552 MHz, size 512 MiB"),
    ("C", "[    0.552001] mmc0: new high speed SDHC card at address a7f3"),
    ("C", "[    0.701256] mmcblk0: mmc0:a7f3 SD32G 29.8 GiB"),
    ("C", "[    1.024000] VFS: Mounted root (ext4 filesystem) on device 179:2"),
    ("C", "[    1.512087] sunxi-cedarc: ION heap registered, CMA pool 64 MiB"),
    ("C", "[    2.100400] platform 5100000.display-engine: registered /dev/fb0 at 1920x1080"),
    ("C", "[    2.388001] udc-core: bound driver sunxi-musb-hdrc.0.auto"),
    ("C", "[    3.102455] usb0: HOST MAC 4a:11:22:33:44:55"),
    ("C", "[    3.400128] g_ether gadget: Ethernet Gadget, version: Memory May 2020"),
    ("Y", "[    4.778012] WARNING: CPU: 1 PID: 0 at drivers/usb/musb/musb_core.c:978 musb_dma_cleanup+0x12c/0x180"),
    ("Y", "[    4.778020] cpufreq: fall back to conservative governor for CPU0 (no OPP table)"),
    ("C", "[    5.900344] kvmd_capture: loading out-of-tree module taints kernel."),
    ("C", "[    6.120001] kvmd_capture: H264 encoder ready, /dev/video0 1920x1080p60"),
    ("C", "[    7.400567] EXT4-fs (mmcblk0p3): mounted filesystem with ordered data mode"),
    ("C", "[   10.000123] kmodloader: done loading kernel modules from /etc/modules.d/*"),
    ("G", "root@t113-i:~# cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq"),
    ("W", "1008000"),
    ("G", "root@t113-i:~# cat /proc/cpuinfo | grep -E 'processor|model name|BogoMIPS'"),
    ("W", "processor       : 0"),
    ("W", "model name      : ARMv7 Processor rev 5 (v7l)"),
    ("W", "BogoMIPS        : 48.00"),
    ("W", "processor       : 1"),
    ("W", "model name      : ARMv7 Processor rev 5 (v7l)"),
    ("W", "BogoMIPS        : 48.00"),
    ("G", "root@t113-i:~# free -m | head -2"),
    ("W", "              total        used        free      shared  buff/cache   available"),
    ("W", "Mem:            492         118         244           6         130         331"),
    ("G", "root@t113-i:~# stress-ng --cpu 2 --timeout 60 &"),
    ("W", "[1] 4213"),
    ("G", "root@t113-i:~# tail -n 6 /var/log/kvmd/screen.log"),
    ("W", "2026-12-07 18:29:57 INFO  capture: /dev/video0 1920x1080@60 h264 8.2 Mbps"),
    ("Y", "2026-12-07 18:29:58 WARN  dropped 3 frames, cpu0 98% - reduce fps to 30"),
    ("W", "2026-12-07 18:29:59 INFO  ocr queue: 61 lines, avg 412 ms/line on HiFi4"),
    ("W", "2026-12-07 18:30:01 INFO  capture: keyframe forced, idr=0x1f4a"),
]


def scene_terminal(scr):
    scr.fill((8, 8, 8))
    y = 8
    for color_key, line in TERM_LINES:
        scr.text(12, y, line, "mono", 22, TERM_COLORS[color_key])
        y += 22


DENSE_PARAS = [
    "本次测试使用 Allwinner T113-i 开发板，配备两枚 Cortex-A7 处理器，主频 1.0 GHz，内存为 512 MiB DDR3，"
    "没有独立 GPU。OCR 引擎选用 PP-OCRv6 系列模型，许可证为 Apache-2.0，推理框架使用 ONNX Runtime 的静态量化版本，"
    "检测与识别模型均以 ONNX 格式加载，输入尺寸在编译期固定。",
    "The PP-OCRv6 tiny detection model contains about 0.43 M parameters, roughly 1.7 MB in fp32, while the medium "
    "variant needs about 15.5 M parameters. For a 1920x1088 input the DB-style detection network dominates the "
    "compute budget, so the frame is down-scaled before inference whenever the source allows it.",
    "识别流程分为两步：先用 DB 检测网络找出文字框，再把每个框裁剪为高 48 像素的条带送入 CRNN 识别网络。"
    "中文词典共有 6906 类，汉字、英文字母、数字与常用标点都在词典之内，乱码框与噪声行会拉低 CTC 解码的置信度。",
    "Memory is the real constraint on this board: the fp32 detection graph at full resolution needs several "
    "megabytes for activations alone, so the frame is resized to 1280x736 before detection and the arena for "
    "intermediate tensors is pre-allocated once at startup to avoid fragmentation in the 512 MiB DDR.",
    "在 600 MHz 的 HiFi4 DSP 上，每条宽 320 的文本行大约需要几十毫秒；一整屏六十行文本的检测加识别合计在数秒量级。"
    "这个延迟适合 BIOS 设置界面与静态对话框一类画面，但不适合连续滚动的终端输出，后者应改用差分检测。",
    "Font rendering matters for OCR: ClearType subpixel antialiasing adds colour fringes, and hinting at 14 px "
    "shifts glyph stems by whole pixels. We capture raw framebuffer pixels over HDMI-in to avoid these effects "
    "and keep the benchmark inputs free of double compression artefacts.",
    "测试画面包括 BIOS 设置界面、Windows 风格对话框、终端日志与密排中英文段落四种场景，每种都分别生成 1920x1080 与 "
    "1280x720 两个原生尺寸，并附带 truth.tsv 记录每个文本框的坐标、宽高与内容，供检测与识别指标对照使用。",
    "Quantised int8 weights roughly halve the flash footprint of the tiny models, but batch-norm scales, LayerNorm "
    "parameters and biases stay in fp32, which is why the estimated int8 size is not simply a quarter of fp32.",
    "调度上建议双核分工：CPU0 负责网络、采集与看门狗线程，CPU1 专门运行推理线程并绑定 performance 调频策略，"
    "避免 cpufreq 在 conservative 模式下拖长首帧延迟；采集与推理之间用零拷贝 ION 缓冲传递帧数据。",
    "The terminal scene is the easiest case: monospaced Consolas at 18 px, four fixed colours, no colour fringes on "
    "the vertical stems, and predictable box heights of about 19 pixels; the dense bilingual page is the hardest, "
    "since small Chinese glyphs at 14 px have many strokes per box and neighbouring boxes often touch.",
    "检测后处理使用 DB 阈值 0.4 与多边形近似生成文字框，最大候选数限制为 3000；在密排页面上相邻文本框可能粘连，"
    "需要用最小框高 3 像素与宽高比守卫来剔除合并候选，避免一整段文字被当作一个框送入识别网络。",
    "Box post-processing applies a DB threshold of 0.4 and polygon approximation with an unclip ratio of 1.5; on "
    "dense pages neighbouring boxes can touch, so a minimum box height and an aspect-ratio guard keep stray "
    "candidates out of the recognition queue and keep the per-frame box count near the expected sixty.",
]


def tokenize(s):
    """CJK characters are single tokens; latin words (with trailing space) are tokens."""
    toks, cur = [], ""
    for ch in s:
        if is_cjk(ch):
            if cur:
                toks.append(cur)
                cur = ""
            toks.append(ch)
        else:
            cur += ch
            if ch == " ":
                toks.append(cur)
                cur = ""
    if cur:
        toks.append(cur)
    return toks


def scene_dense(scr):
    """Two dense columns of mixed Chinese/English paragraphs, ~60 lines."""
    rng = random.Random(SEED ^ 0xD05E)
    scr.fill((255, 255, 255))
    scr.mixed(960, 24, "PP-OCRv6 资源对比测试说明 (OCR Resource Comparison Notes)",
              22, (10, 10, 10), bold=True)
    pi = 0
    total = 0
    for cl, cr in ((90, 890), (990, 1790)):
        y = 76
        n = 0
        while n < 30 and y < 1004:
            para = DENSE_PARAS[pi % len(DENSE_PARAS)]
            size = rng.choice((14, 15, 16, 17, 18))
            line, lines = "", []
            for tok in tokenize(para):
                # measure_mixed returns real-pixel width, so compare against
                # the column width in real pixels too
                if line and scr.measure_mixed(line + tok, size) > scr.px(cr - cl):
                    lines.append(line.strip())
                    line = tok
                else:
                    line += tok
            if line.strip():
                lines.append(line.strip())
            for ln in lines:
                if n >= 30:
                    break
                scr.mixed(cl, y, ln, size, (20, 20, 20))
                y += round(size * 1.55)
                n += 1
                total += 1
            y += 5
            pi += 1
    return total


SCENES = {
    "bios": scene_bios,
    "dialog": scene_dialog,
    "terminal": scene_terminal,
    "dense": scene_dense,
}
RESOLUTIONS = [(1920, 1080, 1.0), (1280, 720, 2.0 / 3.0)]


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[1])
    ap.add_argument("outdir")
    ap.add_argument("--fonts", default="/mnt/c/Windows/Fonts")
    args = ap.parse_args()

    random.seed(SEED)
    fonts = Fonts(args.fonts)
    for kind, reg in FONT_FILES.items():
        print("font %-4s: %s" % (kind, fonts.path_of(kind)), file=sys.stderr)
        if fonts.path_of(kind, True) != fonts.path_of(kind):
            print("font %-4s: %s (bold)" % (kind, fonts.path_of(kind, True)), file=sys.stderr)

    os.makedirs(args.outdir, exist_ok=True)
    truth = []
    for key, fn in SCENES.items():
        for w, h, scale in RESOLUTIONS:
            name = "%s_%dx%d" % (key, w, h)
            scr = Screen(w, h, scale, fonts, name)
            fn(scr)
            path = scr.save(args.outdir)
            for x, y, tw, th, text in scr.rows:
                truth.append((name + ".png", x, y, tw, th, text))
            print("wrote %s (%d text rows)" % (path, len(scr.rows)))

    tsv = os.path.join(args.outdir, "truth.tsv")
    with open(tsv, "w", newline="", encoding="utf-8") as f:
        f.write("file\tx\ty\tw\th\ttext\n")
        for row in truth:
            text = row[5].replace("\t", " ").replace("\n", " ")
            f.write("%s\t%d\t%d\t%d\t%d\t%s\n" % (row[0], row[1], row[2], row[3], row[4], text))
    print("wrote %s (%d rows)" % (tsv, len(truth)))


if __name__ == "__main__":
    main()
