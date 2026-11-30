#!/usr/bin/env python3
"""Render a GIF of the pointer-down perspective dip.

Uses the active hyprcursor theme and the press.* values from the current
Hyprland config. The transform mirrors src/render/renderer.cpp (affine tilt
around the hotspot, same primitives as the stretch path) and the spring in
src/other/PressTilt.cpp.
"""

from __future__ import annotations

import argparse
import math
import re
import sys
import zipfile
from pathlib import Path

import cairo
from PIL import Image, ImageDraw

import gi

gi.require_version("Rsvg", "2.0")
from gi.repository import Rsvg  # noqa: E402

from morph_gif import find_config, load_svg, theme_dir  # noqa: E402

Mat = tuple[float, float, float, float, float, float] # cairo: x'=a*x+c*y+e, y'=b*x+d*y+f


# --------------------------------------------------------------------------- #
# config + theme data                                                          #
# --------------------------------------------------------------------------- #

def press_config() -> tuple[float, float, int, float]:
    angle, distance, duration, damping = 55.0, 4.0, 220, 0.85
    path = find_config()
    if not path:
        return angle, distance, duration, damping
    text = path.read_text(errors="replace")
    block = re.search(r"press\s*=\s*\{([^}]*)\}", text)
    if not block:
        return angle, distance, duration, damping
    body = block.group(1)
    for key in ("angle", "distance", "duration", "damping"):
        value = re.search(key + r"\s*=\s*([\d.]+)", body)
        if not value:
            continue
        if key == "angle":
            angle = float(value.group(1))
        elif key == "distance":
            distance = float(value.group(1))
        elif key == "duration":
            duration = int(float(value.group(1)))
        else:
            damping = float(value.group(1))
    return angle, distance, duration, damping


def cursor_hotspot(root: Path, shape: str) -> tuple[float, float]:
    with zipfile.ZipFile(root / f"{shape}.hlc") as z:
        meta = z.read("meta.hl").decode("utf-8", errors="replace")
    x = re.search(r"hotspot_x\s*=\s*([\d.]+)", meta)
    y = re.search(r"hotspot_y\s*=\s*([\d.]+)", meta)
    return (float(x.group(1)), float(y.group(1))) if x and y else (0.5, 0.5)


# --------------------------------------------------------------------------- #
# affine matrix helpers                                                        #
# --------------------------------------------------------------------------- #

def translate(x: float, y: float) -> Mat:
    return (1, 0, 0, 1, x, y)


def rotate(theta: float) -> Mat:
    c, s = math.cos(theta), math.sin(theta)
    return (c, s, -s, c, 0, 0)


def scale(x: float, y: float) -> Mat:
    return (x, 0, 0, y, 0, 0)


def mul(a: Mat, b: Mat) -> Mat:
    """a after b (b applied first)."""
    return (
        a[0] * b[0] + a[2] * b[1],
        a[1] * b[0] + a[3] * b[1],
        a[0] * b[2] + a[2] * b[3],
        a[1] * b[2] + a[3] * b[3],
        a[0] * b[4] + a[2] * b[5] + a[4],
        a[1] * b[4] + a[3] * b[5] + a[5],
    )


def press_matrix(hotspot: tuple[float, float], size: int, value: float, angle: float, distance: float) -> Mat:
    hx, hy = hotspot[0] * size, hotspot[1] * size
    dx, dy = size / 2.0 - hx, size / 2.0 - hy
    if math.hypot(dx, dy) < 1.0:
        dx, dy = 0.0, 1.0
    beta = math.pi / 2.0 - math.atan2(dy, dx)

    pitch = math.radians(angle) * value
    near = 1.0 + math.sin(pitch) / max(1.0, distance)
    foreshorten = 0.5 + 0.5 * math.cos(pitch)

    mat = mul(translate(hx, hy), rotate(-beta))
    mat = mul(mat, scale(near, near * foreshorten))
    mat = mul(mat, rotate(beta))
    return mul(mat, translate(-hx, -hy))


# --------------------------------------------------------------------------- #
# spring timeline                                                              #
# --------------------------------------------------------------------------- #

def timeline(duration: int, damping: float, step_ms: int = 20) -> list[tuple[float, int]]:
    omega = 8.0 / max(0.05, duration / 1000.0)
    zeta = min(1.0, max(0.1, damping))
    dt = 1.0 / 60.0
    frames: list[tuple[float, int]] = [(0.0, 300)]
    value = velocity = 0.0

    def run(target: float, count: int) -> None:
        nonlocal value, velocity
        for _ in range(count):
            velocity += ((target - value) * omega * omega - velocity * 2.0 * zeta * omega) * dt
            value += velocity * dt
            frames.append((min(1.0, max(0.0, value)), step_ms))

    count = max(1, round(duration / (1000.0 / 60.0)))
    run(1.0, count)
    value, velocity = 1.0, 0.0
    frames.append((1.0, 400))  # hold the press
    run(0.0, count)
    frames.append((0.0, 300))
    return frames


# --------------------------------------------------------------------------- #
# rendering                                                                    #
# --------------------------------------------------------------------------- #

def render(handle: Rsvg.Handle, w: float, h: float, size: int, hotspot: tuple[float, float], value: float, angle: float,
           distance: float, marker: bool) -> Image.Image:
    surface = cairo.ImageSurface(cairo.FORMAT_ARGB32, size, size)
    cr = cairo.Context(surface)
    cr.set_antialias(cairo.ANTIALIAS_BEST)
    cr.set_operator(cairo.OPERATOR_CLEAR)
    cr.paint()
    cr.set_operator(cairo.OPERATOR_OVER)

    cr.transform(cairo.Matrix(*press_matrix(hotspot, size, value, angle, distance)))
    cr.scale(size / w, size / h)
    viewport = Rsvg.Rectangle()
    viewport.x = viewport.y = 0
    viewport.width, viewport.height = w, h
    handle.render_document(cr, viewport)

    frame = Image.frombuffer("RGBA", (size, size), bytes(surface.get_data()), "raw", "BGRA", 0, 1).copy().convert("RGB")
    if marker:
        d = ImageDraw.Draw(frame)
        x, y = hotspot[0] * size, hotspot[1] * size
        d.ellipse((x - 2, y - 2, x + 2, y + 2), fill=(255, 80, 80))
    return frame


def main() -> int:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--size", type=int, default=200, help="frame size in pixels (default: 200)")
    p.add_argument("--shape", default="pointer", help="cursor shape to demonstrate (default: pointer)")
    p.add_argument("--theme", default=None, help="hyprcursor theme (default: HYPRCURSOR_THEME)")
    p.add_argument("--out", default="press.gif", help="output GIF path (default: press.gif)")
    p.add_argument("--no-marker", action="store_true", help="don't mark the planted hotspot")
    args = p.parse_args()

    angle, distance, duration, damping = press_config()
    theme = args.theme or __import__("os").environ.get("HYPRCURSOR_THEME") or "Adwaita-HyprCursor"
    root = theme_dir(theme)
    if not root:
        print(f"error: no hyprcursor theme directory for '{theme}'", file=sys.stderr)
        return 1

    svg = load_svg(root, args.shape)
    if not svg:
        print(f"error: no SVG for '{args.shape}'", file=sys.stderr)
        return 1
    handle = Rsvg.Handle.new_from_data(svg.encode("utf-8"))
    hotspot = cursor_hotspot(root, args.shape)

    frames = [render(handle, handle.props.width, handle.props.height, args.size, hotspot, value, angle, distance, not args.no_marker)
              for value, _ in timeline(duration, damping)]
    durations = [ms for _, ms in timeline(duration, damping)]

    out = Path(args.out)
    out.parent.mkdir(parents=True, exist_ok=True)
    frames[0].save(out, save_all=True, append_images=frames[1:], duration=durations, loop=0, disposal=2, optimize=True)
    print(f"wrote {out}: {len(frames)} frames, {sum(durations)}ms, {args.size}x{args.size}, "
          f"angle={angle} distance={distance} duration={duration} damping={damping}, hotspot={hotspot}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
