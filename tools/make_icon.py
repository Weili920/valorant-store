"""Regenerate res/app.ico (white shopping bag on a red rounded square).

Drawn at 1024 px and downsampled to every icon size. Needs Pillow: py -m pip install pillow
Run from anywhere: py tools/make_icon.py
"""
from pathlib import Path

from PIL import Image, ImageChops, ImageDraw, ImageFilter

S = 1024
RED, WHITE = (255, 70, 85), (245, 246, 248)   # RED = the app's accent color
SIZES = [16, 20, 24, 32, 40, 48, 64, 128, 256]
OUT = Path(__file__).resolve().parent.parent / "res" / "app.ico"


def soften(m: Image.Image, r: float) -> Image.Image:
    """Round off sharp corners: blur, then threshold back to a hard mask."""
    return m.filter(ImageFilter.GaussianBlur(S * r)).point(lambda v: 255 if v > 128 else 0)


def center(m: Image.Image) -> Image.Image:
    x0, y0, x1, y1 = m.getbbox()
    return ImageChops.offset(m, int(S / 2 - (x0 + x1) / 2), int(S / 2 - (y0 + y1) / 2))


def background() -> Image.Image:
    img = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    m = Image.new("L", (S, S), 0)
    g = int(S * 0.04)
    ImageDraw.Draw(m).rounded_rectangle((g, g, S - g, S - g), radius=int(S * 0.22), fill=255)
    img.paste(Image.new("RGBA", (S, S), RED + (255,)), (0, 0), m)
    return img


def bag() -> Image.Image:
    m = Image.new("L", (S, S), 0)
    d = ImageDraw.Draw(m)
    d.rounded_rectangle((S * .26, S * .38, S * .74, S * .80), radius=int(S * .06), fill=255)
    w = int(S * .055)
    d.arc((S * .37, S * .20, S * .63, S * .52), 180, 360, fill=255, width=w)
    d.line((S * .37 + w / 2, S * .36, S * .37 + w / 2, S * .44), fill=255, width=w)
    d.line((S * .63 - w / 2, S * .36, S * .63 - w / 2, S * .44), fill=255, width=w)
    return center(soften(m, 0.008))


def main() -> None:
    img = background()
    img.paste(Image.new("RGBA", (S, S), WHITE + (255,)), (0, 0), bag())
    OUT.parent.mkdir(exist_ok=True)
    img.save(OUT, sizes=[(s, s) for s in SIZES])
    print(f"wrote {OUT} ({OUT.stat().st_size // 1024} KB)")


if __name__ == "__main__":
    main()
