"""KVMPanel enclosure geometry, first draft (build123d 0.14).

Printed parts and board placement only; build.py builds, checks and exports.

Frame: the viewer looks at the screen. X right, Y up, Z toward the viewer.
Main PCB: EDA (x, y) -> (-y, x), so HDMI/RJ45/USB-C/TF face +Y (up) and the
USB-A faces -X (left). Top copper (screen side) is z = PCB_T, bottom is z = 0.
Key (aux) board, 70 x 15, the strip panelled in the main PCB2 (parts on its
bottom, which faces the viewer once fitted): KEY (x, y) -> (KEY_X0 - y,
KEY_DY + KEY_L - x), so its long axis runs along Y right of the screen and the
button edge (y = 0) faces +X.
All dimensions mm.
"""
from build123d import (Align, Axis, Box, Cylinder, Location, Plane, Rectangle,
                       RectangleRounded, Rot, Solid, Vector, extrude, import_step, loft)

# ---------------------------------------------------------------- stack-up
PCB_T = 1.6                    # main board (its STEP export: 1.586)
AUX_T = 1.6                    # Key board
GAP = 0.8                      # printed spacer between PCB top and screen back.
# FPC reach (estimate, FPC length not measured): it folds round the main board's
# lower edge, so the furthest plug centre is about 11.40 - pi(PCB_T + 0.15 + GAP)/2
# = 7.39 mm from that edge. MIPI1 sits at 6.48: ~0.9 mm left.
SCR_T = 1.1
Z_SCR0 = PCB_T + GAP           # screen back
Z_SCR1 = Z_SCR0 + SCR_T        # screen front = bezel / cover inner face
SCR = (-100.0, 27.0, -6.0, 64.0)          # x0, x1, y0, y1 (70 x 127)
# Active area: TD4322 5.5" FHD 68.04 x 120.96, FPC end assumed 4.04 mm. MEASURE.
AA = (SCR[0] + 4.04, SCR[1] - 2.0, SCR[2] + 0.98, SCR[3] - 0.98)
WIN_MARGIN = 0.3
WIN_CHAMFER = 1.0

# ---------------------------------------------------------------- shell
WALL = 1.6
FLOOR = 1.6
IN = dict(x0=-100.25, x1=47.8, y0=-6.3, y1=64.2, z0=-13.5)   # floor carries the RJ45 (bottom -13.5)
OUT = dict(x0=IN['x0'] - WALL, x1=IN['x1'] + WALL, y0=IN['y0'] - WALL,
           y1=IN['y1'] + WALL, z0=IN['z0'] - FLOOR)
Z_TOP = 6.1                    # frame front, 0.8 above the bezel grooves
BEZEL_T = 1.6
CLR = 0.2
GROOVE_D = 0.8                 # into top, bottom and left walls: 0.8 of the 1.6 wall left
G_Z0, G_Z1 = Z_SCR1, Z_SCR1 + BEZEL_T + CLR                  # 3.5 .. 5.3
X_SPLIT = 28.0                 # screen region | aux region (walls drop to Z_SCR1)
BEZEL_X1 = 30.0                # bezel tail, held under the aux cover
PORT_CLR = 0.3

# ---------------------------------------------------------------- main board
MAIN_HOLES = [(-9.040, 29.512), (-27.813, 60.833)]   # 3.0 mm NPTH
POST_R, PIN_R, PIN_TOP = 2.2, 1.3, Z_SCR0 - 0.1     # pins also locate the spacer
# POST_R 2.2 keeps the (-9.04, 29.51) shoulder 0.5 off the R0402 pair added there
# Hollow pillars under the main board, at free spots (>= 0.5 mm from every bottom
# part): two by the DDR3, one by R15, the rest at the corners and middle.
PADS = [(-83.5, 3.0), (-73.5, 18.5), (-70.5, 50.5), (-80.0, 51.5, 1.5),
        (-50.5, 2.5), (-44.0, 26.0), (-2.5, 33.5), (-2.5, 55.0)]     # (x, y[, radius])
# 2026-12-07 board: (-83.5, 4.5) moved off a new 0402, (-2.5, 2.5) off header H3.
# 2026-12-08: (-86.0, 43.5) sat under the U3 heatsink; the nearest free spot takes a Ø3
# pillar at (-80.0, 51.5). The heatsink stack itself now backs the board under U3.

# U3 (T113, 13 x 13 BGA on the back) heatsink: 22 x 22 x 10 mm cross-cut aluminium, outline
# from the bottom silkscreen (EDA x 21.15..43.15, y 63.44..85.44). A thermal pad sits between
# U3 and the base; the back panel steps in under the heatsink and presses the fin tips, small
# bosses round the edge locate it, and one open window through the step bares the fins.
HS = dict(box=(-85.44, -63.44, 21.15, 43.15), h=10.0, base=2.5,
          pins=6, pin=2.4)                 # model: 6 x 6 pins of 2.4 mm on a 2.5 mm base
U3_BOTTOM = -1.26                          # package face, from the board STEP
HS_PAD = (0.5, 0.4)                        # thermal pad free / installed thickness: 0.1 preload
HS_Z1 = U3_BOTTOM - HS_PAD[1]              # heatsink base face on the pad
HS_Z0 = HS_Z1 - HS['h']                    # fin tips = top of the stepped-in panel
HS_CLR = 0.2                               # side clearance to the bosses
HS_BOSS = dict(l=3.0, t=1.0, h=2.5)        # two per side, along / across the edge, height above the step
HS_STEP_M = HS_CLR + HS_BOSS['t'] + 0.6    # step margin round the heatsink
HS_WINDOW = dict(ledge=1.5, r=1.0)         # open window, ledge under the edge pins presses them
# THT parts that come through the top copper (EDA x0, x1, y0, y1). The spacer
# clears them; pins and the RJ45 plastic posts still get cut to below GAP.
TOP_PROTRUSIONS_EDA = [
    (43.97, 46.91, 33.59, 45.42),                                  # RJ45 signal pins
    (51.51, 54.61, 32.24, 35.34), (51.51, 54.61, 43.67, 46.77),    # RJ45 posts
    (57.74, 58.19, 32.65, 35.64), (57.74, 58.19, 43.37, 46.36),    # RJ45 LED pins
    (49.41, 50.61, 31.48, 31.63), (49.41, 50.61, 47.37, 47.52),    # RJ45 shield legs
    (31.30, 32.00, 96.74, 98.74), (44.20, 44.90, 96.74, 98.74),    # USB-A shield leg slots
    (52.25, 54.25, 9.50, 10.00), (52.25, 54.25, 24.00, 24.50),     # HDMI legs
    (58.73, 59.69, 9.50, 10.00), (58.73, 59.69, 24.00, 24.50),
    (1.84, 12.64, 3.82, 7.00), (15.94, 26.74, 3.82, 7.00),         # F_Panel H3, H2 solder tails
    (40.28, 42.78, 2.97, 5.47),                                    # JAF2 solder tails
]
PROTRUSION_CLR = 1.0           # solder fillet around the pin
# RJ45 body hanging below the board (view x0, x1, y0, y1, z bottom). A U-shaped
# cradle on the floor holds its back end and sides; the top wall holds its face.
RJ45_BODY = (-47.52, -31.48, 42.66, 63.96, -13.5)
CRADLE = dict(t=1.6, clr=0.2, top=-8.0, side=9.0)
FPC_STRIP = (-100.5, -85.5)    # FPC lies on the screen back here (EDA y 87..100)
# Right-angle headers on the main board's back mate toward +X past the board
# edge (plastic X -2.5..0, pins to X 5.9): front panel 2x5 2.54 H3 and H2, and
# JAF2 2x2 2.0. Standard female crimp housings plug on; their cables drop to
# one opening in the bottom wall, wide enough to pass all three housings side
# by side (left to right: F_Panel H3, F_Panel H2, JAF2).
# name: (y centre, z centre, width Y, height Z, length X), view frame, from X = 0
HOUSINGS = {
    'F_Panel H3': (7.235, -2.5, 12.8, 5.2, 14.0),
    'F_Panel H2': (21.335, -2.5, 12.8, 5.2, 14.0),
    'JAF2': (41.525, -2.0, 4.2, 4.2, 10.0),
}
CABLE_SLOT = (1.5, 38.0, -11.5, -4.5)   # bottom wall opening (x0, x1, z0, z1)
# Cable runs (model only, round bundles): out of the housing back, down under the
# housings / the arched rib, out through the opening. H2 keeps left of the right
# spacer rib (X 24.5); JAF2 crosses that rib's gap (Y 18..40) and runs under
# the Key board, left of its first screw post.
CABLES = {   # name: (bundle radius, path); ten 1.4 mm Dupont wires bundle to about Ø4.6
    'F_Panel H3': (2.3, [(13.9, 7.235, -2.5), (16.4, 7.235, -2.5), (16.4, 7.235, -8.0),
                         (8.75, -1.0, -8.0), (8.75, -6.3, -8.0), (8.75, -20.0, -8.0)]),
    'F_Panel H2': (2.3, [(13.9, 21.335, -2.5), (17.0, 21.335, -2.5), (17.0, 21.335, -8.0),
                         (21.8, 12.0, -8.0), (21.8, -6.3, -8.0), (21.8, -20.0, -8.0)]),
    'JAF2': (1.5, [(9.9, 41.525, -2.0), (12.5, 41.525, -2.0), (20.0, 34.0, -8.0),
                   (30.0, 27.0, -8.0), (31.5, 10.0, -8.0), (31.5, -6.3, -8.0), (31.5, -20.0, -8.0)]),
}
CABLE_ARCH = (1.0, 24.5, -3.5)  # the bottom spacer rib bridges x0..x1, open below z
PAD_R, PAD_IN_R = 2.0, 1.0
TUBE_WALL = 0.8                # wall of the hollow MIPI clamp and post shoulders
AUX_BOSS = 4.0                 # solid bosses behind the aux buttons
MIPI = (-92.46, 6.48)          # plug centre, long axis X
MIPI_PAD = (10.0, 3.0)
MIPI_PAD_TOP = -1.5            # plug back ~-1.0; add ~1 mm foam on the pad
# connector faces: (x0, x1, z0, z1) for +Y ports, (y0, y1, z0, z1) for USB-A, and the margin the
# straight wall opening keeps round the face on every side (on top of PORT_CLR)
PORTS_TOP = {
    'HDMI': ((-24.50, -9.50, -6.16, -0.61), 1.5),
    'RJ45': ((-47.52, -31.48, -13.50, 0.00), 1.0),
    'USBC1': ((-78.97, -70.03, -3.26, -0.10), 1.5),
    'USBC2': ((-62.47, -53.53, -3.26, -0.10), 1.5),
    'TF': ((-97.90, -83.15, -2.05, 0.00), 0.6),
}
# 2026-12-12 board: USB-A is the through-hole USB-A-TH_10.0QHHTZB6.3 (shell 13.2 x 5.7, 0.9 off
# the board's back, face 0.36 past the board edge); its signal tails are SMD, only the shield legs
# come through, 0.41 above the top copper in the model.
PORT_USBA = ((31.50, 44.70, -6.60, -0.90), 1.5)

# ---------------------------------------------------------------- aux board
# Key board: the strip panelled in the main PCB2 (EDA x -17.54..-2.54, y 0..70 mm),
# 70 x 15 x AUX_T, parts on its bottom. KEY (x, y) = (EDA y, -2.54 - EDA x): the
# PCB3 frame, x along the strip, y = 0 at the button edge (next to the main board in
# the panel). Fitted, the strip is turned over about its long axis so the parts
# face the cover; a rigid turn, no mirror: the order along Y runs high to low.
KEY_X0, KEY_DY, KEY_L = 45.5, -6.05, 70.0  # board centred in the 70.5 mm cavity
KEY_STRIP_X1 = -2.54                       # strip edge in the PCB2 STEP (button edge)
Z_AUX_TOP = -0.05                     # Key parts face, just under the main board's back
Z_AUX_BOT = Z_AUX_TOP - AUX_T
def aux(x, y):
    return KEY_X0 - y, KEY_DY + KEY_L - x
# 2026-12-08 panel: mounting holes at KEY x 16.5 and 53.5 (were 20 and 50)
AUX_HOLES = [aux(16.5, 7.5), aux(53.5, 7.5)]                  # Ø3.1, multi-layer fills
BUTTONS = [aux(x, 2.0) for x in (9.944, 22.444, 34.944, 47.444, 59.944)]
MICS = [aux(2.635, 1.778), aux(24.182, 13.208), aux(45.729, 13.208), aux(67.276, 1.778)]
MIC_SIZE = (2.65, 3.5)
# ICS-41351 is top-port. Datasheet outline (DS-000157 rev 1.4, fig. 16): the
# Ø0.375 port is centred across the 2.65 width, 0.8 mm from one short edge, i.e.
# 0.95 mm off centre along the 3.5 axis. The LCSC/EasyEDA models put the port at
# the low-Y end (view) on the aux mics and the high-Y end on the reference mic.
# Each path is a straight bore over the port, ending MIC_GAP above the lid; a ring
# of thin double-sided tape around the port seals the face to the lid.
MIC_PORT_OFF = 0.95
MIC_PORTS = [(x, y - MIC_PORT_OFF) for x, y in MICS]
MIC_BORE_R, MIC_GAP = 0.8, 0.2
MIC_PAD_M = 0.35               # pad overhang round the lid; the end mics sit next to cap flanges
# Reference mic on the main board's back, port facing the back panel.
REF_MIC = (-58.165, 33.91)     # centre, view frame; lid 2.65 (X) x 3.5 (Y), lid at z -1.01
REF_MIC_SIZE = (2.65, 3.5)
REF_MIC_LID = -1.01
REF_BORE_R = 1.0
REF_MIC_PORT = (REF_MIC[0], REF_MIC[1] + MIC_PORT_OFF)
# Back panel vents
VENT = dict(w=4.0, l=24.0, lmin=8.0, px=14.0, gap=8.0, keep=2.0)
VENT_AREA = (-100.0, 0.0, 0.0, 64.0)     # main board outline, view frame: only it needs air
Z_SW_TOP = Z_AUX_TOP + 1.95                   # 1.9
Z_MIC_TOP = Z_AUX_TOP + 1.01                  # 0.96
CAP = dict(stem=5.5, stem_r=1.8, flange=6.5, flange_r=2.3, flange_t=0.8, proud=0.8)
CAP_HOLE = (CAP['stem'] + 0.4, CAP['stem_r'] + 0.2)
CAP_FLANGE_CLR = 0.25
SCREW_TUBE_R, M3_CLR_R, M3_PILOT_R = 3.0, 1.65, 1.3
# Aux board fixing, screws from the back so the front stays clean: an M3 pan /
# flat head screw goes up a deep counterbore in the shell post, through the
# board hole, and taps into a blind hole in the cover's clamp tube. The tip
# stops 0.5 under the blind end (engagement z -0.05 .. 4.0, the hole stops
# COVER_SKIN under the cover face); the head seat follows from SCREW_L.
SCREW_L = 10.0                     # M3 x 10 (the user's stock)
COVER_SKIN = 1.0
SCREW_TIP = Z_TOP - COVER_SKIN - 0.5
SCREW_SEAT = SCREW_TIP - SCREW_L   # -5.4: head bears on the post here
AUX_POST_R = 4.5
HEAD_CB_R = 3.2                    # head up to Ø6
SCREW_HEAD = (2.75, 2.0)           # model only: ISO 7045 M3 pan head, Ø5.5 x 2
# Seam on the cover face: a WALL-wide strip next to the screen reads as the same
# rim as the other three sides, the rest as a separate button panel.
SEAM = dict(rim=WALL, w=0.8, d=0.6)


def bx(x0, x1, y0, y1, z0, z1):
    return Box(x1 - x0, y1 - y0, z1 - z0, align=(Align.MIN,) * 3).moved(
        Location((x0, y0, z0)))


def cyl(x, y, z0, z1, r):
    return Cylinder(r, z1 - z0, align=(Align.CENTER, Align.CENTER, Align.MIN)).moved(
        Location((x, y, z0)))


def rrect(x, y, w, h, r, z0, z1):
    return extrude(RectangleRounded(w, h, r), amount=z1 - z0).moved(Location((x, y, z0)))


def rear_shell():
    s = bx(OUT['x0'], OUT['x1'], OUT['y0'], OUT['y1'], OUT['z0'], Z_TOP)
    s -= bx(IN['x0'], IN['x1'], IN['y0'], IN['y1'], IN['z0'], Z_TOP + 1)
    # aux region: walls stop at the cover underside
    s -= bx(X_SPLIT, OUT['x1'] + 1, OUT['y0'] - 1, OUT['y1'] + 1, Z_SCR1, Z_TOP + 1)
    # bezel grooves (slide in from the right)
    s -= bx(IN['x0'] - GROOVE_D, X_SPLIT + 1, IN['y1'] - 0.01, IN['y1'] + GROOVE_D, G_Z0, G_Z1)
    s -= bx(IN['x0'] - GROOVE_D, X_SPLIT + 1, IN['y0'] - GROOVE_D, IN['y0'] + 0.01, G_Z0, G_Z1)
    s -= bx(IN['x0'] - GROOVE_D, IN['x0'] + 0.01, IN['y0'] - GROOVE_D, IN['y1'] + GROOVE_D, G_Z0, G_Z1)
    # ports: one straight opening through the wall each, the face + PORT_CLR + margin on every
    # side; ribs between them stay. The RJ45 opening stops flush with the floor's inner face.
    for (x0, x1, z0, z1), m in PORTS_TOP.values():
        e = PORT_CLR + m
        s -= bx(x0 - e, x1 + e, IN['y1'] - 0.1, OUT['y1'] + 0.1, max(z0 - e, IN['z0']), z1 + e)
    (y0, y1, z0, z1), m = PORT_USBA
    e = PORT_CLR + m
    s -= bx(OUT['x0'] - 0.1, IN['x0'] + 0.1, y0 - e, y1 + e, max(z0 - e, IN['z0']), z1 + e)
    # main board: locating posts through the two holes, pads, MIPI clamp
    hollow = []                    # bores cut after every solid is added
    for x, y in MAIN_HOLES:
        s += cyl(x, y, IN['z0'] - 0.1, 0.0, POST_R) + cyl(x, y, 0.0, PIN_TOP, PIN_R)
        hollow.append(cyl(x, y, IN['z0'], -1.5, POST_R - TUBE_WALL))
    for x, y, *r in PADS:
        r = r[0] if r else PAD_R
        s += cyl(x, y, IN['z0'] - 0.1, 0.0, r)
        hollow.append(cyl(x, y, IN['z0'], 0.1, PAD_IN_R * r / PAD_R))
    s += heatsink_seat()
    hollow.append(heatsink_window())
    w, h = MIPI_PAD
    x0, x1, y0, y1 = MIPI[0] - w / 2, MIPI[0] + w / 2, MIPI[1] - h / 2, MIPI[1] + h / 2
    s += bx(x0, x1, y0, y1, IN['z0'] - 0.1, MIPI_PAD_TOP)
    t = TUBE_WALL
    hollow.append(bx(x0 + t, x1 - t, y0 + t, y1 - t, IN['z0'], MIPI_PAD_TOP - 1.0))
    # RJ45 cradle: takes the plug insertion force and locates the board in X
    x0, x1, y0, _, _ = RJ45_BODY
    t, c, zt = CRADLE['t'], CRADLE['clr'], CRADLE['top']
    zb = IN['z0'] - 0.1
    s += bx(x0 - c - t, x1 + c + t, y0 - c - t, y0 - c, zb, zt)
    s += bx(x0 - c - t, x0 - c, y0 - c - t, y0 + CRADLE['side'], zb, zt)
    s += bx(x1 + c, x1 + c + t, y0 - c - t, y0 + CRADLE['side'], zb, zt)
    # carry the spacer (and screen) where it overhangs the main board
    s += bx(-84.0, 26.0, -4.6, -2.6, IN['z0'] - 0.1, PCB_T - 0.05)
    ax0, ax1, az = CABLE_ARCH       # cables pass under it to the bottom opening
    s -= bx(ax0, ax1, -4.7, -2.5, IN['z0'] - 0.2, az)
    for y0, y1 in ((-5.8, 18.0), (40.0, 63.8)):
        s += bx(24.5, 26.5, y0, y1, IN['z0'] - 0.1, PCB_T - 0.05)
    # aux board: two screw posts (screws from the back), three bosses behind the buttons
    for x, y in AUX_HOLES:
        s += cyl(x, y, IN['z0'] - 0.1, Z_AUX_BOT, AUX_POST_R)
        hollow.append(cyl(x, y, OUT['z0'] - 0.1, Z_AUX_BOT + 0.1, M3_CLR_R))
        hollow.append(cyl(x, y, OUT['z0'] - 0.1, SCREW_SEAT, HEAD_CB_R))
    s += aux_ribs()
    # reference mic: sealed tube from the back panel up to the lid
    (mx, my), (mw, mh) = REF_MIC, REF_MIC_SIZE
    zl = REF_MIC_LID - MIC_GAP
    s += bx(mx - mw / 2 - 0.8, mx + mw / 2 + 0.8, my - mh / 2 - 0.8, my + mh / 2 + 0.8, IN['z0'] - 0.1, zl)
    hollow.append(cyl(*REF_MIC_PORT, OUT['z0'] - 0.1, zl + 0.1, REF_BORE_R))
    x0, x1, z0, z1 = CABLE_SLOT
    hollow.append(bx(x0, x1, OUT['y0'] - 0.1, IN['y0'] + 0.1, z0, z1))
    return s.cut(*hollow, *vents())             # one boolean for every bore and vent


def _keepouts():
    """Floor areas (x0, x1, y0, y1) that carry something, kept free of vents."""
    k = []
    for x, y in MAIN_HOLES:
        k.append((x - POST_R, x + POST_R, y - POST_R, y + POST_R))
    for x, y, *r in PADS:
        r = r[0] if r else PAD_R
        k.append((x - r, x + r, y - r, y + r))
    k.append(heatsink_step_box())
    w, h = MIPI_PAD
    k.append((MIPI[0] - w / 2, MIPI[0] + w / 2, MIPI[1] - h / 2, MIPI[1] + h / 2))
    x0, x1, y0, _, _ = RJ45_BODY
    t, c = CRADLE['t'], CRADLE['clr']
    k.append((x0 - c - t, x1 + c + t, y0 - c - t, y0 + CRADLE['side']))
    k.append((-84.0, 26.0, -4.6, -2.6))
    k.append((24.5, 26.5, IN['y0'], IN['y1']))
    for x, y in AUX_HOLES:
        k.append((x - AUX_POST_R, x + AUX_POST_R, y - AUX_POST_R, y + AUX_POST_R))
    for x, y in (BUTTONS[0], BUTTONS[2], BUTTONS[4]):
        k.append((x - AUX_BOSS / 2, x + AUX_BOSS / 2, y - AUX_BOSS / 2, y + AUX_BOSS / 2))
    (mx, my), (mw, mh) = REF_MIC, REF_MIC_SIZE
    k.append((mx - mw / 2 - 0.8, mx + mw / 2 + 0.8, my - mh / 2 - 0.8, my + mh / 2 + 0.8))
    return k


def vents():
    """Slots through the back panel behind the main board. Each column is split into the stretches the
    floor keepouts leave free; each stretch takes slots of up to VENT['l']."""
    w, lmax, lmin, px, gap, keep = (VENT[k] for k in ('w', 'l', 'lmin', 'px', 'gap', 'keep'))
    ko = [(a - keep, b + keep, c - keep, d + keep) for a, b, c, d in _keepouts()]
    out = []
    ax0, ax1, ay0, ay1 = max(VENT_AREA[0], IN['x0']), min(VENT_AREA[1], IN['x1']),         max(VENT_AREA[2], IN['y0']), min(VENT_AREA[3], IN['y1'])
    ncol = int((ax1 - ax0 - 2 * keep - w) // px) + 1
    x = (ax0 + ax1) / 2 - (ncol - 1) * px / 2       # centre the columns on the board
    while x + w / 2 <= ax1 - keep:
        blocks = sorted((c, d) for a, b, c, d in ko if a < x + w / 2 and b > x - w / 2)
        free, y = [], ay0 + keep
        for c, d in blocks + [(ay1 - keep, ay1)]:
            if c > y:
                free.append((y, c))
            y = max(y, d)
        for y0, y1 in free:
            n = int((y1 - y0 + gap) // (lmax + gap)) + 1
            l = (y1 - y0 - (n - 1) * gap) / n
            while n > 1 and l < lmin:
                n -= 1
                l = (y1 - y0 - (n - 1) * gap) / n
            if l < lmin:
                continue
            l = min(l, lmax)
            for i in range(n):
                yc = y0 + l / 2 + i * (l + gap)
                out.append(rrect(x, yc, w, l, w / 2 - 0.01, OUT['z0'] - 0.1, IN['z0'] + 0.1))
        x += px
    return out


def heatsink_step_box():
    x0, x1, y0, y1 = HS['box']
    m = HS_STEP_M
    return x0 - m, x1 + m, y0 - m, y1 + m


def heatsink_seat():
    """Back panel stepped in to the fin tips, with two locating bosses on each side."""
    x0, x1, y0, y1 = heatsink_step_box()
    s = bx(x0, x1, y0, y1, IN['z0'] - 0.1, HS_Z0)
    hx0, hx1, hy0, hy1 = HS['box']
    c, t, l, h = HS_CLR, HS_BOSS['t'], HS_BOSS['l'], HS_BOSS['h']
    for f in (0.25, 0.75):
        xm, ym = hx0 + f * (hx1 - hx0), hy0 + f * (hy1 - hy0)
        s += bx(xm - l / 2, xm + l / 2, hy0 - c - t, hy0 - c, HS_Z0 - 0.01, HS_Z0 + h)
        s += bx(xm - l / 2, xm + l / 2, hy1 + c, hy1 + c + t, HS_Z0 - 0.01, HS_Z0 + h)
        s += bx(hx0 - c - t, hx0 - c, ym - l / 2, ym + l / 2, HS_Z0 - 0.01, HS_Z0 + h)
        s += bx(hx1 + c, hx1 + c + t, ym - l / 2, ym + l / 2, HS_Z0 - 0.01, HS_Z0 + h)
    return s


def heatsink_window():
    """One open window through the back panel and the step over the fins; the ledge round it
    carries the edge pin rows, whatever the pin pitch of the real heatsink."""
    hx0, hx1, hy0, hy1 = HS['box']
    e, r = HS_WINDOW['ledge'], HS_WINDOW['r']
    return rrect((hx0 + hx1) / 2, (hy0 + hy1) / 2, hx1 - hx0 - 2 * e, hy1 - hy0 - 2 * e, r,
                 OUT['z0'] - 0.1, HS_Z0 + 0.1)


def heatsink():
    """The bought heatsink as fitted (checks and viewer): base on the pad, pins down to the step."""
    hx0, hx1, hy0, hy1 = HS['box']
    hs = bx(hx0, hx1, hy0, hy1, HS_Z1 - HS['base'], HS_Z1)
    n, p = HS['pins'], HS['pin']
    pitch = (hx1 - hx0 - p) / (n - 1)
    for i in range(n):
        for j in range(n):
            x, y = hx0 + p / 2 + i * pitch, hy0 + p / 2 + j * pitch
            hs += bx(x - p / 2, x + p / 2, y - p / 2, y + p / 2, HS_Z0, HS_Z1 - HS['base'] + 0.01)
    return hs


def aux_ribs():
    """A small solid boss under every button (the screw posts moved clear of them on the
    2026-12-08 panel)."""
    z0, z1, w = IN['z0'] - 0.1, Z_AUX_BOT, AUX_BOSS
    r = None
    for x, y in BUTTONS:
        p = bx(x - w / 2, x + w / 2, y - w / 2, y + w / 2, z0, z1)
        r = p if r is None else r + p
    return r


def spacer():
    """GAP-thick plate under the whole screen: insulates, carries the overhang,
    and is located by the two post pins. A low lip stops the screen at its right edge."""
    z0, z1 = PCB_T, Z_SCR0
    y0, y1 = SCR[2] + 0.1, SCR[3] - 0.1
    p = bx(SCR[0] + 0.1, X_SPLIT, y0, y1, z0, z1)
    p += bx(SCR[1] + 0.1, X_SPLIT, y0, y1, z0, Z_SCR1 - 0.05)
    fx0, fx1 = FPC_STRIP
    p -= bx(fx0, fx1, y0 - 1, 0.3, z0 - 0.1, z1 + 0.1)              # second fold
    p -= bx(fx0, fx1, 0.3 - 0.01, y1 + 1, z1 - 0.25, z1 + 0.1)      # FPC on screen back
    c = PROTRUSION_CLR
    for ex0, ex1, ey0, ey1 in TOP_PROTRUSIONS_EDA:
        p -= bx(-ey1 - c, -ey0 + c, ex0 - c, ex1 + c, z0 - 0.1, z1 + 0.1)
    for x, y in MAIN_HOLES:
        p -= cyl(x, y, z0 - 0.1, z1 + 0.1, PIN_R + 0.15)
    return p


def bezel():
    x0 = IN['x0'] - GROOVE_D + CLR
    y0, y1 = IN['y0'] - GROOVE_D + CLR, IN['y1'] + GROOVE_D - CLR
    b = bx(x0, BEZEL_X1, y0, y1, Z_SCR1, Z_SCR1 + BEZEL_T)
    wx0, wx1, wy0, wy1 = AA[0] - WIN_MARGIN, AA[1] + WIN_MARGIN, AA[2] - WIN_MARGIN, AA[3] + WIN_MARGIN
    cx, cy, w, h = (wx0 + wx1) / 2, (wy0 + wy1) / 2, wx1 - wx0, wy1 - wy0
    zc = Z_SCR1 + BEZEL_T - WIN_CHAMFER
    b -= bx(wx0, wx1, wy0, wy1, Z_SCR1 - 0.1, zc + 0.01)
    b -= loft([Plane.XY.offset(zc) * Rectangle(w, h),
               Plane.XY.offset(Z_SCR1 + BEZEL_T + 0.01) * Rectangle(w + 2.02 * WIN_CHAMFER, h + 2.02 * WIN_CHAMFER)]
              ).moved(Location((cx, cy, 0)))
    return b


def aux_cover():
    c = bx(X_SPLIT, OUT['x1'], OUT['y0'], OUT['y1'], Z_SCR1, Z_TOP)
    c -= bx(X_SPLIT - 0.1, BEZEL_X1 + CLR, IN['y0'] - GROOVE_D, IN['y1'] + GROOVE_D, Z_SCR1 - 0.1, G_Z1)
    for x, y in BUTTONS:
        c -= rrect(x, y, CAP_HOLE[0], CAP_HOLE[0], CAP_HOLE[1], Z_SCR1 - 0.1, Z_TOP + 0.1)
    sx = X_SPLIT + SEAM['rim']
    c -= bx(sx, sx + SEAM['w'], OUT['y0'] - 0.1, OUT['y1'] + 0.1, Z_TOP - SEAM['d'], Z_TOP + 0.1)
    mw, mh = MIC_SIZE
    zb = Z_MIC_TOP + MIC_GAP
    for (x, y), (px, py) in zip(MICS, MIC_PORTS):   # pad over the lid, bore over the port
        m = MIC_PAD_M
        c += bx(x - mw / 2 - m, x + mw / 2 + m, y - mh / 2 - m, y + mh / 2 + m, zb, Z_SCR1 + 0.01)
        c -= cyl(px, py, zb - 0.1, Z_TOP + 0.1, MIC_BORE_R)
    for x, y in AUX_HOLES:                  # clamp tubes, blind pilot for the screws from the back
        c += cyl(x, y, Z_AUX_TOP, Z_SCR1 + 0.01, SCREW_TUBE_R)
        c -= cyl(x, y, Z_AUX_TOP - 0.1, Z_TOP - COVER_SKIN, M3_PILOT_R)
    m = CAP_FLANGE_CLR                      # cap flanges must stay free of the tubes and pads
    for x, y in BUTTONS:
        f = CAP['flange'] + 2 * m
        c -= rrect(x, y, f, f, CAP['flange_r'] + m, Z_SW_TOP - 0.2, Z_SCR1)
    return c


# Two-filament cover: the rim colour runs to the seam's far wall, so the seam floor is rim
# colour and every face keeps its colour. Under the 0.6 mm face skin the rim filament reaches
# into the panel as a spine and staggered fingers, two 0.2 mm layers per band, each band
# shifted half a pitch: the rim is held by interlock, not by the PLA/PETG bond (a mid-seam cut
# joined them by one layer). Fingers overlap band to band so the rim filament stays one body;
# they keep EDGE from the cover's ends and MIC_KEEP round the mic bores, so no face shows them.
INTERLOCK = dict(spine=0.6, finger=2.6, pitch=3.0, w=2.0, band=0.4, edge=1.0, mic_keep=0.6)


def aux_cover_split(c):
    """The cover in its two filaments: the rim next to the screen (frame colour) with its hidden
    interlock, and the button panel."""
    il = INTERLOCK
    sx = X_SPLIT + SEAM['rim'] + SEAM['w']             # seam's far wall
    z_lo, z_hi = Z_SCR1, Z_TOP - SEAM['d']              # under the face skin
    y0, y1 = OUT['y0'] + il['edge'], OUT['y1'] - il['edge']
    x1 = sx + il['spine']
    teeth = [bx(sx - 0.01, x1, y0, y1, z_lo, z_hi)]
    k, zt = 0, z_hi
    while zt - il['band'] > z_lo - 1e-6:
        y = y0 + (il['pitch'] / 2 if k % 2 else 0.0)
        while y < y1 - 0.5:
            teeth.append(bx(x1 - 0.01, x1 + il['finger'], y, min(y + il['w'], y1),
                            zt - il['band'], zt))
            y += il['pitch']
        k, zt = k + 1, zt - il['band']
    inner = teeth[0].fuse(*teeth[1:])
    for px, py in MIC_PORTS:
        inner -= cyl(px, py, z_lo - 1, z_hi + 1, MIC_BORE_R + il['mic_keep'])
    left = bx(X_SPLIT - 1, sx, OUT['y0'] - 1, OUT['y1'] + 1, -50, 50) + inner
    return c & left, c - left


def screw(x, y):
    """M3 x SCREW_L pan head as fitted (bought part, assembly and viewer only).
    The shank overlaps the cover's Ø2.6 pilot on purpose: that is the thread."""
    r, h = SCREW_HEAD
    return cyl(x, y, SCREW_SEAT - h, SCREW_SEAT, r) + cyl(x, y, SCREW_SEAT - 0.01, SCREW_TIP, 1.5)


def housings():
    """Female crimp housings on the right-angle headers and their cables, and the U3
    heatsink (bought parts, for the checks and the viewer)."""
    out = []
    for name, (yc, zc, w, h, l) in HOUSINGS.items():
        out.append((f'HOUSING {name}', bx(0.0, l, yc - w / 2, yc + w / 2, zc - h / 2, zc + h / 2)))
    for name, (r, pts) in CABLES.items():
        out.append((f'CABLE {name}', tube(pts, r)))
    out.append(('HEATSINK U3 22x22x10', heatsink()))
    return out


def tube(pts, r):
    """Round bundle along a polyline: cylinders joined by spheres."""
    t = None
    for a, b in zip(pts, pts[1:]):
        a, b = Vector(a), Vector(b)
        c = Solid.make_cylinder(r, (b - a).length, Plane(origin=a, z_dir=b - a))
        t = c if t is None else t + c
    for p in pts[1:-1]:
        t += Solid.make_sphere(r).moved(Location(p))
    return t


def cap(x=0.0, y=0.0):
    z0 = Z_SW_TOP
    zf = z0 + CAP['flange_t']
    return (rrect(x, y, CAP['flange'], CAP['flange'], CAP['flange_r'], z0, zf)
            + rrect(x, y, CAP['stem'], CAP['stem'], CAP['stem_r'], zf - 0.01, Z_TOP + CAP['proud']))


def _leaves(step):
    out = []

    def walk(n):
        kids = list(n.children)
        if not kids:
            if n.solids():
                g = n.moved(n.parent.global_location) if n.parent is not None else n
                out.append((n.label, g))
        for k in kids:
            walk(k)
    walk(import_step(step))
    return out


def load_boards(step):
    """Place the EDA parts in the view frame. Returns [(name, shape)]."""
    placed = []
    # Key strip: turned over about its long axis, button edge to +X, parts face to Z_AUX_TOP
    key = Location((KEY_X0 - KEY_STRIP_X1, KEY_DY + KEY_L, Z_AUX_TOP)) * Rot(180, 0, 0)
    for name, g in _leaves(step):
        if name.startswith('HDR-TH_12P'):         # H1 / H5 between the boards: wires soldered, not fitted
            continue
        if name.startswith('Board'):
            main = g & bx(-0.5, 64.5, -1, 101, -1, 2)
            placed.append(('MainPCB', main.rotate(Axis.Z, 90)))
            strip = g & bx(-17.6, KEY_STRIP_X1, -0.1, KEY_L + 0.1, -1, 2)
            placed.append(('AuxPCB', strip.moved(key)))
        elif g.bounding_box().max.X > KEY_STRIP_X1 + 0.04:
            placed.append((name, g.rotate(Axis.Z, 90)))
        else:
            placed.append((name, g.moved(key)))
    return placed + [('Screen', bx(SCR[0], SCR[1], SCR[2], SCR[3], Z_SCR0, Z_SCR1))]


def collisions(part_name, part, others, tol=1e-3):
    pb = part.bounding_box()
    hits = []
    for name, o in others:
        ob = o.bounding_box()
        if (ob.min.X > pb.max.X or ob.max.X < pb.min.X or ob.min.Y > pb.max.Y or
                ob.max.Y < pb.min.Y or ob.min.Z > pb.max.Z or ob.max.Z < pb.min.Z):
            continue
        v = sum(abs((part & so).volume) for so in o.solids())
        if v > tol:
            hits.append((name, round(v, 4)))
    print(f'{part_name}: {"OK" if not hits else hits}')
    return hits


if __name__ == '__main__':
    from build import main         # the build entry point lives in build.py
    main()
