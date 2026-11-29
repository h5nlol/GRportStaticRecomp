# Generates launcher icons from android/icon/cat_source.png on a white background (legacy + adaptive).
from PIL import Image, ImageDraw
import os
root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
res = os.path.join(root, 'app', 'src', 'main', 'res')
src = Image.open(os.path.join(root, 'icon', 'cat_source.png')).convert('RGBA')
# centre by the visual bounding box (solid pixels), not by the canvas
cat = src.crop(src.getchannel('A').point(lambda v: 255 if v > 128 else 0).getbbox())
dens = {'mdpi': 1.0, 'hdpi': 1.5, 'xhdpi': 2.0, 'xxhdpi': 3.0, 'xxxhdpi': 4.0}
def fit(img, box, frac):
    w, h = img.size; s = box * frac / max(w, h)
    return img.resize((max(1, round(w * s)), max(1, round(h * s))), Image.LANCZOS)
for d, k in dens.items():
    out = os.path.join(res, 'mipmap-' + d); os.makedirs(out, exist_ok=True)
    # legacy icon 48dp, cat fills ~78%
    n = round(48 * k); c = fit(cat, n, 0.78)
    base = Image.new('RGBA', (n, n), (255, 255, 255, 255)); base.alpha_composite(c, ((n - c.width) // 2, (n - c.height) // 2))
    base.convert('RGB').save(os.path.join(out, 'ic_launcher.png'))
    # round
    mask = Image.new('L', (n * 4, n * 4), 0); ImageDraw.Draw(mask).ellipse((0, 0, n * 4 - 1, n * 4 - 1), fill=255)
    mask = mask.resize((n, n), Image.LANCZOS)
    rnd = Image.new('RGBA', (n, n), (255, 255, 255, 0)); rnd.paste(base, (0, 0), mask); rnd.save(os.path.join(out, 'ic_launcher_round.png'))
    # adaptive foreground 108dp: cat height 58dp (0.54), its farthest point stays inside the 72dp visible circle
    m = round(108 * k); c = fit(cat, m, 0.54)
    fg = Image.new('RGBA', (m, m), (0, 0, 0, 0)); fg.alpha_composite(c, ((m - c.width) // 2, (m - c.height) // 2))
    fg.save(os.path.join(out, 'ic_launcher_foreground.png'))
os.makedirs(os.path.join(res, 'mipmap-anydpi-v26'), exist_ok=True)
xml = '<?xml version="1.0" encoding="utf-8"?>\n<adaptive-icon xmlns:android="http://schemas.android.com/apk/res/android">\n    <background android:drawable="@color/ic_launcher_background"/>\n    <foreground android:drawable="@mipmap/ic_launcher_foreground"/>\n</adaptive-icon>\n'
for n in ('ic_launcher.xml', 'ic_launcher_round.xml'):
    open(os.path.join(res, 'mipmap-anydpi-v26', n), 'w').write(xml)
open(os.path.join(res, 'values', 'ic_launcher_background.xml'), 'w').write('<?xml version="1.0" encoding="utf-8"?>\n<resources>\n    <color name="ic_launcher_background">#FFFFFF</color>\n</resources>\n')
print('icons done')
