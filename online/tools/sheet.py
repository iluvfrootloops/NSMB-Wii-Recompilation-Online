# A contact sheet of capture.ps1's screenshots: each row one moment, client 1's view then client 2's.
#   python tools/sheet.py out.png [first last step] [x0 y0 x1 y1 (fractions of the frame)] [width]
import sys
from PIL import Image

out = sys.argv[1]
a = [float(v) for v in sys.argv[2:]]
first, last, step = (int(a[0]), int(a[1]), int(a[2])) if len(a) >= 3 else (0, 23, 2)
x0, y0, x1, y1 = a[3:7] if len(a) >= 7 else (0.0, 0.4, 1.0, 1.0)
tw = int(a[7]) if len(a) >= 8 else 480
logs = __file__.replace("tools/sheet.py", "logs/").replace("tools\\sheet.py", "logs\\")
frames = list(range(first, last + 1, step))
w, h = Image.open(f"{logs}fast_a{frames[0]}.png").size
cw, ch = int(w * (x1 - x0)), int(h * (y1 - y0))
th = int(tw * ch / cw)
sheet = Image.new("RGB", (tw * 2 + 6, (th + 4) * len(frames)), (0, 0, 0))
for r, i in enumerate(frames):
    for j, pre in enumerate("ab"):
        try:
            im = Image.open(f"{logs}fast_{pre}{i}.png").convert("RGB")
        except OSError:
            continue
        im = im.crop((int(w * x0), int(h * y0), int(w * x0) + cw, int(h * y0) + ch)).resize((tw, th))
        sheet.paste(im, (j * (tw + 6), r * (th + 4)))
sheet.save(out)
