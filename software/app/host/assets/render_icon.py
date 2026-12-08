# Render the icon SVGs with headless Edge, build kvmpanel.ico and a preview sheet.
# python software/app/host/assets/render_icon.py software/app/host/assets build/icon
import subprocess, sys, pathlib
from PIL import Image, ImageDraw
root = pathlib.Path(sys.argv[1]); out = pathlib.Path(sys.argv[2])
edge = r"C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe"
def render(svg, px, name):
    html = out / f"{name}.html"
    html.write_text(f'<html><body style="margin:0;background:transparent"><img src="{(root/svg).as_uri()}" width="{px}" height="{px}" style="display:block"></body></html>', encoding="utf-8")
    png = out / f"{name}.png"
    subprocess.run([edge, "--headless=new", "--disable-gpu", "--hide-scrollbars", f"--screenshot={png}",
                    f"--window-size={px},{px}", "--default-background-color=00000000",
                    f"--user-data-dir={out/'profile'}", html.as_uri()], check=True, capture_output=True, timeout=60)
    return Image.open(png).convert("RGBA").crop((0, 0, px, px))
big = render("kvmpanel.svg", 1024, "big")
small = render("kvmpanel-small.svg", 256, "small")
sizes = {}
for s in (256, 128, 64, 48):
    sizes[s] = big.resize((s, s), Image.LANCZOS)
for s in (32, 24, 20, 16):
    sizes[s] = small.resize((s, s), Image.LANCZOS)
order = [256, 128, 64, 48, 32, 24, 20, 16]
sizes[256].save(root / "kvmpanel.ico", sizes=[(s, s) for s in order], append_images=[sizes[s] for s in order[1:]])
sizes[256].save(root / "kvmpanel-256.png")
# preview: light and dark rows, each size at 1x, plus 4x zoom of the 16 and 32 px images
W, H = 1180, 560
sheet = Image.new("RGBA", (W, H), "#FFFFFF")
d = ImageDraw.Draw(sheet)
for row, bg in enumerate(("#F2F5F9", "#1F1F1F")):
    y0 = row * 280
    d.rectangle((0, y0, W, y0 + 280), fill=bg)
    x = 30
    for s in order:
        img = sizes[s]
        sheet.alpha_composite(img, (x, y0 + 20 + (256 - s) // 2 if s < 256 else y0 + 12))
        x += s + 24
    for s in (32, 16):
        z = sizes[s].resize((s * 4, s * 4), Image.NEAREST)
        sheet.alpha_composite(z, (x, y0 + 140 - s * 2))
        x += s * 4 + 20
sheet.save(out / "preview.png")
print("ok", (root / "kvmpanel.ico").stat().st_size)
