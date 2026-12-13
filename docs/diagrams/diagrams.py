"""Architecture diagrams for the READMEs, drawn as hand-placed SVG.

    python docs/diagrams/diagrams.py

writes hardware, software and audio diagrams in English (*.svg) and Chinese (*.zh.svg) next to this
file. Coordinates are laid out by hand on a 1600 px wide canvas; edit the tables in each diagram.
"""
import math
import pathlib

OUT = pathlib.Path(__file__).resolve().parent
LANG = 'en'

SANS = "Inter, 'Segoe UI', 'Helvetica Neue', Arial, 'PingFang SC', 'Microsoft YaHei', 'Noto Sans CJK SC', sans-serif"
MONO = ("'JetBrains Mono', 'SF Mono', 'Cascadia Mono', Consolas, Menlo, 'PingFang SC', 'Microsoft YaHei', "
        "monospace")
BG = '#0a0f1c'
INK, MUTE, FAINT = '#e6edf7', '#8d9bb3', '#5d6b84'
WIRE = dict(video='#a78bfa', usb='#2dd4bf', ctrl='#fbbf24', net='#38bdf8', disp='#818cf8', audio='#f472b6',
            power='#fb7185', data='#94a3b8')


def T(en, zh):
    return zh if LANG == 'zh' else en


def esc(s):
    return str(s).replace('&', '&amp;').replace('<', '&lt;').replace('>', '&gt;')


def text_width(s, size, mono=False):
    w = 0.0
    for ch in s:
        if ord(ch) > 0x2e80:
            w += size
        else:
            w += size * (0.6 if mono else 0.56)
    return w


class Svg:
    def __init__(self, w, h):
        self.w, self.h = w, h
        self.layers = {k: [] for k in ('bg', 'panel', 'wire', 'card', 'label')}

    def add(self, layer, s):
        self.layers[layer].append(s)

    def text(self, x, y, s, size=14, fill=INK, weight=400, anchor='start', mono=False, spacing=0, layer='card',
             halo=False, rotate=None):
        attrs = [f'x="{x:.1f}"', f'y="{y:.1f}"', f'font-size="{size}"', f'fill="{fill}"',
                 f'font-family="{MONO if mono else SANS}"']
        if weight != 400:
            attrs.append(f'font-weight="{weight}"')
        if anchor != 'start':
            attrs.append(f'text-anchor="{anchor}"')
        if spacing:
            attrs.append(f'letter-spacing="{spacing}"')
        if halo:
            attrs.append(f'stroke="{BG}" stroke-width="5" stroke-linejoin="round" paint-order="stroke"')
        if rotate is not None:
            attrs.append(f'transform="rotate({rotate} {x:.1f} {y:.1f})"')
        self.add(layer, f'<text {" ".join(attrs)}>{esc(s)}</text>')

    def render(self):
        markers = ''.join(
            f'<marker id="a-{k}" viewBox="0 0 10 10" refX="9" refY="5" markerWidth="9" markerHeight="9" '
            f'markerUnits="userSpaceOnUse" orient="auto-start-reverse"><path d="M0,0 L10,5 L0,10 L2.6,5 z" '
            f'fill="{c}"/></marker>' for k, c in WIRE.items())
        defs = f'''<defs>
<radialGradient id="glowA" cx="0" cy="0" r="1" gradientUnits="userSpaceOnUse" gradientTransform="translate({self.w * 0.18:.0f} {self.h * 0.12:.0f}) scale({self.w * 0.55:.0f} {self.h * 0.6:.0f})"><stop offset="0" stop-color="#14b8a6" stop-opacity="0.20"/><stop offset="1" stop-color="#14b8a6" stop-opacity="0"/></radialGradient>
<radialGradient id="glowB" cx="0" cy="0" r="1" gradientUnits="userSpaceOnUse" gradientTransform="translate({self.w * 0.86:.0f} {self.h * 0.92:.0f}) scale({self.w * 0.55:.0f} {self.h * 0.7:.0f})"><stop offset="0" stop-color="#8b5cf6" stop-opacity="0.22"/><stop offset="1" stop-color="#8b5cf6" stop-opacity="0"/></radialGradient>
<radialGradient id="glowC" cx="0" cy="0" r="1" gradientUnits="userSpaceOnUse" gradientTransform="translate({self.w * 0.62:.0f} {self.h * 0.42:.0f}) scale({self.w * 0.3:.0f} {self.h * 0.35:.0f})"><stop offset="0" stop-color="#3b82f6" stop-opacity="0.10"/><stop offset="1" stop-color="#3b82f6" stop-opacity="0"/></radialGradient>
<linearGradient id="card" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="#ffffff" stop-opacity="0.075"/><stop offset="1" stop-color="#ffffff" stop-opacity="0.03"/></linearGradient>
<linearGradient id="chipEdge" x1="0" y1="0" x2="1" y2="1"><stop offset="0" stop-color="#5eead4"/><stop offset="0.5" stop-color="#818cf8"/><stop offset="1" stop-color="#c084fc"/></linearGradient>
<linearGradient id="chipFill" x1="0" y1="0" x2="1" y2="1"><stop offset="0" stop-color="#132036"/><stop offset="1" stop-color="#1a1533"/></linearGradient>
<linearGradient id="cap" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="#ff9a52"/><stop offset="1" stop-color="#e5702a"/></linearGradient>
<pattern id="dots" width="24" height="24" patternUnits="userSpaceOnUse"><circle cx="1.5" cy="1.5" r="1.1" fill="#ffffff" fill-opacity="0.045"/></pattern>
<filter id="shadow" x="-10%" y="-10%" width="120%" height="130%"><feDropShadow dx="0" dy="6" stdDeviation="9" flood-color="#000000" flood-opacity="0.35"/></filter>
<filter id="soft" x="-50%" y="-50%" width="200%" height="200%"><feGaussianBlur stdDeviation="6"/></filter>
{markers}
</defs>'''
        bg = (f'<rect width="{self.w}" height="{self.h}" rx="28" fill="{BG}"/>'
              f'<rect width="{self.w}" height="{self.h}" rx="28" fill="url(#glowA)"/>'
              f'<rect width="{self.w}" height="{self.h}" rx="28" fill="url(#glowB)"/>'
              f'<rect width="{self.w}" height="{self.h}" rx="28" fill="url(#glowC)"/>'
              f'<rect width="{self.w}" height="{self.h}" rx="28" fill="url(#dots)"/>'
              f'<rect x="0.5" y="0.5" width="{self.w - 1}" height="{self.h - 1}" rx="27.5" fill="none" '
              f'stroke="#ffffff" stroke-opacity="0.08"/>')
        body = '\n'.join('\n'.join(self.layers[k]) for k in self.layers)
        return (f'<svg xmlns="http://www.w3.org/2000/svg" width="{self.w}" height="{self.h}" '
                f'viewBox="0 0 {self.w} {self.h}" role="img">\n{defs}\n{bg}\n{body}\n</svg>\n')


def rpath(pts, r=12):
    d = f'M{pts[0][0]:.1f},{pts[0][1]:.1f}'
    for i in range(1, len(pts) - 1):
        (x0, y0), (x1, y1), (x2, y2) = pts[i - 1], pts[i], pts[i + 1]
        l1, l2 = math.hypot(x1 - x0, y1 - y0), math.hypot(x2 - x1, y2 - y1)
        rr = min(r, l1 / 2, l2 / 2)
        ax, ay = x1 - (x1 - x0) / l1 * rr, y1 - (y1 - y0) / l1 * rr
        bx, by = x1 + (x2 - x1) / l2 * rr, y1 + (y2 - y1) / l2 * rr
        d += f' L{ax:.1f},{ay:.1f} Q{x1:.1f},{y1:.1f} {bx:.1f},{by:.1f}'
    return d + f' L{pts[-1][0]:.1f},{pts[-1][1]:.1f}'


def wire(svg, pts, kind, label=None, at=None, arrows='end', dashed=False, rotate=None, anchor='middle'):
    c = WIRE[kind]
    d = rpath(pts)
    svg.add('wire', f'<path d="{d}" fill="none" stroke="{c}" stroke-opacity="0.18" stroke-width="7" '
                    f'stroke-linecap="round" stroke-linejoin="round"/>')
    extra = ''
    if arrows in ('end', 'both'):
        extra += f' marker-end="url(#a-{kind})"'
    if arrows in ('start', 'both'):
        extra += f' marker-start="url(#a-{kind})"'
    dash = ' stroke-dasharray="5 6"' if dashed else ''
    svg.add('wire', f'<path d="{d}" fill="none" stroke="{c}" stroke-width="2" stroke-linecap="round" '
                    f'stroke-linejoin="round"{dash}{extra}/>')
    if label:
        x, y = at
        svg.text(x, y, label, size=12, fill=c, mono=True, anchor=anchor, layer='label', rotate=rotate)


def panel(svg, x, y, w, h, label, accent='#5eead4'):
    svg.add('panel', f'<rect x="{x}" y="{y}" width="{w}" height="{h}" rx="22" fill="#ffffff" fill-opacity="0.018" '
                     f'stroke="#94a3b8" stroke-opacity="0.20" stroke-dasharray="2 5" stroke-linecap="round"/>')
    svg.add('panel', f'<circle cx="{x + 26}" cy="{y + 22}" r="3.5" fill="{accent}"/>')
    svg.text(x + 36, y + 26, label, size=11, fill=accent, mono=True, spacing=2, weight=600, layer='panel')


def card(svg, x, y, w, h, title, lines=(), accent=None, tag=None, size=17, pad=18, top=None):
    svg.add('card', f'<g filter="url(#shadow)"><rect x="{x}" y="{y}" width="{w}" height="{h}" rx="14" '
                    f'fill="url(#card)" stroke="#ffffff" stroke-opacity="0.11"/></g>')
    svg.add('card', f'<rect x="{x}" y="{y}" width="{w}" height="{h}" rx="14" fill="#0d1526" fill-opacity="0.55"/>')
    ty = top if top is not None else y + h / 2 - (len(lines) * 18) / 2 + size * 0.35
    svg.text(x + pad, ty, title, size=size, weight=600)
    for i, line in enumerate(lines):
        svg.text(x + pad, ty + 21 + i * 18, line, size=13, fill=MUTE)
    if tag:
        svg.text(x + w - 14, y + 22, tag, size=11, fill=FAINT, anchor='end', mono=True)


def inner(svg, x, y, w, h, title, sub=None, fill_opacity=0.04):
    svg.add('card', f'<rect x="{x}" y="{y}" width="{w}" height="{h}" rx="10" fill="#ffffff" '
                    f'fill-opacity="{fill_opacity}" stroke="#ffffff" stroke-opacity="0.08"/>')
    if sub:
        svg.text(x + 14, y + h / 2 - 2, title, size=14, weight=600)
        svg.text(x + 14, y + h / 2 + 15, sub, size=12, fill=MUTE)
    else:
        svg.text(x + 14, y + h / 2 + 5, title, size=14, weight=600)


def header(svg, eyebrow, title, sub, legend):
    svg.text(48, 62, eyebrow, size=12, fill='#5eead4', mono=True, spacing=3, weight=600)
    svg.text(46, 98, title, size=32, weight=700, spacing=-0.5)
    svg.text(48, 124, sub, size=14, fill=MUTE)
    x = svg.w - 48
    for kind, name in reversed(legend):
        tw = text_width(name, 12)
        x -= tw
        svg.text(x, 66, name, size=12, fill=MUTE)
        x -= 30
        svg.add('card', f'<line x1="{x}" y1="62" x2="{x + 22}" y2="62" stroke="{WIRE[kind]}" stroke-width="2.5" '
                        f'stroke-linecap="round"/>')
        x -= 18


def chip(svg, x, y, w, h):
    pins = []
    for i in range(int((w - 40) / 18) + 1):
        px = x + 20 + i * 18
        pins.append(f'<rect x="{px - 1.5:.1f}" y="{y - 9}" width="3" height="7" rx="1"/>')
        pins.append(f'<rect x="{px - 1.5:.1f}" y="{y + h + 2}" width="3" height="7" rx="1"/>')
    for i in range(int((h - 40) / 18) + 1):
        py = y + 20 + i * 18
        pins.append(f'<rect x="{x - 9}" y="{py - 1.5:.1f}" width="7" height="3" rx="1"/>')
        pins.append(f'<rect x="{x + w + 2}" y="{py - 1.5:.1f}" width="7" height="3" rx="1"/>')
    svg.add('card', f'<g fill="#94a3b8" fill-opacity="0.35">{"".join(pins)}</g>')
    svg.add('card', f'<rect x="{x - 6}" y="{y - 6}" width="{w + 12}" height="{h + 12}" rx="24" fill="url(#chipEdge)" '
                    f'opacity="0.35" filter="url(#soft)"/>')
    svg.add('card', f'<rect x="{x}" y="{y}" width="{w}" height="{h}" rx="20" fill="url(#chipFill)" '
                    f'stroke="url(#chipEdge)" stroke-width="1.6"/>')
    svg.add('card', f'<circle cx="{x + 18}" cy="{y + 18}" r="4" fill="none" stroke="#ffffff" stroke-opacity="0.25"/>')


# ---------------------------------------------------------------------------------------------------------------
def hardware():
    s = Svg(1600, 1000)
    header(s, T('KVMPANEL · HARDWARE', 'KVMPANEL · 硬件'), T('Hardware architecture', '硬件架构'),
           T('Core board and key board, PCB2 netlist of 2026-12-09', 'Core 主板和 Key 按键板，按 2026-12-09 PCB2 网表'),
           [('video', T('Video', '视频')), ('usb', 'USB'), ('ctrl', T('Control', '控制')), ('net', T('Network', '网络')),
            ('disp', T('Display', '显示')), ('audio', T('Audio', '音频')), ('power', T('Power', '电源'))])

    # PC
    card(s, 40, 160, 250, 790, T('PC', '电脑'), [T('Motherboard · Windows', '主板 · Windows')], top=196)
    inner(s, 56, 280, 218, 44, T('HDMI out', 'HDMI 输出'))
    inner(s, 56, 388, 218, 44, T('USB 2.0 port · 5 V', 'USB 2.0 接口 · 5 V'))
    inner(s, 56, 484, 218, 44, T('Front-panel header', '前面板插针'))
    inner(s, 56, 600, 218, 150, '', fill_opacity=0.03)
    s.text(70, 630, T('KVMPanel host app', 'KVMPanel 上位机'), size=14, weight=600)
    for i, line in enumerate([T('Sensors, media, AI quota', '传感器、媒体、AI 配额'),
                              T('→ vendor HID to the board', '→ 厂商 HID 发给板子'),
                              T('Mic settings, USB updates', '麦克风设置、USB 升级')]):
        s.text(70, 656 + i * 22, line, size=12.5, fill=MUTE)
    inner(s, 56, 770, 218, 160, '', fill_opacity=0.03)
    s.text(70, 800, T('Windows sees', 'Windows 看到'), size=14, weight=600)
    for i, line in enumerate([T('Keyboard · mouse', '键盘 · 鼠标'), T('Disks · network', '磁盘 · 网卡'),
                              T('USB microphone', 'USB 麦克风'), T('Serial · vendor HID', '串口 · 厂商 HID')]):
        s.text(70, 826 + i * 22, line, size=12.5, fill=MUTE)

    # Core board
    panel(s, 340, 160, 910, 545, T('CORE BOARD', 'CORE 主板'))
    card(s, 370, 264, 180, 76, 'LT8619C', [T('HDMI receiver', 'HDMI 接收')], tag='U11')
    card(s, 370, 468, 180, 76, T('Front-panel I/O', '前面板接口'), [T('2 × photo-MOS · LED in', '2 × 光 MOS · 电源灯')])
    card(s, 640, 196, 150, 60, 'DDR3', ['512 MB'], size=15, pad=16)
    card(s, 810, 196, 150, 60, 'microSD', [T('system · data', '系统 · 数据')], size=15, pad=16)
    chip(s, 620, 290, 340, 270)
    s.text(650, 330, 'ALLWINNER', size=11, fill='#5eead4', mono=True, spacing=3, weight=600)
    s.text(648, 370, 'T113-i', size=36, weight=700, spacing=-0.5)
    for i, (t, sub) in enumerate([('Cortex-A7 ×2', 'Linux 6.18'), ('C906', 'RISC-V'), ('HiFi4', T('DSP · 600 MHz', 'DSP · 600 MHz'))]):
        tx = 648 + i * 100
        s.add('card', f'<rect x="{tx}" y="392" width="92" height="62" rx="10" fill="#ffffff" fill-opacity="0.05" '
                      f'stroke="#ffffff" stroke-opacity="0.10"/>')
        s.text(tx + 10, 418, t, size=12.5, weight=600)
        s.text(tx + 10, 438, sub, size=11, fill=MUTE)
    s.text(648, 488, 'CSI · DSI · DMIC · GPADC', size=11.5, fill=FAINT, mono=True)
    s.text(648, 508, T('USB0 OTG · USB1 host · RGMII', 'USB0 OTG · USB1 主机 · RGMII'), size=11.5, fill=FAINT, mono=True)
    card(s, 1036, 354, 174, 66, 'RTL8211F', [T('Gigabit PHY', '千兆 PHY')], size=15)
    card(s, 1036, 436, 174, 66, 'CH343P', [T('USB serial console', 'USB 调试串口')], size=15)
    card(s, 1036, 518, 174, 66, T('USB-A', 'USB-A'), [T('host port', '主机口')], size=15)
    card(s, 760, 610, 180, 76, 'STC8G1K08A', [T('power MCU', '电源管理 MCU')], size=15, tag='U9')
    card(s, 1036, 610, 174, 76, 'TPS2116', [T('5 V from PC or aux', '5 V：电脑或辅助口')], size=15, tag='U7')

    # Key board
    panel(s, 340, 740, 910, 210, T('KEY BOARD', 'KEY 按键板'), accent='#f472b6')
    card(s, 370, 784, 420, 146, T('Mic array', '麦克风阵列'), [T('4 × ICS-41351 PDM', '4 × ICS-41351 PDM')], top=820)
    mics = [('U1', 2.668, 1.779), ('U13', 24.215, 13.209), ('U2', 45.762, 13.209), ('U3', 67.309, 1.779)]
    ox, oy, k = 560, 912, 2.6
    s.add('card', f'<rect x="{ox - 14}" y="{oy - 13.2 * k - 16}" width="{64.6 * k + 58:.0f}" height="{13.2 * k + 32:.0f}" '
                  f'rx="8" fill="#f472b6" fill-opacity="0.05" stroke="#f472b6" stroke-opacity="0.25"/>')
    for name, mx, my in mics:
        cx, cy = ox + (mx - 2.668) * k, oy - (my - 1.779) * k
        s.add('card', f'<circle cx="{cx:.1f}" cy="{cy:.1f}" r="9" fill="#f472b6" fill-opacity="0.15"/>'
                      f'<circle cx="{cx:.1f}" cy="{cy:.1f}" r="4" fill="#f472b6"/>')
        s.text(cx + 12, cy + 4, name, size=10.5, fill=MUTE, mono=True)
    s.text(388, 878, T('64.6 mm span', '跨度 64.6 mm'), size=12, fill=MUTE)
    s.text(388, 898, T('beamformed on HiFi4', '在 HiFi4 上做波束'), size=12, fill=MUTE)
    card(s, 820, 784, 390, 146, T('Case keys', '机箱按键'), [T('up · down · OK on a ladder; power, reset', '分压的上、下、确认；电源、复位')], top=820)
    for i, name in enumerate(['▲', '▼', 'OK', 'PWR', 'RST']):
        kx = 842 + i * 70
        s.add('card', f'<rect x="{kx}" y="872" width="44" height="28" rx="8" fill="url(#cap)"/>'
                      f'<rect x="{kx + 4}" y="874" width="36" height="8" rx="4" fill="#ffffff" fill-opacity="0.25"/>')
        s.text(kx + 22, 918, name, size=10.5, fill=MUTE, mono=True, anchor='middle')
    s.add('card', f'<line x1="1050" y1="866" x2="1050" y2="922" stroke="#ffffff" stroke-opacity="0.12"/>')

    # wires
    wire(s, [(274, 302), (370, 302)], 'video', 'HDMI', (322, 294))
    wire(s, [(550, 302), (620, 302)], 'video', 'CSI', (585, 294))
    wire(s, [(274, 410), (620, 410)], 'usb', T('USB0 gadget', 'USB0 gadget'), (447, 402), arrows='both')
    wire(s, [(620, 506), (550, 506)], 'ctrl', 'GPIO', (585, 498), arrows='both')
    wire(s, [(370, 506), (274, 506)], 'ctrl', T('PWR·RST·LED', '电源·复位·灯'), (322, 498), arrows='both')
    wire(s, [(715, 256), (715, 290)], 'data', arrows='both')
    wire(s, [(885, 256), (885, 290)], 'data', arrows='both')
    wire(s, [(960, 316), (1290, 316)], 'disp', T('MIPI DSI ×4 · I²C touch', 'MIPI DSI ×4 · I²C 触摸'), (1110, 307))
    wire(s, [(960, 387), (1036, 387)], 'net', 'RGMII', (999, 379), arrows='both')
    wire(s, [(960, 469), (1036, 469)], 'usb', 'UART0', (999, 461))
    wire(s, [(960, 551), (1036, 551)], 'usb', 'USB1', (999, 543), arrows='both')
    wire(s, [(1210, 387), (1290, 387)], 'net', 'RJ45', (1250, 379), arrows='both')
    wire(s, [(1210, 469), (1290, 469)], 'usb', 'USB', (1250, 461), arrows='both')
    wire(s, [(1210, 551), (1290, 551)], 'usb', 'USB-A', (1250, 543), arrows='both')
    wire(s, [(850, 610), (850, 560)], 'ctrl', T('UART2 · rails · reset', 'UART2 · 电源轨 · 复位'), (860, 590),
         arrows='both', anchor='start')
    wire(s, [(1036, 648), (940, 648)], 'power', '5 V', (988, 640))
    wire(s, [(650, 784), (650, 560)], 'audio', T('PDM ×2', 'PDM ×2'), (642, 680), anchor='end')
    wire(s, [(840, 784), (840, 724), (710, 724), (710, 560)], 'ctrl', 'GPADC0', (775, 716))
    wire(s, [(910, 784), (910, 686)], 'ctrl', 'KEY_ADC', (920, 760), anchor='start')

    # right column
    card(s, 1290, 196, 270, 140, T('Display', '显示屏'), ['1080 × 1920 MIPI DSI', T('TD4322 · touch', 'TD4322 · 触摸')],
         top=232)
    s.add('card', '<rect x="1506" y="214" width="34" height="58" rx="6" fill="none" stroke="#818cf8" stroke-opacity="0.8"/>'
                  '<rect x="1510" y="220" width="26" height="46" rx="3" fill="#818cf8" fill-opacity="0.25"/>')
    card(s, 1290, 360, 270, 56, T('LAN', '局域网'), ['1000BASE-T'], size=15, top=383)
    card(s, 1290, 442, 270, 56, T('Debug PC', '调试电脑'), [T('serial console', '串口控制台')], size=15, top=465)
    card(s, 1290, 524, 270, 56, T('USB devices', 'USB 设备'), [T('drives, adapters', 'U 盘、转接器')], size=15, top=547)
    card(s, 1290, 610, 270, 76, T('Aux 5 V', '辅助 5 V'), [T('USB2 debug port', 'USB2 调试口')], size=15, top=640)
    wire(s, [(1290, 648), (1210, 648)], 'power', '5 V', (1250, 640))
    card(s, 1290, 784, 270, 146, T('Not populated', '未贴'), [T('4 × WS2812B footprints', '4 颗 WS2812B 焊盘'),
                                                            T('Core U6 reference mic', 'Core U6 参考麦'),
                                                            T('(swap for Key U1)', '（与 Key U1 二选一）')], size=15,
         top=820)
    return s


def chipcell(svg, x, y, w, h, title, sub, colour):
    svg.add('card', f'<rect x="{x}" y="{y}" width="{w}" height="{h}" rx="10" fill="#ffffff" fill-opacity="0.045" '
                    f'stroke="#ffffff" stroke-opacity="0.09"/>')
    svg.add('card', f'<circle cx="{x + 16}" cy="{y + h / 2 - 8:.1f}" r="4" fill="{colour}"/>')
    svg.text(x + 28, y + h / 2 - 3, title, size=13.5, weight=600)
    svg.text(x + 16, y + h / 2 + 15, sub, size=11.5, fill=MUTE)


def software():
    s = Svg(1600, 1000)
    header(s, T('KVMPANEL · SOFTWARE', 'KVMPANEL · 软件'), T('Software architecture', '软件架构'),
           T('One Rust backend on the A7 cores, a separate dashboard process and firmware on the C906, HiFi4 and STC8',
             'A7 上一个 Rust 后端，副屏单独一个进程，C906、HiFi4 和 STC8 上各有固件'),
           [('net', 'HTTP'), ('usb', 'USB'), ('disp', T('Local IPC', '本地进程间')), ('audio', T('Audio', '音频')),
            ('ctrl', T('Serial', '串口'))])

    # clients
    card(s, 40, 180, 270, 110, T('Web browser', '浏览器'), [T('React web UI', 'React 网页'),
                                                            T('console + board settings', '远程控制台 + 板子设置')])
    card(s, 40, 320, 270, 110, T('AI agent', 'AI 代理'), [T('MCP client', 'MCP 客户端'),
                                                         T('screens, keys, mouse, power', '截图、键鼠、电源')])
    card(s, 40, 470, 270, 470, T('Windows PC', 'Windows 电脑'), [T('C# · .NET 10', 'C# · .NET 10')], top=506)
    inner(s, 56, 548, 238, 58, 'KVMPanel.Host.exe', T('tray · sensors · USB link', '托盘 · 传感器 · USB 链路'))
    inner(s, 56, 652, 238, 58, 'KVMPanel.App.exe', T('WinUI 3 settings window', 'WinUI 3 设置窗口'))
    wire(s, [(175, 606), (175, 652)], 'disp', T('named pipe', '命名管道'), (185, 633), arrows='both', anchor='start')
    inner(s, 56, 744, 238, 82, '', fill_opacity=0.03)
    s.text(70, 770, T('Seen as USB devices', '看到的 USB 设备'), size=13.5, weight=600)
    s.text(70, 792, T('keyboard · mouse · disks', '键盘 · 鼠标 · 磁盘'), size=12, fill=MUTE)
    s.text(70, 811, T('network · serial', '网卡 · 串口'), size=12, fill=MUTE)
    inner(s, 56, 840, 238, 82, '', fill_opacity=0.03)
    s.text(70, 866, T('USB microphone', 'USB 麦克风'), size=13.5, weight=600)
    s.text(70, 888, T('meetings, dictation,', '会议、语音输入、'), size=12, fill=MUTE)
    s.text(70, 907, T('Whisper', 'Whisper'), size=12, fill=MUTE)

    # board
    panel(s, 400, 160, 790, 790, T('T113-i · DEBIAN 13', 'T113-i · DEBIAN 13'))
    card(s, 440, 200, 430, 560, 'kvmd', [T('Rust · axum · tokio', 'Rust · axum · tokio')], accent='#5eead4', top=240,
         size=26)
    s.text(852, 230, T('one process', '单进程'), size=11, fill=FAINT, mono=True, anchor='end')
    cells = [
        (T('Video', '视频'), T('V4L2 capture → MJPEG', 'V4L2 采集 → MJPEG'), 'video'),
        ('HID', T('keyboard · abs/rel mouse', '键盘 · 绝对/相对鼠标'), 'usb'),
        (T('USB gadget', 'USB gadget'), T('configfs functions', 'configfs 功能组合'), 'usb'),
        (T('Media', '介质'), T('images · shared disk', '镜像 · 共享盘'), 'usb'),
        (T('Files', '文件'), T('manager · downloads', '管理 · URL 下载'), 'net'),
        (T('Terminal', '终端'), T('web shell · serial', '网页终端 · 串口'), 'net'),
        (T('Config', '配置'), T('shared with dashboard', '与副屏共用'), 'disp'),
        (T('Updates', '升级'), T('app · A/B system', '应用 · A/B 系统'), 'net'),
        (T('MCP server', 'MCP 服务'), T('scoped keys · audit', '权限密钥 · 审计'), 'net'),
        (T('Companion', '伴随链路'), T('telemetry · cards · RPC', '遥测 · 卡片 · RPC'), 'usb'),
        (T('Audio bridge', '音频桥'), T('DMIC → HiFi4 → UAC2', 'DMIC → HiFi4 → UAC2'), 'audio'),
        (T('Power', '电源'), T('relays · LED · keys', '继电器 · 电源灯 · 按键'), 'ctrl'),
    ]
    for i, (t, sub, kind) in enumerate(cells):
        chipcell(s, 462 + (i % 2) * 200, 288 + (i // 2) * 76, 188, 64, t, sub, WIRE[kind])

    card(s, 960, 200, 200, 200, T('Dashboard', '副屏'), ['C · LVGL 9', T('framebuffer', 'framebuffer')], accent='#818cf8',
         top=236)
    for i, page in enumerate([T('Home · AI · Apps', 'Home · AI · Apps'), T('Media · Settings', 'Media · Settings')]):
        s.text(978, 336 + i * 20, page, size=12, fill=FAINT, mono=True)
    card(s, 960, 440, 200, 190, T('HiFi4 DSP', 'HiFi4 DSP'), [T('mic array', '麦克风阵列'), T('direction · MVDR', '方向跟踪 · MVDR'),
                                                              T('post-filter · GTCRN', '后滤波 · GTCRN')], accent='#f472b6',
         top=478)
    card(s, 960, 664, 200, 96, 'C906', [T('bring-up firmware', '调试固件')], accent='#94a3b8')
    wire(s, [(870, 300), (960, 300)], 'disp', T('panel socket', 'panel socket'), (915, 291), arrows='both')
    wire(s, [(870, 535), (960, 535)], 'audio', 'RPMsg', (915, 526), arrows='both')
    wire(s, [(870, 712), (960, 712)], 'data', 'RPMsg', (915, 703), arrows='both', dashed=True)

    # kernel strip
    s.add('card', '<rect x="440" y="800" width="720" height="120" rx="14" fill="#ffffff" fill-opacity="0.03" '
                  'stroke="#ffffff" stroke-opacity="0.09"/>')
    s.text(458, 830, T('Linux 6.18 · board device tree and patches', 'Linux 6.18 · 板级设备树和补丁'), size=14, weight=600)
    drivers = ['V4L2 CSI', 'USB gadget', 'ALSA DMIC', 'DRM DSI', 'remoteproc', 'GPADC · GPIO']
    x = 458
    for d in drivers:
        w = text_width(d, 12, True) + 22
        s.add('card', f'<rect x="{x}" y="852" width="{w:.0f}" height="28" rx="14" fill="#ffffff" fill-opacity="0.05" '
                      f'stroke="#ffffff" stroke-opacity="0.1"/>')
        s.text(x + 11, 871, d, size=12, fill=MUTE, mono=True)
        x += w + 10
    s.text(458, 906, T('U-Boot · Debian 13 armhf on microSD · Buildroot for USB FEL', 'U-Boot · microSD 上的 Debian 13 armhf · USB FEL 用 Buildroot'),
           size=12, fill=FAINT)

    # right column
    card(s, 1240, 200, 320, 96, T('Touchscreen', '触摸屏'), ['1080 × 1920'], size=15)
    card(s, 1240, 440, 320, 110, T('Mic array', '麦克风阵列'), [T('4 × PDM on the key board', 'Key 板 4 颗 PDM')], size=15)
    card(s, 1240, 800, 320, 120, T('STC8 firmware', 'STC8 固件'), [T('C · SDCC', 'C · SDCC'),
                                                                  T('power rails · keys · shutdown', '电源轨 · 按键 · 关机握手')],
         size=15, accent='#fbbf24')
    wire(s, [(1160, 260), (1240, 260)], 'disp', 'DRM', (1200, 251))
    wire(s, [(1240, 495), (1160, 495)], 'audio', 'PDM', (1200, 486))
    wire(s, [(1160, 860), (1240, 860)], 'ctrl', 'UART2', (1200, 851), arrows='both')
    card(s, 1240, 600, 320, 150, T('Runs without the board', '没有板子也能跑'),
         [T('kvmd --sim on Linux or WSL', 'Linux 或 WSL 上 kvmd --sim'), T('mock API server for the web UI', '网页用 mock 服务'),
          T('QEMU and xt-run for firmware', '固件用 QEMU 和 xt-run')], size=15, top=636)

    # client wires
    wire(s, [(310, 235), (440, 235)], 'net', T('HTTPS · WebSocket', 'HTTPS · WebSocket'), (375, 226), arrows='both')
    wire(s, [(310, 375), (440, 375)], 'net', T('MCP over HTTP', 'MCP · HTTP'), (375, 366), arrows='both')
    wire(s, [(294, 577), (440, 577)], 'usb', T('vendor HID', '厂商 HID'), (367, 568), arrows='both')
    wire(s, [(294, 785), (440, 785)], 'usb', T('HID · storage · net', 'HID · 存储 · 网卡'), (367, 776), arrows='both')
    wire(s, [(440, 881), (294, 881)], 'audio', 'UAC2', (367, 872))
    return s


def lobe(cx, cy, theta, radius, n=60, power=3.0):
    pts = []
    for i in range(n + 1):
        phi = theta - math.pi / 2 + math.pi * i / n
        r = radius * max(0.0, math.cos(phi - theta)) ** power
        pts.append((cx + r * math.cos(phi), cy - r * math.sin(phi)))
    return 'M' + ' L'.join(f'{x:.1f},{y:.1f}' for x, y in pts) + ' Z'


def audio():
    s = Svg(1600, 900)
    header(s, T('KVMPANEL · AUDIO', 'KVMPANEL · 音频'), T('Directional microphone', '指向性收音'),
           T('Four PDM microphones, adaptive beamforming on the HiFi4, a USB microphone for the PC',
             '四颗 PDM 麦克风，HiFi4 上自适应波束，给电脑当 USB 麦克风'),
           [('audio', T('Audio', '音频')), ('usb', 'USB'), ('ctrl', T('Settings', '设置'))])

    # mic array illustration
    card(s, 40, 170, 300, 280, T('Mic array', '麦克风阵列'), [T('4 × ICS-41351 · 64.6 mm', '4 × ICS-41351 · 跨度 64.6 mm')],
         top=204)
    ax, ay = 190, 410
    s.add('card', '<defs><radialGradient id="beam" cx="0.5" cy="1" r="1"><stop offset="0" stop-color="#f472b6" stop-opacity="0.55"/>'
                  '<stop offset="1" stop-color="#f472b6" stop-opacity="0.04"/></radialGradient></defs>')
    s.add('card', f'<path d="{lobe(ax, ay - 4, math.radians(62), 150, power=7)}" fill="url(#beam)" stroke="#f472b6" stroke-opacity="0.6"/>')
    for r in (60, 110, 160):
        s.add('card', f'<path d="M{ax - r},{ay} A{r},{r} 0 0 1 {ax + r},{ay}" fill="none" stroke="#ffffff" '
                      f'stroke-opacity="0.06" stroke-dasharray="2 4"/>')
    for dx in (-48, -16, 16, 48):
        s.add('card', f'<circle cx="{ax + dx}" cy="{ay + (0 if abs(dx) == 48 else -8)}" r="5" fill="#f472b6"/>')
    hx, hy = ax + 166 * math.cos(math.radians(62)), ay - 166 * math.sin(math.radians(62)) + 16
    s.add('card', f'<circle cx="{hx:.1f}" cy="{hy - 22:.1f}" r="9" fill="#e6edf7"/><path d="M{hx - 16:.1f},{hy + 2:.1f} '
                  f'Q{hx:.1f},{hy - 18:.1f} {hx + 16:.1f},{hy + 2:.1f} Z" fill="#e6edf7"/>')
    s.text(hx + 18, hy - 2, T('voice', '人声'), size=12, fill=MUTE)
    gx, gy = 72, 330
    s.add('card', f'<rect x="{gx}" y="{gy}" width="44" height="30" rx="6" fill="none" stroke="#8d9bb3"/>'
                  f'<circle cx="{gx + 22}" cy="{gy + 15}" r="9" fill="none" stroke="#8d9bb3"/>'
                  f'<path d="M{gx + 22},{gy + 6} L{gx + 22},{gy + 24} M{gx + 13},{gy + 15} L{gx + 31},{gy + 15}" stroke="#8d9bb3"/>')
    s.text(gx + 22, gy + 48, T('GPU fan', '显卡风扇'), size=11.5, fill=MUTE, anchor='middle')

    card(s, 40, 490, 300, 96, 'T113 DMIC', [T('PDM 3.072 MHz → 48 kHz × 4', 'PDM 3.072 MHz → 48 kHz × 4')], size=15)
    wire(s, [(190, 450), (190, 490)], 'audio')

    # HiFi4 region
    panel(s, 390, 170, 870, 450, T('HIFI4 DSP · 600 MHz', 'HIFI4 DSP · 600 MHz'), accent='#f472b6')
    s.text(420, 216, T('RAW PATH', '原始路径'), size=11, fill=FAINT, mono=True, spacing=2)
    chipcell(s, 420, 228, 190, 64, T('Average', '平均'), T('4 mics, or 3 + reference', '4 路，或 3 路 + 参考麦'), WIRE['audio'])
    chipcell(s, 640, 228, 190, 64, T('Decimate', '抽取'), T('72-tap FIR → 16 kHz', '72 抽头 FIR → 16 kHz'), WIRE['audio'])
    s.text(420, 330, T('ARRAY PATH', '阵列路径'), size=11, fill=FAINT, mono=True, spacing=2)
    steps = [(T('STFT', 'STFT'), T('512 · hop 256', '512 点 · 帧移 256')),
             (T('Direction', '方向跟踪'), T('PHAT votes, 500–5k Hz', 'PHAT 投票 500–5k Hz')),
             ('MVDR', T('noise-adaptive beam', '按噪声自适应')),
             (T('Post-filter', '后滤波'), T('Wiener or GTCRN', 'Wiener 或 GTCRN'))]
    for i, (t, sub) in enumerate(steps):
        chipcell(s, 420 + i * 175, 342, 160, 64, t, sub, WIRE['audio'])
        if i:
            wire(s, [(420 + i * 175 - 15, 374), (420 + i * 175, 374)], 'audio')
    s.text(420, 444, T('HELPERS', '辅助'), size=11, fill=FAINT, mono=True, spacing=2)
    helpers = [(T('Speech presence', '语音存在概率'), T('per bin, on the beam', '逐频点，在波束上')),
               (T('Coil-whine tracker', '啸叫跟踪'), T('2–6 kHz peaks → notch', '2–6 kHz 谱峰 → 陷波')),
               (T('Adaptive strength', '自适应强度'), T('from speech-band SNR', '按语音频段信噪比'))]
    for i, (t, sub) in enumerate(helpers):
        x = 420 + (i + 1) * 175
        chipcell(s, x, 456, 160, 64, t, sub, '#94a3b8')
    wire(s, [(675, 456), (675, 406)], 'data', dashed=True)
    wire(s, [(850, 456), (850, 406)], 'data', dashed=True)
    wire(s, [(1025, 456), (1025, 406)], 'data', dashed=True)

    card(s, 1130, 228, 106, 292, T('Mix', '输出'), [], size=15, top=262)
    for i, line in enumerate([T('crossfade', '交叉淡化'), T('on / off', '开 / 关'), '80 Hz HPF', '+24 dB', T('limiter', '软限幅')]):
        s.text(1146, 296 + i * 22, line, size=12, fill=MUTE)
    wire(s, [(830, 260), (1130, 260)], 'audio')
    wire(s, [(1115, 374), (1130, 374)], 'audio')

    # kvmd bar
    s.add('card', '<g filter="url(#shadow)"><rect x="40" y="660" width="1520" height="74" rx="14" fill="url(#card)" '
                  'stroke="#ffffff" stroke-opacity="0.11"/></g>'
                  '<rect x="40" y="660" width="1520" height="74" rx="14" fill="#0d1526" fill-opacity="0.55"/>'
                  )
    s.text(60, 692, T('kvmd audio bridge', 'kvmd 音频桥'), size=16, weight=600)
    s.text(60, 714, T('ALSA capture · 30 frames per packet over RPMsg · UAC2 out to the USB gadget',
                      'ALSA 采集 · 每包 30 帧经 RPMsg · UAC2 送进 USB gadget'), size=12.5, fill=MUTE)
    wire(s, [(190, 586), (190, 660)], 'audio')
    wire(s, [(365, 660), (365, 260), (420, 260)], 'audio', T('48 kHz × 4', '48 kHz × 4'), (357, 560), rotate=-90)
    wire(s, [(365, 374), (420, 374)], 'audio')
    s.add('wire', '<circle cx="365" cy="374" r="3.5" fill="#f472b6"/>')
    wire(s, [(1025, 660), (1025, 520)], 'ctrl', T('settings', '设置'), (1035, 640), anchor='start', dashed=True)
    wire(s, [(1183, 520), (1183, 660)], 'audio', T('16 kHz mono', '16 kHz 单声道'), (1193, 640), anchor='start')

    # PC side
    card(s, 1300, 170, 260, 450, T('Windows PC', 'Windows 电脑'), [], top=206)
    inner(s, 1316, 228, 228, 170, '', fill_opacity=0.03)
    s.text(1330, 256, T('USB microphone', 'USB 麦克风'), size=14, weight=600)
    for i, line in enumerate([T('16 kHz mono UAC2', '16 kHz 单声道 UAC2'), T('meetings, dictation,', '会议、语音输入、'),
                              T('Whisper, voice mode', 'Whisper、语音模式')]):
        s.text(1330, 282 + i * 22, line, size=12.5, fill=MUTE)
    inner(s, 1316, 414, 228, 190, '', fill_opacity=0.03)
    s.text(1330, 442, T('Host app settings', '上位机设置'), size=14, weight=600)
    for i, line in enumerate([T('directivity on / off', '指向性开关'), T('auto or fixed strength', '自动或固定强度'),
                              T('mic layout', '麦克风配置'), T('post-filter', '后滤波')]):
        s.text(1330, 468 + i * 22, line, size=12.5, fill=MUTE)
    wire(s, [(1350, 660), (1350, 620)], 'usb', 'UAC2', (1360, 645), anchor='start')
    wire(s, [(1460, 620), (1460, 660)], 'ctrl', T('vendor HID', '厂商 HID'), (1470, 645), anchor='start')

    # numbers
    stats = [(T('35–37 MHz', '35–37 MHz'), T('average HiFi4 load, xt-run', 'HiFi4 平均占用（xt-run）')),
             (T('32 ms', '32 ms'), T('array-path latency', '阵列路径延迟')),
             (T('≈ 100 KB', '≈ 100 KB'), T('float state block', '浮点状态块')),
             (T('not yet', '未测'), T('on the real board', '实板'))]
    for i, (big, small) in enumerate(stats):
        x = 40 + i * 385
        s.text(x, 800, big, size=24, weight=700, fill='#f9a8d4' if i < 3 else '#fbbf24')
        s.text(x, 826, small, size=12.5, fill=MUTE)
    return s


DIAGRAMS = {'hardware': hardware, 'software': software, 'audio': audio}


def main():
    global LANG
    for LANG in ('en', 'zh'):
        for name, fn in DIAGRAMS.items():
            path = OUT / (f'{name}.svg' if LANG == 'en' else f'{name}.zh.svg')
            path.write_text(fn().render(), encoding='utf-8', newline='\n')
            print(path)


if __name__ == '__main__':
    main()
