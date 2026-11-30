#!/usr/bin/env python3
"""Render a GIF of the cursor morphing between server-side shapes.

This reproduces the rendering done by hypr-dynamic-cursors' morph feature:

* outlines are extracted from the active hyprcursor theme's SVG cursors with
  the same path flattening / resampling / alignment as src/morph/SvgOutline.cpp
* transitions use a damped-spring easing like src/morph/Morph.cpp, with the
  morph duration read from the current Hyprland config
* morph frames are rasterised with Cairo exactly like MorphHandler::rasterize
  (black fill, white stroke, size/24 stroke width)
* once the spring settles the cursor is handed back to the theme, so the
  resting frames show the actual SVG artwork (with its outline and shadow)

Example (the states used for the bundled morph.gif):

    python3 tools/morph_gif.py --size 200 --delay 0.5 --out morph.gif \
        alias all-scroll auto cell ...
"""

from __future__ import annotations

import argparse
import math
import os
import re
import sys
import zipfile
from pathlib import Path

import cairo
from PIL import Image

import gi

gi.require_version("Rsvg", "2.0")
from gi.repository import Rsvg  # noqa: E402

SAMPLES = 96
FPS_DT = 1.0 / 60.0  # the plugin integrates the spring with a fixed 1/60 s step


# --------------------------------------------------------------------------- #
# current configuration                                                        #
# --------------------------------------------------------------------------- #

def find_config() -> Path | None:
    candidates = [
        Path(os.environ.get("HYPR_CONFIG", "")).expanduser(),
        Path("~/.config/hypr/hyprland.lua").expanduser(),
        Path("~/.config/hypr/hyprland.conf").expanduser(),
    ]
    for p in candidates:
        if p and p.is_file():
            return p
    return None


def config_morph() -> tuple[int, bool]:
    """Return (duration_ms, enabled) from the active plugin config."""
    duration, enabled = 150, True
    path = find_config()
    if not path:
        return duration, enabled
    text = path.read_text(errors="replace")
    block = re.search(r"morph\s*=\s*\{([^}]*)\}", text)
    if block:
        body = block.group(1)
        if (m := re.search(r"duration\s*=\s*(\d+)", body)):
            duration = int(m.group(1))
        if (m := re.search(r"enabled\s*=\s*(true|false)", body)):
            enabled = m.group(1) == "true"
    return duration, enabled


def theme_dir(theme: str) -> Path | None:
    roots = [Path("~/.local/share/icons").expanduser()]
    roots += [Path(p) for p in os.environ.get("XDG_DATA_DIRS", "/usr/local/share:/usr/share").split(":")]
    for root in roots:
        p = root / theme / "hyprcursors"
        if p.is_dir():
            return p
    return None


def load_svg(root: Path, shape: str) -> str | None:
    """Read the first SVG inside a hyprcursor .hlc archive."""
    # protocol aliases with no dedicated theme entry
    shape = {"auto": "default", "left_ptr": "default", "arrow": "default"}.get(shape, shape)
    archive = root / f"{shape}.hlc"
    if not archive.is_file():
        return None
    with zipfile.ZipFile(archive) as z:
        names = [n for n in z.namelist() if n.endswith(".svg")]
        if not names:
            return None
        return z.read(names[0]).decode("utf-8", errors="replace")


# --------------------------------------------------------------------------- #
# SVG outline extraction (port of src/morph/SvgOutline.cpp)                    #
# --------------------------------------------------------------------------- #

def find_tags(svg: str, tag: str) -> list[str]:
    out, pos = [], 0
    while True:
        pos = svg.find("<" + tag, pos)
        if pos < 0:
            break
        end = svg.find(">", pos)
        if end < 0:
            break
        out.append(svg[pos : end + 1])
        pos = end + 1
    return out


def attribute(tag: str, name: str) -> str:
    pos = tag.find(name + '="')
    if pos < 0:
        pos = tag.find(name + "='")
    if pos < 0:
        return ""
    start = tag.find('"', pos)
    if start < 0 or tag.find("'", pos) >= 0 and tag.find("'", pos) < start:
        start = tag.find("'", pos)
    if start < 0 or start + 1 >= len(tag):
        return ""
    quote = tag[start]
    end = tag.find(quote, start + 1)
    if end < 0:
        return ""
    return tag[start + 1 : end]


NUMBER_RE = re.compile(r"[-+]?(?:\d*\.\d+|\d+\.?)(?:[eE][-+]?\d+)?")
Vec = tuple[float, float]


class PathParser:
    """Minimal SVG path parser/flattening, mirroring CPathParser in the plugin."""

    def __init__(self, d: str):
        self.d, self.pos = d, 0
        self.numbers: list[float] = []
        self.path: list[Vec] = []
        self.paths: list[list[Vec]] = []
        self.cur: Vec = (0.0, 0.0)
        self.start: Vec = (0.0, 0.0)
        self.prev_ctrl: Vec = (0.0, 0.0)

    def _skip_ws(self) -> None:
        while self.pos < len(self.d) and self.d[self.pos] in " \t\n\r,":
            self.pos += 1

    def _number(self) -> float | None:
        self._skip_ws()
        if self.pos >= len(self.d) or self.d[self.pos].isalpha():
            return None
        m = NUMBER_RE.match(self.d, self.pos)
        if not m:
            return None
        self.pos = m.end()
        v = float(m.group())
        self.numbers.append(v)
        return v

    def _point(self) -> Vec | None:
        x, y = self._number(), self._number()
        return None if x is None or y is None else (x, y)

    def _cubic(self, p0: Vec, p1: Vec, p2: Vec, p3: Vec) -> None:
        for i in range(1, 17):
            t, u = i / 16.0, 1 - i / 16.0
            self.path.append(
                (
                    u**3 * p0[0] + 3 * u * u * t * p1[0] + 3 * u * t * t * p2[0] + t**3 * p3[0],
                    u**3 * p0[1] + 3 * u * u * t * p1[1] + 3 * u * t * t * p2[1] + t**3 * p3[1],
                )
            )

    def _quad(self, p0: Vec, p1: Vec, p2: Vec) -> None:
        for i in range(1, 13):
            t, u = i / 12.0, 1 - i / 12.0
            self.path.append(
                (u * u * p0[0] + 2 * u * t * p1[0] + t * t * p2[0], u * u * p0[1] + 2 * u * t * p1[1] + t * t * p2[1])
            )

    def parse(self) -> list[list[Vec]]:
        cmd = ""
        while True:
            self._skip_ws()
            if self.pos >= len(self.d):
                break
            if self.d[self.pos].isalpha():
                cmd = self.d[self.pos]
                self.pos += 1

            relative = cmd.islower()
            up = cmd.upper()
            if up == "M":
                p = self._point()
                if p is None:
                    break
                if relative:
                    p = (p[0] + self.cur[0], p[1] + self.cur[1])
                self.cur = self.start = p
                self.path = [p]
                cmd = "l" if relative else "L"  # implicit line-to after M
            elif up == "L":
                p = self._point()
                if p is None:
                    break
                if relative:
                    p = (p[0] + self.cur[0], p[1] + self.cur[1])
                self.cur = p
                self.path.append(p)
            elif up == "H":
                v = self._number()
                if v is None:
                    break
                self.cur = (self.cur[0] + v if relative else v, self.cur[1])
                self.path.append(self.cur)
            elif up == "V":
                v = self._number()
                if v is None:
                    break
                self.cur = (self.cur[0], self.cur[1] + v if relative else v)
                self.path.append(self.cur)
            elif up in ("C", "S"):
                if up == "C":
                    c1, c2, p = self._point(), self._point(), self._point()
                    if None in (c1, c2, p):
                        break
                    if relative:
                        c1 = (c1[0] + self.cur[0], c1[1] + self.cur[1])
                        c2 = (c2[0] + self.cur[0], c2[1] + self.cur[1])
                        p = (p[0] + self.cur[0], p[1] + self.cur[1])
                else:
                    c2, p = self._point(), self._point()
                    if None in (c2, p):
                        break
                    c1 = (2 * self.cur[0] - self.prev_ctrl[0], 2 * self.cur[1] - self.prev_ctrl[1])
                    if relative:
                        c2 = (c2[0] + self.cur[0], c2[1] + self.cur[1])
                        p = (p[0] + self.cur[0], p[1] + self.cur[1])
                self._cubic(self.cur, c1, c2, p)
                self.prev_ctrl = c2
                self.cur = p
            elif up in ("Q", "T"):
                if up == "Q":
                    c, p = self._point(), self._point()
                    if None in (c, p):
                        break
                    if relative:
                        c = (c[0] + self.cur[0], c[1] + self.cur[1])
                        p = (p[0] + self.cur[0], p[1] + self.cur[1])
                else:
                    p = self._point()
                    if p is None:
                        break
                    c = (2 * self.cur[0] - self.prev_ctrl[0], 2 * self.cur[1] - self.prev_ctrl[1])
                    if relative:
                        p = (p[0] + self.cur[0], p[1] + self.cur[1])
                self._quad(self.cur, c, p)
                self.prev_ctrl, self.cur = c, p
            elif up == "A":
                for _ in range(7):
                    if self._number() is None:
                        break
                if len(self.numbers) < 2:
                    break
                end = (self.numbers[-2], self.numbers[-1])
                if relative:
                    end = (end[0] + self.cur[0], end[1] + self.cur[1])
                self.cur = end
                self.path.append(end)
            elif up == "Z":
                if len(self.path) > 2:
                    self.paths.append(self.path)
                self.path = []
                self.cur = self.start
                cmd = ""
            else:
                self.pos += 1  # unknown command: avoid looping

        if len(self.path) > 2:
            self.paths.append(self.path)
        return self.paths


def area(pts: list[Vec]) -> float:
    if len(pts) < 3:
        return 0.0
    return 0.5 * sum(pts[i][0] * pts[(i + 1) % len(pts)][1] - pts[(i + 1) % len(pts)][0] * pts[i][1] for i in range(len(pts)))


def resample_closed(pts: list[Vec], n: int) -> list[Vec]:
    if len(pts) < 2 or n < 3:
        return []
    cumulative = [0.0]
    for i in range(len(pts)):
        a, b = pts[i], pts[(i + 1) % len(pts)]
        cumulative.append(cumulative[-1] + math.hypot(b[0] - a[0], b[1] - a[1]))
    total = cumulative[-1]
    if total <= 0:
        return []
    out, seg = [], 0
    for i in range(n):
        target = total * i / n
        while seg + 1 < len(cumulative) and cumulative[seg + 1] < target:
            seg += 1
        length = cumulative[seg + 1] - cumulative[seg]
        t = (target - cumulative[seg]) / length if length > 0 else 0.0
        a, b = pts[seg], pts[(seg + 1) % len(pts)]
        out.append((a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t))
    return out


def extract_outline(svg: str, samples: int = SAMPLES) -> list[Vec] | None:
    svgs = find_tags(svg, "svg")
    if not svgs:
        return None
    vb = [float(x) for x in re.findall(r"-?\d*\.?\d+", attribute(svgs[0], "viewBox"))[:4]]
    if len(vb) != 4 or vb[2] <= 0 or vb[3] <= 0:
        vb = [0.0, 0.0, float(attribute(svgs[0], "width") or 0), float(attribute(svgs[0], "height") or 0)]
    if vb[2] <= 0 or vb[3] <= 0:
        return None

    best_d, best_area = "", 0.0
    for tag in find_tags(svg, "path"):
        d = attribute(tag, "d")
        if not d:
            continue
        parsed = PathParser(d).parse()
        a = max((abs(area(sub)) for sub in parsed), default=0.0)
        is_main = 'stroke="white"' in tag or "stroke='white'" in tag
        # Some themes (e.g. grab/grabbing) use white strokes for open detail
        # lines with no enclosed area; those cannot be silhouettes, so fall
        # back to the largest filled path instead of an empty outline.
        main_silhouette = is_main and a > 1e-6
        if main_silhouette or a > best_area:
            best_d, best_area = d, a
            if main_silhouette:
                break
    if not best_d:
        return None

    subpaths = PathParser(best_d).parse()
    silhouette = max(subpaths, key=lambda s: abs(area(s)), default=[])
    if len(silhouette) < 3:
        return None

    pts = [((x - vb[0]) / vb[2], (y - vb[1]) / vb[3]) for x, y in silhouette]
    points = resample_closed(pts, samples)
    if len(points) != samples:
        return None
    if area(points) < 0:
        points.reverse()
    cx = sum(p[0] for p in points) / samples
    cy = sum(p[1] for p in points) / samples
    start = min(range(samples), key=lambda i: math.atan2(points[i][1] - cy, points[i][0] - cx))
    return points[start:] + points[:start]


# --------------------------------------------------------------------------- #
# animation + rasterisation                                                    #
# --------------------------------------------------------------------------- #

def interp(a: list[Vec], b: list[Vec], t: float) -> list[Vec]:
    if len(a) != len(b):
        return b
    return [(x + (xx - x) * t, y + (yy - y) * t) for (x, y), (xx, yy) in zip(a, b)]


def spring_values(duration_ms: int) -> list[float]:
    """Progress values actually drawn during a morph (dt = 1/60).

    MorphHandler::onTick stops and hands the cursor back to the theme as soon
    as the spring reaches 0.99, so that final step is never rasterised.
    """
    omega = 6.6 / (duration_ms / 1000.0)
    k, damping = omega * omega, 2.0 * omega
    value = velocity = 0.0
    out = []
    while value < 0.99 and len(out) < 600:
        velocity += ((1.0 - value) * k - velocity * damping) * FPS_DT
        value += velocity * FPS_DT
        if value >= 0.99:
            break
        out.append(min(1.0, max(0.0, value)))
    return out


def render_frame(outline: list[Vec], size: int) -> Image.Image:
    surface = cairo.ImageSurface(cairo.FORMAT_ARGB32, size, size)
    cr = cairo.Context(surface)
    cr.set_antialias(cairo.ANTIALIAS_BEST)
    cr.set_operator(cairo.OPERATOR_CLEAR)
    cr.paint()
    cr.set_operator(cairo.OPERATOR_OVER)
    cr.move_to(outline[0][0] * size, outline[0][1] * size)
    for x, y in outline[1:]:
        cr.line_to(x * size, y * size)
    cr.close_path()
    cr.set_source_rgba(0, 0, 0, 1)
    cr.fill_preserve()
    cr.set_source_rgba(1, 1, 1, 1)
    cr.set_line_width(max(1.0, size / 24.0))
    cr.stroke()
    im = Image.frombuffer("RGBA", (size, size), bytes(surface.get_data()), "raw", "BGRA", 0, 1)
    frame = im.copy()  # detach from the surface's memory
    return frame.convert("RGB")


def render_svg_frame(svg: str, size: int) -> Image.Image:
    """Render the theme's real cursor artwork once the morph has settled."""
    handle = Rsvg.Handle.new_from_data(svg.encode("utf-8"))
    surface = cairo.ImageSurface(cairo.FORMAT_ARGB32, size, size)
    cr = cairo.Context(surface)
    cr.set_antialias(cairo.ANTIALIAS_BEST)
    cr.set_operator(cairo.OPERATOR_CLEAR)
    cr.paint()
    cr.set_operator(cairo.OPERATOR_OVER)
    # Map the SVG viewport onto the whole frame, just like the outline path is
    # normalised to 0..1 of the viewBox, so the cursor does not change size
    # when the morph hands it back to the theme.
    cr.scale(size / handle.props.width, size / handle.props.height)
    viewport = Rsvg.Rectangle()
    viewport.x = viewport.y = 0
    viewport.width, viewport.height = handle.props.width, handle.props.height
    handle.render_document(cr, viewport)
    im = Image.frombuffer("RGBA", (size, size), bytes(surface.get_data()), "raw", "BGRA", 0, 1)
    frame = im.copy()
    return frame.convert("RGB")


def main() -> int:
    default_states = """alias all-scroll auto cell col-resize context-menu copy crosshair default
        e-resize ew-resize grab grabbing help move n-resize ne-resize nesw-resize
        ns-resize nw-resize nwse-resize no-drop none not-allowed pointer progress
        row-resize s-resize se-resize sw-resize text w-resize wait zoom-in zoom-out""".split()

    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("states", nargs="*", help="cursor shape names (default: all protocol shapes)")
    p.add_argument("--size", type=int, default=200, help="rendered cursor size in pixels (default: 200)")
    p.add_argument("--delay", type=float, default=0.5, help="seconds between state changes (default: 0.5)")
    p.add_argument("--duration", type=int, default=None, help="morph duration in ms (default: from current config)")
    p.add_argument("--theme", default=None, help="hyprcursor theme (default: HYPRCURSOR_THEME)")
    p.add_argument("--out", default="morph.gif", help="output GIF path (default: morph.gif)")
    args = p.parse_args()

    states = args.states or default_states
    duration, enabled = config_morph()
    if args.duration is not None:
        duration = args.duration
    if not enabled:
        duration = 0  # morph disabled in config: hard cuts between shapes
    theme = args.theme or os.environ.get("HYPRCURSOR_THEME") or "Adwaita-HyprCursor"
    root = theme_dir(theme)
    if not root:
        print(f"error: no hyprcursor theme directory found for '{theme}'", file=sys.stderr)
        return 1

    svgs: dict[str, str | None] = {}
    outlines: dict[str, list[Vec] | None] = {}
    for shape in dict.fromkeys(states):
        svg = load_svg(root, shape)
        svgs[shape] = svg
        outlines[shape] = extract_outline(svg) if svg else None
        if svg is None:
            print(f"warning: no SVG for '{shape}' (rendered blank)", file=sys.stderr)
        elif outlines[shape] is None:
            print(f"warning: no usable outline for '{shape}' (no morph, shows real SVG)", file=sys.stderr)

    segment_cs = round(args.delay * 100)  # GIF delays are in centiseconds
    spring = spring_values(duration) if duration > 0 else []
    frames: list[Image.Image] = []
    durations: list[int] = []

    def add(frame: Image.Image, cs: int) -> None:
        frames.append(frame)
        durations.append(cs * 10)

    def settled(shape: str) -> Image.Image:
        """What the compositor draws after the morph texture is released."""
        svg = svgs.get(shape)
        if svg:
            return render_svg_frame(svg, args.size)
        return Image.new("RGB", (args.size, args.size), (0, 0, 0))

    previous: list[Vec] | None = None
    for shape in states:
        target = outlines.get(shape)
        can_morph = target is not None and previous is not None and duration > 0

        if not can_morph:
            add(settled(shape), segment_cs)
        else:
            # ~1/60 s per spring frame; the rest of the segment is the real
            # cursor, exactly as when MorphHandler releases its texture.
            steps, per = spring, 2
            if per * len(steps) > segment_cs - 1:
                per = 1
                if len(steps) > segment_cs - 1:
                    keep = segment_cs - 1
                    steps = [spring[round(i * (len(spring) - 1) / (keep - 1))] for i in range(keep)]
            for t in steps:
                add(render_frame(interp(previous, target, t), args.size), per)
            remaining = segment_cs - per * len(steps)
            if remaining > 0:
                add(settled(shape), remaining)
        if target is not None:
            previous = target

    out = Path(args.out)
    out.parent.mkdir(parents=True, exist_ok=True)
    frames[0].save(
        out,
        save_all=True,
        append_images=frames[1:],
        duration=durations,
        loop=0,
        disposal=2,
        optimize=True,
    )
    print(f"wrote {out}: {len(frames)} frames, {sum(durations) / 1000:.2f}s, {args.size}x{args.size}, "
          f"{duration}ms morph, {args.delay}s per state, theme '{theme}'")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
