"""Build EadConfig.ico and AppIcon.png from the SVG sources.

Usage (from anywhere):
    python Assets/icon-src/build_icons.py

Requires Pillow and Microsoft Edge (or Chrome) for SVG rasterisation. Each size
range has its own artwork: 16 px uses EadIcon.micro.svg (two sound bars),
20/24 px use EadIcon.small.svg, and 32 px and up use EadIcon.svg.
"""
from __future__ import annotations

import io
import os
import shutil
import struct
import subprocess
import tempfile
from pathlib import Path

from PIL import Image

SRC = Path(__file__).resolve().parent
ASSETS = SRC.parent
REGULAR_SVG = SRC / "EadIcon.svg"
SMALL_SVG = SRC / "EadIcon.small.svg"
MICRO_SVG = SRC / "EadIcon.micro.svg"
ICO_PATH = ASSETS / "EadConfig.ico"
PNG_PATH = ASSETS / "AppIcon.png"
TITLEBAR_PNG_PATH = ASSETS / "AppIconTitleBar.png"

SMALL_SIZES = (16, 20, 24)
LARGE_SIZES = (32, 40, 48, 64, 128, 256)


def find_browser() -> str:
    env = os.environ.get("A2DP_ICON_BROWSER")
    candidates = [
        env,
        shutil.which("msedge"),
        shutil.which("chrome"),
        r"C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe",
        r"C:\Program Files\Microsoft\Edge\Application\msedge.exe",
        r"C:\Program Files\Google\Chrome\Application\chrome.exe",
    ]
    for path in candidates:
        if path and Path(path).exists():
            return path
    raise SystemExit("No Chromium browser found; set A2DP_ICON_BROWSER to msedge.exe/chrome.exe")


def render_svg(browser: str, svg: Path, size: int) -> bytes:
    """Rasterise the SVG at exactly size x size with a transparent background."""
    with tempfile.TemporaryDirectory(prefix="a2dp-icon-") as tmp:
        tmp_path = Path(tmp)
        html = tmp_path / "page.html"
        png = tmp_path / "out.png"
        html.write_text(
            "<!doctype html><html><head><style>"
            "html,body{margin:0;background:transparent;overflow:hidden}"
            f"img{{display:block;width:{size}px;height:{size}px}}"
            f'</style></head><body><img src="{svg.as_uri()}"></body></html>',
            encoding="utf-8",
        )
        subprocess.run(
            [
                browser,
                "--headless=new",
                "--disable-gpu",
                "--hide-scrollbars",
                "--force-device-scale-factor=1",
                "--default-background-color=00000000",
                f"--window-size={size},{size}",
                f"--screenshot={png}",
                html.as_uri(),
            ],
            check=True,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            timeout=60,
        )
        if not png.exists():
            raise RuntimeError(f"browser produced no screenshot for {svg.name}@{size}px")
        im = Image.open(png).convert("RGBA")
        if im.size != (size, size):
            raise RuntimeError(f"expected {size}x{size}, got {im.size}")
        return png.read_bytes()


def dib_frame(im: Image.Image) -> bytes:
    """32-bit BITMAPINFOHEADER + bottom-up BGRA XOR mask + 1-bit AND mask."""
    w, h = im.size
    rgba = im.convert("RGBA")
    pixels = rgba.tobytes("raw", "BGRA")
    stride = w * 4
    rows = [pixels[y * stride:(y + 1) * stride] for y in range(h)]
    xor_mask = b"".join(reversed(rows))

    mask_stride = ((w + 31) // 32) * 4
    alpha = rgba.getchannel("A").tobytes()
    mask_rows = []
    for y in range(h - 1, -1, -1):
        row = bytearray(mask_stride)
        for x in range(w):
            if alpha[y * w + x] == 0:
                row[x // 8] |= 0x80 >> (x % 8)
        mask_rows.append(bytes(row))
    and_mask = b"".join(mask_rows)

    header = struct.pack(
        "<IiiHHIIiiII",
        40,          # biSize
        w,           # biWidth
        h * 2,       # biHeight (XOR + AND)
        1,           # biPlanes
        32,          # biBitCount
        0,           # biCompression = BI_RGB
        len(xor_mask) + len(and_mask),
        0, 0, 0, 0,
    )
    return header + xor_mask + and_mask


def pack_ico(frames: list[tuple[int, bytes]], out: Path) -> None:
    """Write a multi-resolution ICO; 256 px uses PNG, smaller frames use DIB."""
    count = len(frames)
    offset = 6 + 16 * count
    entries = []
    blobs = []
    for size, data in frames:
        dim = 0 if size >= 256 else size
        entries.append(struct.pack("<BBBBHHII", dim, dim, 0, 0, 1, 32, len(data), offset))
        blobs.append(data)
        offset += len(data)
    out.write_bytes(struct.pack("<HHH", 0, 1, count) + b"".join(entries) + b"".join(blobs))


def main() -> None:
    browser = find_browser()
    frames: list[tuple[int, bytes]] = []
    for size in sorted(SMALL_SIZES + LARGE_SIZES):
        if size == 16:
            svg = MICRO_SVG
        elif size in SMALL_SIZES:
            svg = SMALL_SVG
        else:
            svg = REGULAR_SVG
        png_bytes = render_svg(browser, svg, size)
        frames.append((size, png_bytes))
        print(f"rendered {size:>3}px from {svg.name}")

    ico_frames: list[tuple[int, bytes]] = []
    for size, png_bytes in frames:
        if size >= 256:
            ico_frames.append((size, png_bytes))
        else:
            ico_frames.append((size, dib_frame(Image.open(io.BytesIO(png_bytes)))))
    pack_ico(ico_frames, ICO_PATH)

    png_256 = dict(frames)[256]
    PNG_PATH.write_bytes(png_256)
    # The custom title bar shows the icon at ~28 epx, so use the bolder small-size
    # artwork there; the regular 256 px master looks too thin when downscaled that far.
    TITLEBAR_PNG_PATH.write_bytes(render_svg(browser, SMALL_SVG, 256))

    with Image.open(ICO_PATH) as ico:
        sizes = sorted(ico.info.get("sizes", []))
    print(f"wrote {ICO_PATH.name} ({ICO_PATH.stat().st_size} bytes, frames: {sizes})")
    print(f"wrote {PNG_PATH.name} ({PNG_PATH.stat().st_size} bytes)")
    print(f"wrote {TITLEBAR_PNG_PATH.name} ({TITLEBAR_PNG_PATH.stat().st_size} bytes)")


if __name__ == "__main__":
    main()
