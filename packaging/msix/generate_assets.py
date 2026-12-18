"""Generate Microsoft Store / MSIX PNG visual assets from host/resources/tonemap.ico."""

from __future__ import annotations

import pathlib
from PIL import Image

ROOT = pathlib.Path(__file__).resolve().parents[2]
ICO_PATH = ROOT / "host" / "resources" / "tonemap.ico"
OUT_DIR = ROOT / "packaging" / "msix" / "Assets"


def load_base_icon() -> Image.Image:
    ico = Image.open(ICO_PATH)
    # Pillow loads ICO frames; pick the largest available frame (256x256)
    best = ico.convert("RGBA")
    if hasattr(ico, "ico"):
        sizes = sorted(ico.ico.sizes(), key=lambda s: s[0] * s[1], reverse=True)
        if sizes:
            best = ico.ico.getimage(sizes[0]).convert("RGBA")
    return best


def make_padded_tile(base: Image.Image, width: int, height: int, fill_ratio: float) -> Image.Image:
    canvas = Image.new("RGBA", (width, height), (0, 0, 0, 0))
    icon_dim = max(1, int(round(min(width, height) * fill_ratio)))
    resized = base.resize((icon_dim, icon_dim), Image.Resampling.LANCZOS)
    x = (width - icon_dim) // 2
    y = (height - icon_dim) // 2
    canvas.alpha_composite(resized, (x, y))
    return canvas


def main() -> None:
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    base = load_base_icon()

    specs: list[tuple[str, int, int, float]] = [
        # Store listing logo
        ("StoreLogo.png", 50, 50, 0.86),
        ("StoreLogo.scale-200.png", 100, 100, 0.86),
        # App list / Taskbar icon (44x44)
        ("Square44x44Logo.png", 44, 44, 0.88),
        ("Square44x44Logo.scale-200.png", 88, 88, 0.88),
        ("Square44x44Logo.targetsize-24.png", 24, 24, 0.92),
        ("Square44x44Logo.targetsize-24_altform-unplated.png", 24, 24, 0.92),
        ("Square44x44Logo.targetsize-48.png", 48, 48, 0.92),
        ("Square44x44Logo.targetsize-48_altform-unplated.png", 48, 48, 0.92),
        ("Square44x44Logo.targetsize-256_altform-unplated.png", 256, 256, 0.92),
        # Start tiles
        ("Square71x71Logo.png", 71, 71, 0.66),
        ("Square71x71Logo.scale-200.png", 142, 142, 0.66),
        ("Square150x150Logo.png", 150, 150, 0.56),
        ("Square150x150Logo.scale-200.png", 300, 300, 0.56),
        ("Wide310x150Logo.png", 310, 150, 0.58),
        ("Wide310x150Logo.scale-200.png", 620, 300, 0.58),
        ("Square310x310Logo.png", 310, 310, 0.48),
        ("Square310x310Logo.scale-200.png", 620, 620, 0.48),
    ]

    for filename, w, h, ratio in specs:
        img = make_padded_tile(base, w, h, ratio)
        img.save(OUT_DIR / filename, format="PNG", optimize=True)

    print(f"Generated {len(specs)} MSIX assets in {OUT_DIR}")


if __name__ == "__main__":
    main()
