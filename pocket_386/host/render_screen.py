#!/usr/bin/env python3
"""Turn a screen saved by drive.py ('snap:<name>') into a PNG, in the 16
colours the board sent.   uv run --with pillow host/render_screen.py results/*.json"""
import json, sys
from PIL import Image, ImageDraw, ImageFont

PAL = {'black': (0, 0, 0), 'red': (170, 0, 0), 'green': (0, 170, 0),
       'brown': (170, 85, 0), 'blue': (0, 0, 170), 'magenta': (170, 0, 170),
       'cyan': (0, 170, 170), 'white': (170, 170, 170),
       'brightblack': (85, 85, 85), 'brightred': (255, 85, 85),
       'brightgreen': (85, 255, 85), 'brightbrown': (255, 255, 85),
       'brightblue': (85, 85, 255), 'brightmagenta': (255, 85, 255),
       'brightcyan': (85, 255, 255), 'brightwhite': (255, 255, 255)}
FONTS = ['/System/Library/Fonts/Menlo.ttc',
         '/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf']

def colour(name, default):
    if name == 'default':
        return default
    if isinstance(name, str) and len(name) == 6:
        try:
            return tuple(int(name[i:i + 2], 16) for i in (0, 2, 4))
        except ValueError:
            pass
    return PAL.get(name, default)

def render(path):
    d = json.load(open(path))
    font = None
    for f in FONTS:
        try:
            font = ImageFont.truetype(f, 20)
            break
        except OSError:
            pass
    font = font or ImageFont.load_default()
    cw, ch = 12, 24
    rows = d['rows']
    img = Image.new('RGB', (cw * len(rows[0]) + 24, ch * len(rows) + 24), (0, 0, 0))
    dr = ImageDraw.Draw(img)
    for y, row in enumerate(rows):
        for x, (c, fg, bg, bold) in enumerate(row):
            fgc = colour(fg, PAL['white'])
            bgc = colour(bg, PAL['black'])
            x0, y0 = 12 + x * cw, 12 + y * ch
            dr.rectangle([x0, y0, x0 + cw - 1, y0 + ch - 1], fill=bgc)
            if c.strip():
                dr.text((x0, y0 + 1), c, font=font, fill=fgc)
    out = path.rsplit('.', 1)[0] + '.png'
    img.save(out)
    print(out)

for p in sys.argv[1:]:
    render(p)
