#!/usr/bin/env python3
"""Generate the bitmap assets for the Split/Second: Revised Lua overlay.

Writes uncompressed 32-bit DDS textures (font.dds, hud.dds, mapring.dds) into
the output directory. Requires pycairo (for drawing) and nothing else; the DDS
writer is self-contained.

The gauge, markers and fonts are rendered from the same geometry and colours
as overlay.c, so the Lua HUD can place them one image draw each.
"""
import cairo
import math
import os
import struct
import sys

# ---------------------------------------------------------------------------
# Constants shared with main.lua (all in the 512x512 master gauge space).

SIZE = 512.0
K = SIZE / 400.0                 # one overlay.c ui-pixel at gauge master size
A0 = 2.3562
SWEEP = 4.7124
IDLE_RPM = 1000.0
TOP_RPM = 6000.0                 # the gauge's resting rev limiter
RED_RPM = TOP_RPM * 0.9
A_RED = A0 + SWEEP * ((RED_RPM - IDLE_RPM) / (TOP_RPM - IDLE_RPM))
GAP = 0.035

RADIUS = 0.44 * SIZE
BAND = 24.0 * K
R0 = RADIUS - BAND
R1 = RADIUS
RM = (R0 + R1) * 0.5
CORNER_R = 3.0 * K
STRIPE_W = 13.0 * K / RM
STRIPE_PITCH = 22.0 * K / RM

CYAN = (47, 211, 245)
RED = (244, 63, 70)

ZONES = (
    (A0, A_RED - GAP * 0.5, CYAN, 30, 90),
    (A_RED + GAP * 0.5, A0 + SWEEP, RED, 36, 110),
)

# Atlas layout (1024x512).
ATLAS_W, ATLAS_H = 1024, 512
STRIPE_CELL = 64
STRIPE_ORIGIN = (512, 0)
STRIPE_COLS = 8
SHIFT_CELLS = ((640, 320), (704, 320), (768, 320))
HEX_CELL = (512, 320, 64, 64)
CHEV_CELL = (576, 320, 64, 64)
WORDS = {
    'LAP': (512, 400, 128, 80),
    'KMH': (640, 400, 168, 80),
    'ST': (808, 400, 88, 80),
    'ND': (896, 400, 88, 80),
    'RD': (832, 320, 88, 80),
    'TH': (920, 320, 88, 80),
}

FONT_W, FONT_H = 1024, 512
FONT_COLS, FONT_ROWS = 16, 6
CELL_W, CELL_H = 48, 80
FONT_SIZE = 64.0
FONT_ADVANCE = 39.0
FONT_BASELINE = 60.0
FONT_X = 4.0
FONT_FAMILY = 'DejaVu Sans Mono'
FONT_SLANT = cairo.FONT_SLANT_ITALIC
FONT_WEIGHT = cairo.FONT_WEIGHT_BOLD


def rgba(rgb, a=255):
    return (rgb[0] / 255.0, rgb[1] / 255.0, rgb[2] / 255.0, a / 255.0)


def poly_path(ctx, pts, radius=0.0):
    """Add a closed convex polygon, optionally with rounded corners."""
    n = len(pts)
    if radius <= 0:
        ctx.move_to(*pts[0])
        for p in pts[1:]:
            ctx.line_to(*p)
        ctx.close_path()
        return

    def unit(ax, ay, bx, by):
        dx, dy = bx - ax, by - ay
        l = math.hypot(dx, dy)
        return (dx / l, dy / l) if l > 1e-9 else (1.0, 0.0)

    def toward(p, q):
        ux, uy = unit(p[0], p[1], q[0], q[1])
        return (p[0] + ux * radius, p[1] + uy * radius)

    a = [toward(pts[i], pts[i - 1]) for i in range(n)]   # on incoming edge
    b = [toward(pts[i], pts[(i + 1) % n]) for i in range(n)]  # on outgoing
    ctx.move_to(*b[0])
    for i in range(1, n):
        ctx.line_to(*a[i])
        ctx.curve_to(pts[i][0], pts[i][1], pts[i][0], pts[i][1], b[i][0], b[i][1])
    ctx.line_to(*a[0])
    ctx.curve_to(pts[0][0], pts[0][1], pts[0][0], pts[0][1], b[0][0], b[0][1])
    ctx.close_path()


def centroid(pts):
    x = sum(p[0] for p in pts) / len(pts)
    y = sum(p[1] for p in pts) / len(pts)
    return x, y


def scale_poly(pts, c, factor):
    return [(c[0] + (p[0] - c[0]) * factor, c[1] + (p[1] - c[1]) * factor) for p in pts]


def stripe_quads():
    """Every gauge stripe, in draw order, as (quad, centroid, color, glow_a)."""
    out = []
    for a0, a1, rgb, glow_a, _dot_a in ZONES:
        count = int((a1 - a0 - STRIPE_W) / STRIPE_PITCH) + 1
        for k in range(count):
            s0 = a0 + STRIPE_PITCH * k
            s1 = s0 + STRIPE_W
            quad = [
                (math.cos(s0) * R0, math.sin(s0) * R0),
                (math.cos(s0) * R1, math.sin(s0) * R1),
                (math.cos(s1) * R1, math.sin(s1) * R1),
                (math.cos(s1) * R0, math.sin(s1) * R0),
            ]
            out.append((quad, centroid(quad), rgb, glow_a))
    return out


def shift_quads():
    out = []
    for k in range(3):
        a = A0 + SWEEP + 0.10 + 0.085 * k
        c, sn = math.cos(a), math.sin(a)
        tx, ty = -sn, c
        r0s = RADIUS - BAND + 2.0 * K
        r1s = RADIUS - 2.0 * K
        slant = 7.0 * K
        ext = 9.0 * K
        quad = [
            (c * r0s, sn * r0s),
            (c * r1s + tx * slant, sn * r1s + ty * slant),
            (c * r1s + tx * (slant + ext), sn * r1s + ty * (slant + ext)),
            (c * r0s + tx * ext, sn * r0s + ty * ext),
        ]
        out.append((quad, centroid(quad)))
    return out


def draw_dot(ctx, x, y, r, rgb, alpha):
    ctx.new_path()
    ctx.arc(x, y, r, 0, 2 * math.pi)
    ctx.set_source_rgba(*rgba(rgb, alpha))
    ctx.fill()


def draw_ring_arc(ctx, cx, cy, r0, r1, a0, a1, rgb, alpha):
    ctx.new_path()
    ctx.arc(cx, cy, r1, a0, a1)
    ctx.arc_negative(cx, cy, r0, a1, a0)
    ctx.close_path()
    ctx.set_source_rgba(*rgba(rgb, alpha))
    ctx.fill()


def draw_gauge_background(ctx, ox, oy):
    """Dots, frame arcs, notches and dim shift stripes (no lit stripes)."""
    cx = cy = SIZE * 0.5

    # Unlit stripe place markers: the centre angle at mid radius, like
    # gauge_zone's dots.
    for a0, a1, rgb, _glow_a, dot_a in ZONES:
        count = int((a1 - a0 - STRIPE_W) / STRIPE_PITCH) + 1
        for k in range(count):
            s0 = a0 + STRIPE_PITCH * k
            a = s0 + STRIPE_W * 0.5
            draw_dot(ctx, ox + cx + math.cos(a) * RM, oy + cy + math.sin(a) * RM,
                     2.5 * K, rgb, dot_a)

    # Outer and inner frame arcs.
    draw_ring_arc(ctx, ox + cx, oy + cy, RADIUS + 7 * K, RADIUS + 9 * K,
                  A0, A0 + SWEEP, CYAN, 120)
    draw_ring_arc(ctx, ox + cx, oy + cy,
                  RADIUS - BAND - 9 * K, RADIUS - BAND - 7 * K,
                  A0 + SWEEP * 0.08, A0 + SWEEP * 0.62, CYAN, 70)

    # Notches every 1000 rpm, without numbers.
    ctx.set_line_cap(cairo.LINE_CAP_BUTT)
    ctx.set_line_width(3 * K)
    for k in range(1, int(TOP_RPM / 1000) + 1):
        f = max(0.0, min(1.0, (k * 1000.0 - IDLE_RPM) / (TOP_RPM - IDLE_RPM)))
        a = A0 + SWEEP * f
        r0 = RADIUS + 12 * K
        r1 = RADIUS + (24 if k % 5 == 0 else 19) * K
        loud = k * 1000 > RED_RPM
        ctx.new_path()
        ctx.move_to(ox + cx + math.cos(a) * r0, oy + cy + math.sin(a) * r0)
        ctx.line_to(ox + cx + math.cos(a) * r1, oy + cy + math.sin(a) * r1)
        ctx.set_source_rgba(*rgba(RED if loud else CYAN, 200 if loud else 170))
        ctx.stroke()

    # Dim shift stripes past the end of the arc.
    for quad, _c in shift_quads():
        poly_path(ctx, [(ox + cx + p[0], oy + cy + p[1]) for p in quad], 1.5 * K)
        ctx.set_source_rgba(*rgba(RED, 45))
        ctx.fill()


def draw_lit_stripe(ctx, ox, oy, quad, c, rgb, glow_a, halo_scale=1.6, body_a=255):
    halo = scale_poly(quad, c, halo_scale)
    poly_path(ctx, [(ox + p[0], oy + p[1]) for p in halo], 0.0)
    ctx.set_source_rgba(*rgba(rgb, glow_a))
    ctx.fill()
    poly_path(ctx, [(ox + p[0], oy + p[1]) for p in quad], CORNER_R)
    ctx.set_source_rgba(*rgba(rgb, body_a))
    ctx.fill()


def make_hud():
    data = bytearray(ATLAS_W * ATLAS_H * 4)
    surface = cairo.ImageSurface.create_for_data(data, cairo.FORMAT_ARGB32,
                                                   ATLAS_W, ATLAS_H, ATLAS_W * 4)
    ctx = cairo.Context(surface)
    ctx.set_antialias(cairo.ANTIALIAS_BEST)

    # Gauge background at (0,0).
    draw_gauge_background(ctx, 0, 0)

    # Lit stripe cells on the right, in the same order as stripe_quads().
    gc = (SIZE * 0.5, SIZE * 0.5)
    stripes = stripe_quads()
    assert len(stripes) <= 40, len(stripes)
    for i, (quad, c, rgb, glow_a) in enumerate(stripes):
        col = i % STRIPE_COLS
        row = i // STRIPE_COLS
        x0 = STRIPE_ORIGIN[0] + col * STRIPE_CELL
        y0 = STRIPE_ORIGIN[1] + row * STRIPE_CELL
        ax, ay = gc[0] + c[0], gc[1] + c[1]
        ctx.save()
        ctx.rectangle(x0, y0, STRIPE_CELL, STRIPE_CELL)
        ctx.clip()
        # Move the stripe's centroid to the cell centre.
        ctx.translate(x0 + STRIPE_CELL * 0.5 - ax, y0 + STRIPE_CELL * 0.5 - ay)
        draw_lit_stripe(ctx, 0, 0, [(gc[0] + p[0], gc[1] + p[1]) for p in quad],
                        (gc[0] + c[0], gc[1] + c[1]), rgb, glow_a)
        ctx.restore()

    # Lit shift stripe cells (red, glowing, alpha 240 like C_RED_ON).
    for i, (quad, c) in enumerate(shift_quads()):
        x0, y0 = SHIFT_CELLS[i]
        ax, ay = gc[0] + c[0], gc[1] + c[1]
        ctx.save()
        ctx.rectangle(x0, y0, STRIPE_CELL, STRIPE_CELL)
        ctx.clip()
        ctx.translate(x0 + STRIPE_CELL * 0.5 - ax, y0 + STRIPE_CELL * 0.5 - ay)
        draw_lit_stripe(ctx, 0, 0, [(gc[0] + p[0], gc[1] + p[1]) for p in quad],
                        (gc[0] + c[0], gc[1] + c[1]), RED, 60,
                        halo_scale=1.8, body_a=240)
        ctx.restore()

    # Car marker: white hexagon with the black rim, both tintable (the black
    # stays dark when the white is multiplied by the car's colour).
    hx, hy, hw, hh = HEX_CELL
    hcx, hcy = hx + hw * 0.5, hy + hh * 0.5
    def hexagon(cx, cy, r):
        return [(cx + math.cos(math.pi / 3 * k) * r, cy + math.sin(math.pi / 3 * k) * r)
                for k in range(6)]
    ctx.save()
    ctx.rectangle(hx, hy, hw, hh)
    ctx.clip()
    poly_path(ctx, hexagon(hcx, hcy, 30.0), 3.0)
    ctx.set_source_rgba(*rgba((17, 24, 39)))
    ctx.fill()
    poly_path(ctx, hexagon(hcx, hcy, 25.5), 2.0)
    ctx.set_source_rgba(1, 1, 1, 1)
    ctx.fill()
    ctx.restore()

    # Your car's chevron in the map (white on black rim).
    cx0, cy0, cw, ch = CHEV_CELL
    ccx, ccy = cx0 + cw * 0.5, cy0 + ch * 0.5
    def chevron(L, scale=1.0):
        return [
            (ccx, ccy - L * 1.35),
            (ccx - L * 0.75 * 1.35, ccy + L * 0.7 * 1.35),
            (ccx, ccy - L * 0.3 * 1.2),
            (ccx + L * 0.75 * 1.35, ccy + L * 0.7 * 1.35),
        ]
    ctx.save()
    ctx.rectangle(cx0, cy0, cw, ch)
    ctx.clip()
    poly_path(ctx, chevron(21.0), 2.0)
    ctx.set_source_rgba(*rgba((17, 24, 39)))
    ctx.fill()
    poly_path(ctx, chevron(16.5), 1.5)
    ctx.set_source_rgba(1, 1, 1, 1)
    ctx.fill()
    ctx.restore()

    # Pre-rendered words (same font/size/baseline as the glyph atlas).
    ctx.select_font_face(FONT_FAMILY, FONT_SLANT, FONT_WEIGHT)
    ctx.set_font_size(FONT_SIZE)

    def draw_text_with_shadow(x, y, text):
        for dx, dy in ((-2, 0), (2, 0), (0, -2), (0, 2),
                       (-1.5, -1.5), (1.5, -1.5), (-1.5, 1.5), (1.5, 1.5)):
            ctx.move_to(x + dx, y + dy)
            ctx.set_source_rgba(0, 0, 0, 0.55)
            ctx.show_text(text)
        ctx.move_to(x, y)
        ctx.set_source_rgba(1, 1, 1, 1)
        ctx.show_text(text)

    texts = {'LAP': 'LAP', 'KMH': 'KM/H', 'ST': 'ST', 'ND': 'ND', 'RD': 'RD', 'TH': 'TH'}
    for key, text in texts.items():
        x0, y0, w, h = WORDS[key]
        ctx.save()
        ctx.rectangle(x0, y0, w, h)
        ctx.clip()
        ctx.select_font_face(FONT_FAMILY, FONT_SLANT, FONT_WEIGHT)
        ctx.set_font_size(FONT_SIZE)
        for i, ch in enumerate(text):
            draw_text_with_shadow(x0 + FONT_X + i * FONT_ADVANCE, y0 + FONT_BASELINE, ch)
        ctx.restore()

    surface.flush()
    return unpremultiply(data, ATLAS_W, ATLAS_H)


def make_font():
    data = bytearray(FONT_W * FONT_H * 4)
    surface = cairo.ImageSurface.create_for_data(data, cairo.FORMAT_ARGB32,
                                                   FONT_W, FONT_H, FONT_W * 4)
    ctx = cairo.Context(surface)
    ctx.set_antialias(cairo.ANTIALIAS_BEST)
    ctx.select_font_face(FONT_FAMILY, FONT_SLANT, FONT_WEIGHT)
    ctx.set_font_size(FONT_SIZE)
    for code in range(33, 127):
        idx = code - 33
        col = idx % FONT_COLS
        row = idx // FONT_COLS
        x0 = col * CELL_W
        y0 = row * CELL_H
        ctx.save()
        ctx.rectangle(x0, y0, CELL_W, CELL_H)
        ctx.clip()
        ch = chr(code)
        for dx, dy in ((-2, 0), (2, 0), (0, -2), (0, 2),
                       (-1.5, -1.5), (1.5, -1.5), (-1.5, 1.5), (1.5, 1.5)):
            ctx.move_to(x0 + FONT_X + dx, y0 + FONT_BASELINE + dy)
            ctx.set_source_rgba(0, 0, 0, 0.55)
            ctx.show_text(ch)
        ctx.move_to(x0 + FONT_X, y0 + FONT_BASELINE)
        ctx.set_source_rgba(1, 1, 1, 1)
        ctx.show_text(ch)
        ctx.restore()
    surface.flush()
    return unpremultiply(data, FONT_W, FONT_H)


def make_mapring():
    size = 512
    data = bytearray(size * size * 4)
    surface = cairo.ImageSurface.create_from_png if False else \
        cairo.ImageSurface.create_for_data(data, cairo.FORMAT_ARGB32, size, size, size * 4)
    ctx = cairo.Context(surface)
    ctx.set_antialias(cairo.ANTIALIAS_BEST)
    cx = cy = size * 0.5
    r_mid = 248.0
    width = 3.0
    cutoff = size * 0.5 + 0.8 * r_mid
    # Draw the ring as a stroked full circle clipped above the flat bottom.
    ctx.save()
    ctx.rectangle(0, 0, size, cutoff)
    ctx.clip()
    ctx.new_path()
    ctx.arc(cx, cy, r_mid, 0, 2 * math.pi)
    ctx.set_line_width(width)
    ctx.set_source_rgba(*rgba(CYAN, 130))
    ctx.stroke()
    ctx.restore()
    surface.flush()
    return unpremultiply(data, size, size)


def unpremultiply(argb, w, h):
    """Cairo ARGB32 (premultiplied BGRA on little-endian) -> straight BGRA."""
    out = bytearray(len(argb))
    for i in range(0, len(argb), 4):
        b, g, r, a = argb[i], argb[i + 1], argb[i + 2], argb[i + 3]
        if a == 0:
            continue
        if a == 255:
            out[i], out[i + 1], out[i + 2], out[i + 3] = b, g, r, 255
            continue
        # un-premultiply with rounding and clamping
        out[i] = min(255, (b * 255 + a // 2) // a)
        out[i + 1] = min(255, (g * 255 + a // 2) // a)
        out[i + 2] = min(255, (r * 255 + a // 2) // a)
        out[i + 3] = a
    return bytes(out)


def write_dds(path, width, height, bgra):
    assert len(bgra) == width * height * 4
    hdr = bytearray()
    hdr += b'DDS '
    hdr += struct.pack('<I', 124)
    hdr += struct.pack('<I', 0x1 | 0x2 | 0x4 | 0x1000 | 0x80000)
    hdr += struct.pack('<II', height, width)
    hdr += struct.pack('<I', width * 4)  # pitch
    hdr += struct.pack('<I', 0)          # depth
    hdr += struct.pack('<I', 1)          # mip count
    hdr += b'\0' * 44
    hdr += struct.pack('<I', 32)         # pixel format size
    hdr += struct.pack('<I', 0x41)       # RGB | ALPHAPIXELS
    hdr += struct.pack('<I', 0)          # fourcc
    hdr += struct.pack('<I', 32)         # bit count
    hdr += struct.pack('<I', 0x00FF0000)  # R
    hdr += struct.pack('<I', 0x0000FF00)  # G
    hdr += struct.pack('<I', 0x000000FF)  # B
    hdr += struct.pack('<I', 0xFF000000)  # A
    hdr += struct.pack('<I', 0x1000)      # caps: texture
    hdr += struct.pack('<I', 0) * 4
    assert len(hdr) == 128
    with open(path, 'wb') as f:
        f.write(hdr)
        f.write(bgra)


def write_preview_png(path, width, height, bgra):
    """Write a simple preview PNG with straight alpha (for eyeballing)."""
    # Use cairo to encode from a premultiplied surface.
    data = bytearray(width * height * 4)
    surface = cairo.ImageSurface.create_for_data(data, cairo.FORMAT_ARGB32,
                                                   width, height, width * 4)
    for i in range(0, len(bgra), 4):
        b, g, r, a = bgra[i], bgra[i + 1], bgra[i + 2], bgra[i + 3]
        data[i] = b * a // 255
        data[i + 1] = g * a // 255
        data[i + 2] = r * a // 255
        data[i + 3] = a
    surface.mark_dirty()
    surface.write_to_png(path)


def main():
    out_dir = sys.argv[1] if len(sys.argv) > 1 else os.path.join(
        os.path.dirname(os.path.abspath(__file__)), '..', 'build', 'revised')
    out_dir = os.path.abspath(out_dir)
    os.makedirs(out_dir, exist_ok=True)

    font = make_font()
    hud = make_hud()
    ring = make_mapring()
    write_dds(os.path.join(out_dir, 'font.dds'), FONT_W, FONT_H, font)
    write_dds(os.path.join(out_dir, 'hud.dds'), ATLAS_W, ATLAS_H, hud)
    write_dds(os.path.join(out_dir, 'mapring.dds'), 512, 512, ring)
    write_preview_png(os.path.join(out_dir, 'font.preview.png'), FONT_W, FONT_H, font)
    write_preview_png(os.path.join(out_dir, 'hud.preview.png'), ATLAS_W, ATLAS_H, hud)

    stripes = stripe_quads()
    print('wrote font.dds (%dx%d), hud.dds (%dx%d), mapring.dds (512x512) to %s' %
          (FONT_W, FONT_H, ATLAS_W, ATLAS_H, out_dir))
    print('stripes: %d (cells in %dx%d grid)' % (len(stripes), STRIPE_COLS, 8))
    for i, (_q, c, rgb, _ga) in enumerate(stripes):
        pass
    # Anchor offsets (from gauge centre) for the three shift stripes.
    print('shift anchors (from gauge centre):',
          ', '.join('(%.2f,%.2f)' % c for _q, c in shift_quads()))


if __name__ == '__main__':
    main()
