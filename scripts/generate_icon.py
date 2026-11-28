#!/usr/bin/env python3
"""Generate a multi-size PNG-in-ICO icon for Searcher using Python stdlib."""

import math
import os
import struct
import sys
import zlib


def clamp(v: float, lo: float = 0.0, hi: float = 1.0) -> float:
    return lo if v < lo else (hi if v > hi else v)


def smoothstep(edge0: float, edge1: float, x: float) -> float:
    t = clamp((x - edge0) / (edge1 - edge0))
    return t * t * (3.0 - 2.0 * t)


def sdf_rounded_rect(px: float, py: float, cx: float, cy: float,
                     hx: float, hy: float, r: float) -> float:
    dx = abs(px - cx) - (hx - r)
    dy = abs(py - cy) - (hy - r)
    ox = dx if dx > 0.0 else 0.0
    oy = dy if dy > 0.0 else 0.0
    outside = math.hypot(ox, oy)
    inside = min(max(dx, dy), 0.0)
    return outside + inside - r


def sdf_segment(px: float, py: float, ax: float, ay: float,
                bx: float, by: float) -> float:
    vx = bx - ax
    vy = by - ay
    wx = px - ax
    wy = py - ay
    denom = vx * vx + vy * vy
    t = clamp((wx * vx + wy * vy) / denom) if denom > 0.0 else 0.0
    dx = px - (ax + t * vx)
    dy = py - (ay + t * vy)
    return math.hypot(dx, dy)


def blend_rgba(dst: tuple[float, float, float, float],
               src: tuple[float, float, float, float]) -> tuple[float, float, float, float]:
    sr, sg, sb, sa = src
    dr, dg, db, da = dst
    out_a = sa + da * (1.0 - sa)
    if out_a <= 1e-6:
        return (0.0, 0.0, 0.0, 0.0)
    out_r = (sr * sa + dr * da * (1.0 - sa)) / out_a
    out_g = (sg * sa + dg * da * (1.0 - sa)) / out_a
    out_b = (sb * sa + db * da * (1.0 - sa)) / out_a
    return (out_r, out_g, out_b, out_a)


def render_icon_rgba(size: int) -> bytes:
    """Render an anti-aliased RGBA icon at size x size pixels."""
    aa = 1.0 / size  # 1 pixel in normalized [0, 1] coordinates
    half_px = 0.6 * aa

    # Badge geometry in normalized [0, 1] space
    margin = 0.0625 if size >= 32 else 0.04
    half_extent = 0.5 - margin
    corner_r = 0.22 * (1.0 - 2.0 * margin)

    # Magnifying glass geometry in normalized [0, 1] space
    lens_cx = 0.425
    lens_cy = 0.425
    lens_r = 0.195
    ring_half_w = 0.052 if size >= 32 else 0.062
    handle_ax = lens_cx + (lens_r + ring_half_w * 0.25) * 0.70710678
    handle_ay = lens_cy + (lens_r + ring_half_w * 0.25) * 0.70710678
    handle_bx = 0.745
    handle_by = 0.745
    handle_r = 0.056 if size >= 32 else 0.066

    rows = bytearray()
    for y in range(size):
        rows.append(0)  # PNG filter type 0 (None)
        ny = (y + 0.5) / size
        for x in range(size):
            nx = (x + 0.5) / size

            # Rounded badge SDF
            d_badge = sdf_rounded_rect(nx, ny, 0.5, 0.5, half_extent, half_extent, corner_r)
            badge_alpha = 1.0 - smoothstep(-half_px, half_px, d_badge)

            if badge_alpha <= 0.001:
                rows.extend((0, 0, 0, 0))
                continue

            # Fluent blue gradient (top-left bright sky blue -> bottom-right deep cobalt)
            g = clamp(0.45 * nx + 0.65 * ny - 0.05)
            # Subtle radial highlight near top-left
            glow = math.exp(-((nx - 0.28) ** 2 + (ny - 0.22) ** 2) * 5.0)
            br = clamp((42.0 * (1.0 - g) + 0.0 * g + 42.0 * glow) / 255.0)
            bg = clamp((170.0 * (1.0 - g) + 86.0 * g + 48.0 * glow) / 255.0)
            bb = clamp((252.0 * (1.0 - g) + 196.0 * g + 16.0 * glow) / 255.0)

            col = (br, bg, bb, badge_alpha)

            # Subtle inner rim highlight at the top edge
            if d_badge > -2.5 * aa:
                rim_t = smoothstep(-2.5 * aa, -0.5 * aa, d_badge) * clamp(1.1 - ny * 1.4)
                col = blend_rgba(col, (1.0, 1.0, 1.0, 0.22 * rim_t * badge_alpha))

            # Subtle glass tint inside lens
            d_lens_fill = math.hypot(nx - lens_cx, ny - lens_cy) - (lens_r - ring_half_w * 0.5)
            lens_fill_a = (1.0 - smoothstep(-half_px, half_px, d_lens_fill)) * 0.16
            if lens_fill_a > 0.001:
                col = blend_rgba(col, (0.88, 0.96, 1.0, lens_fill_a * badge_alpha))

            # Soft drop shadow under magnifying glass
            s_off = 0.024
            d_sh_ring = abs(math.hypot(nx - lens_cx, ny - (lens_cy + s_off)) - lens_r) - ring_half_w
            d_sh_handle = sdf_segment(nx, ny, handle_ax, handle_ay + s_off,
                                      handle_bx, handle_by + s_off) - handle_r
            d_shadow = min(d_sh_ring, d_sh_handle)
            shadow_a = (1.0 - smoothstep(-2.0 * aa, 2.5 * aa, d_shadow)) * 0.24
            if shadow_a > 0.001:
                col = blend_rgba(col, (0.0, 0.08, 0.22, shadow_a * badge_alpha))

            # White magnifying glass ring + handle
            d_ring = abs(math.hypot(nx - lens_cx, ny - lens_cy) - lens_r) - ring_half_w
            d_handle = sdf_segment(nx, ny, handle_ax, handle_ay, handle_bx, handle_by) - handle_r
            d_glass = min(d_ring, d_handle)
            glass_a = 1.0 - smoothstep(-half_px, half_px, d_glass)
            if glass_a > 0.001:
                # Subtle top-to-bottom shading on white glyph for depth
                shade = 1.0 - 0.06 * clamp((ny - 0.2) / 0.6)
                col = blend_rgba(col, (shade, min(1.0, shade + 0.02), 1.0, glass_a * badge_alpha))

            r8 = int(round(clamp(col[0]) * 255.0))
            g8 = int(round(clamp(col[1]) * 255.0))
            b8 = int(round(clamp(col[2]) * 255.0))
            a8 = int(round(clamp(col[3]) * 255.0))
            rows.extend((r8, g8, b8, a8))

    return bytes(rows)


def make_png_chunk(chunk_type: bytes, data: bytes) -> bytes:
    crc = zlib.crc32(chunk_type + data) & 0xFFFFFFFF
    return struct.pack(">I", len(data)) + chunk_type + data + struct.pack(">I", crc)


def encode_png_rgba(size: int, raw_scanlines: bytes) -> bytes:
    ihdr = struct.pack(">IIBBBBB", size, size, 8, 6, 0, 0, 0)
    compressed = zlib.compress(raw_scanlines, level=9)
    return (
        b"\x89PNG\r\n\x1a\n"
        + make_png_chunk(b"IHDR", ihdr)
        + make_png_chunk(b"IDAT", compressed)
        + make_png_chunk(b"IEND", b"")
    )


def build_ico(sizes: list[int]) -> bytes:
    png_entries: list[tuple[int, bytes]] = []
    for s in sizes:
        raw = render_icon_rgba(s)
        png = encode_png_rgba(s, raw)
        png_entries.append((s, png))

    header = struct.pack("<HHH", 0, 1, len(png_entries))
    offset = 6 + 16 * len(png_entries)
    dir_entries = bytearray()
    payload = bytearray()

    for s, png in png_entries:
        dim_byte = 0 if s >= 256 else s
        dir_entries.extend(
            struct.pack("<BBBBHHII", dim_byte, dim_byte, 0, 0, 1, 32, len(png), offset)
        )
        payload.extend(png)
        offset += len(png)

    return header + bytes(dir_entries) + bytes(payload)


def main() -> int:
    out_path = sys.argv[1] if len(sys.argv) > 1 else os.path.join("resources", "searcher.ico")
    out_dir = os.path.dirname(os.path.abspath(out_path))
    if out_dir:
        os.makedirs(out_dir, exist_ok=True)
    ico_bytes = build_ico([16, 32, 48, 256])
    with open(out_path, "wb") as f:
        f.write(ico_bytes)
    print(f"Generated {out_path} ({len(ico_bytes)} bytes)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
