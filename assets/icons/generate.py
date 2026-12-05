#!/usr/bin/env python3
"""Regenerate LoopMind's icon files on macOS with sips and Pillow."""

from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory
from xml.etree import ElementTree as ET

from PIL import Image


icons = Path(__file__).resolve().parent
svg_namespace = "http://www.w3.org/2000/svg"
ET.register_namespace("", svg_namespace)
mark = ET.parse(icons.parent / "LoopMindMark.svg").getroot()
tile = '<rect width="128" height="128" fill="#171A20"/>'
desktop_tile = (
    '<rect x="5" y="5" width="118" height="118" rx="28" '
    'fill="#171A20" stroke="#353946" stroke-width="2"/>'
)


def render(size, background="", mark_scale=1.0, opaque=False):
    paths = "".join(ET.tostring(path, encoding="unicode") for path in mark)
    inset = 64 * (1 - mark_scale)
    svg = (
        f'<svg xmlns="{svg_namespace}" width="{size * 2}" height="{size * 2}" '
        f'viewBox="{mark.attrib["viewBox"]}">{background}'
        f'<g transform="translate({inset} {inset}) scale({mark_scale})">{paths}</g></svg>'
    )
    with TemporaryDirectory() as directory:
        source = Path(directory, "icon.svg")
        raster = source.with_suffix(".png")
        source.write_text(svg, encoding="utf-8")
        subprocess.run(
            ["sips", "-s", "format", "png", str(source), "--out", str(raster)],
            check=True,
            stdout=subprocess.DEVNULL,
        )
        with Image.open(raster) as image:
            return image.convert("RGB" if opaque else "RGBA").resize(
                (size, size), Image.Resampling.LANCZOS
            )


if __name__ == "__main__":
    for size in (128, 512):
        render(size, desktop_tile, 0.86).save(icons / f"desktop-{size}.png")
    render(1024, tile, 0.82, opaque=True).save(icons / "ios-1024.png")

    # 108 dp at xxxhdpi. The foreground sits inside the 66 dp safe circle.
    Image.new("RGB", (432, 432), "#171A20").save(icons / "android-background.png")
    render(432, mark_scale=0.68).save(icons / "android-foreground.png")

    for size in (180, 192, 512):
        render(size, tile, 0.72, opaque=True).save(icons / f"web-{size}.png")
    render(48, desktop_tile, 0.92).save(
        icons / "favicon.ico", sizes=[(16, 16), (32, 32), (48, 48)]
    )
