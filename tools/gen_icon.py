#!/usr/bin/env python3
"""Generate a crisp multi-size (16, 32, 48, 256) RGBA .ico for GameSaveFinder using pure Python."""
import math
import os
import struct
import zlib

OUT_ICO = os.path.join(os.path.dirname(__file__), "..", "src", "app.ico")


def make_png(w: int, h: int, rgba: bytes) -> bytes:
    def chunk(tag: bytes, data: bytes) -> bytes:
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)

    raw = bytearray()
    stride = w * 4
    for y in range(h):
        raw.append(0)
        raw.extend(rgba[y * stride : (y + 1) * stride])
    ihdr = struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)
    return (
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", ihdr)
        + chunk(b"IDAT", zlib.compress(bytes(raw), 9))
        + chunk(b"IEND", b"")
    )


def blend(dst, src):
    sa = src[3] / 255.0
    da = dst[3] / 255.0
    oa = sa + da * (1.0 - sa)
    if oa <= 1e-6:
        return (0, 0, 0, 0)
    r = (src[0] * sa + dst[0] * da * (1.0 - sa)) / oa
    g = (src[1] * sa + dst[1] * da * (1.0 - sa)) / oa
    b = (src[2] * sa + dst[2] * da * (1.0 - sa)) / oa
    return (int(round(r)), int(round(g)), int(round(b)), int(round(oa * 255)))


def sdf_round_rect(px, py, cx, cy, hw, hh, r):
    qx = abs(px - cx) - (hw - r)
    qy = abs(py - cy) - (hh - r)
    return math.hypot(max(qx, 0.0), max(qy, 0.0)) + min(max(qx, qy), 0.0) - r


def render_icon(size: int) -> bytes:
    buf = bytearray(size * size * 4)
    aa = 1.15 / size

    for y in range(size):
        for x in range(size):
            u = (x + 0.5) / size
            v = (y + 0.5) / size
            col = (0, 0, 0, 0)

            # Dark rounded square background (#1E1E22 -> #2A2A30 gradient)
            d_bg = sdf_round_rect(u, v, 0.5, 0.5, 0.46, 0.46, 0.18)
            if d_bg < aa:
                a = max(0.0, min(1.0, (aa - d_bg) / (2 * aa)))
                g_val = int(28 + 16 * (1.0 - v))
                col = blend(col, (g_val, g_val + 1, g_val + 5, int(a * 255)))
                # Subtle border
                if abs(d_bg) < 0.025:
                    ba = max(0.0, 1.0 - abs(d_bg) / 0.025) * 0.45 * a
                    col = blend(col, (100, 100, 110, int(ba * 255)))

            # Orange folder tab + body (Geek accent #E05A2B -> #C9451E)
            d_tab = sdf_round_rect(u, v, 0.34, 0.33, 0.14, 0.07, 0.04)
            d_body = sdf_round_rect(u, v, 0.50, 0.54, 0.31, 0.22, 0.065)
            d_folder = min(d_tab, d_body)
            if d_folder < aa:
                a = max(0.0, min(1.0, (aa - d_folder) / (2 * aa)))
                t = max(0.0, min(1.0, (v - 0.28) / 0.48))
                r = int(235 - 32 * t)
                g = int(104 - 38 * t)
                b = int(52 - 22 * t)
                col = blend(col, (r, g, b, int(a * 255)))

            # Inner floppy/save notch + gamepad/arrow motif in crisp white
            d_slot = sdf_round_rect(u, v, 0.50, 0.48, 0.14, 0.055, 0.025)
            d_disk = sdf_round_rect(u, v, 0.50, 0.62, 0.18, 0.065, 0.025)
            d_inner = min(d_slot, d_disk)
            if d_inner < aa:
                a = max(0.0, min(1.0, (aa - d_inner) / (2 * aa)))
                col = blend(col, (250, 248, 245, int(a * 235)))

            idx = (y * size + x) * 4
            buf[idx : idx + 4] = bytes(col)
    return bytes(buf)


def main():
    sizes = [16, 32, 48, 256]
    pngs = [make_png(s, s, render_icon(s)) for s in sizes]

    # ICO header: reserved(2), type=1(2), count(2)
    out = bytearray(struct.pack("<HHH", 0, 1, len(sizes)))
    offset = 6 + 16 * len(sizes)
    for s, png in zip(sizes, pngs):
        dim = 0 if s >= 256 else s
        out.extend(struct.pack("<BBBBHHII", dim, dim, 0, 0, 1, 32, len(png), offset))
        offset += len(png)
    for png in pngs:
        out.extend(png)

    os.makedirs(os.path.dirname(OUT_ICO), exist_ok=True)
    with open(OUT_ICO, "wb") as f:
        f.write(out)
    print(f"Generated {OUT_ICO} ({len(out)} bytes)")


if __name__ == "__main__":
    main()
