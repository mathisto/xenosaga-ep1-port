"""Contact sheet of PPM frames: contact.py <out.png> <cols> <scale> <files...>"""
import sys
from PIL import Image, ImageDraw

out, cols, scale = sys.argv[1], int(sys.argv[2]), float(sys.argv[3])
files = sys.argv[4:]
ims = []
for f in files:
    im = Image.open(f).convert("RGB")
    im = im.resize((int(im.width * scale), int(im.height * scale)))
    d = ImageDraw.Draw(im)
    label = f.rsplit("/", 1)[-1].replace("frame_", "").replace(".ppm", "")
    d.rectangle([0, 0, 8 * len(label) + 4, 14], fill=(0, 0, 0))
    d.text((2, 1), label, fill=(255, 255, 0))
    ims.append(im)
w, h = ims[0].width, ims[0].height
rows = (len(ims) + cols - 1) // cols
sheet = Image.new("RGB", (cols * w, rows * h))
for i, im in enumerate(ims):
    sheet.paste(im, ((i % cols) * w, (i // cols) * h))
sheet.save(out)
