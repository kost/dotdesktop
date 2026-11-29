#!/usr/bin/python3
"""Generate a 4K Cyberpunk tactical wallpaper matching the Sway theme."""

import math
import os
import cairo

OUT_1080 = os.path.expanduser("~/.config/sway/wallpaper.png")
OUT_4K   = os.path.expanduser("~/.config/sway/wallpaper-4k.png")
W, H = 3840, 2160


def draw_hex(ctx, cx, cy, r):
    for i in range(6):
        ang = math.radians(60 * i - 30)
        x = cx + r * math.cos(ang)
        y = cy + r * math.sin(ang)
        if i == 0:
            ctx.move_to(x, y)
        else:
            ctx.line_to(x, y)
    ctx.close_path()


def main():
    os.makedirs(os.path.dirname(OUT_1080), exist_ok=True)
    surface = cairo.ImageSurface(cairo.FORMAT_ARGB32, W, H)
    ctx = cairo.Context(surface)

    # 1. Deep obsidian tactical gradient base
    grad = cairo.LinearGradient(0, 0, W, H)
    grad.add_color_stop_rgb(0.0, 0.031, 0.047, 0.078)   # #080c14
    grad.add_color_stop_rgb(0.45, 0.043, 0.059, 0.094) # #0b0f18
    grad.add_color_stop_rgb(1.0, 0.024, 0.035, 0.059)  # #06090f
    ctx.set_source(grad)
    ctx.paint()

    # 2. Subtle atmospheric cyan & cobalt radial glows (center-biased so left logs & right HUD stay super legible)
    g1 = cairo.RadialGradient(W * 0.48, H * 0.44, 60, W * 0.48, H * 0.44, W * 0.42)
    g1.add_color_stop_rgba(0.0, 0.0, 0.55, 0.85, 0.13)
    g1.add_color_stop_rgba(0.5, 0.06, 0.28, 0.58, 0.05)
    g1.add_color_stop_rgba(1.0, 0.0, 0.0, 0.0, 0.0)
    ctx.set_source(g1)
    ctx.paint()

    g2 = cairo.RadialGradient(W * 0.72, H * 0.22, 20, W * 0.72, H * 0.22, W * 0.28)
    g2.add_color_stop_rgba(0.0, 0.0, 0.90, 1.0, 0.07)
    g2.add_color_stop_rgba(1.0, 0.0, 0.0, 0.0, 0.0)
    ctx.set_source(g2)
    ctx.paint()

    g3 = cairo.RadialGradient(W * 0.20, H * 0.78, 20, W * 0.20, H * 0.78, W * 0.25)
    g3.add_color_stop_rgba(0.0, 0.85, 0.12, 0.28, 0.05)
    g3.add_color_stop_rgba(1.0, 0.0, 0.0, 0.0, 0.0)
    ctx.set_source(g3)
    ctx.paint()

    # 3. Subtle hexagonal cyber mesh (stronger near center, fading gently near edges)
    r = 46.0
    dx = r * math.sqrt(3)
    dy = r * 1.5
    ctx.set_line_width(1.1)
    for row in range(-1, int(H / dy) + 3):
        for col in range(-1, int(W / dx) + 3):
            cx = col * dx + (dx / 2.0 if row % 2 else 0.0)
            cy = row * dy
            dist = math.hypot((cx - W * 0.48) / (W * 0.55), (cy - H * 0.46) / (H * 0.55))
            alpha = max(0.015, 0.095 * math.exp(-dist * dist * 1.5))
            # Highlight occasional tactical cells
            cell_hash = (row * 73856093 ^ col * 19349663) & 0xFF
            if cell_hash < 10 and dist < 0.85:
                draw_hex(ctx, cx, cy, r - 3)
                ctx.set_source_rgba(0.0, 0.88, 1.0, alpha * 0.45)
                ctx.fill()
            draw_hex(ctx, cx, cy, r)
            ctx.set_source_rgba(0.16, 0.55, 0.85, alpha)
            ctx.stroke()

    # 4. Crisp geometric HUD reticle / radar rings in the middle open space
    rcx, rcy = W * 0.46, H * 0.48
    for radius, a, dash in [
        (240, 0.12, [12, 10]),
        (360, 0.08, [4, 14]),
        (510, 0.06, [30, 18, 6, 18]),
        (680, 0.035, []),
    ]:
        ctx.save()
        ctx.set_dash(dash)
        ctx.set_line_width(1.6)
        ctx.set_source_rgba(0.0, 0.90, 1.0, a)
        ctx.arc(rcx, rcy, radius, 0, 2 * math.pi)
        ctx.stroke()
        ctx.restore()

    # Precision crosshair & degree ticks
    ctx.set_line_width(1.2)
    for deg in range(0, 360, 15):
        ang = math.radians(deg)
        inner = 344 if deg % 45 == 0 else 352
        outer = 374 if deg % 45 == 0 else 366
        ctx.set_source_rgba(0.0, 0.90, 1.0, 0.16 if deg % 45 == 0 else 0.08)
        ctx.move_to(rcx + inner * math.cos(ang), rcy + inner * math.sin(ang))
        ctx.line_to(rcx + outer * math.cos(ang), rcy + outer * math.sin(ang))
        ctx.stroke()

    # Subtle diagonal tactical scan lines
    ctx.set_line_width(1.0)
    for y in range(0, H, 6):
        ctx.set_source_rgba(0.0, 0.0, 0.0, 0.12)
        ctx.move_to(0, y)
        ctx.line_to(W, y)
        ctx.stroke()

    # 5. Center subtle cyber crest / minimal Cyberpunk-inspired vector chevron & callsign
    ctx.save()
    ctx.set_line_width(2.5)
    ctx.set_source_rgba(0.0, 0.90, 1.0, 0.20)
    # Stylized tactical diamond / dragon-wing chevrons
    for scale, alpha in [(1.0, 0.22), (1.18, 0.10)]:
        ctx.set_source_rgba(0.0, 0.90, 1.0, alpha)
        s = 82 * scale
        ctx.move_to(rcx, rcy - s * 1.15)
        ctx.line_to(rcx + s * 0.92, rcy)
        ctx.line_to(rcx, rcy + s * 1.15)
        ctx.line_to(rcx - s * 0.92, rcy)
        ctx.close_path()
        ctx.stroke()

    # Inner pulsing dot
    ctx.set_source_rgba(0.0, 0.90, 1.0, 0.35)
    ctx.arc(rcx, rcy, 5.5, 0, 2 * math.pi)
    ctx.fill()

    # Subtle circuit traces extending from reticle
    ctx.set_line_width(1.5)
    traces = [
        [(rcx + 240, rcy), (rcx + 340, rcy), (rcx + 410, rcy - 70), (rcx + 560, rcy - 70)],
        [(rcx - 240, rcy), (rcx - 330, rcy), (rcx - 400, rcy + 70), (rcx - 540, rcy + 70)],
        [(rcx, rcy - 240), (rcx, rcy - 330), (rcx + 60, rcy - 390), (rcx + 220, rcy - 390)],
        [(rcx, rcy + 240), (rcx, rcy + 320), (rcx - 60, rcy + 380), (rcx - 200, rcy + 380)],
    ]
    for pts in traces:
        ctx.set_source_rgba(0.0, 0.85, 1.0, 0.14)
        ctx.move_to(*pts[0])
        for p in pts[1:]:
            ctx.line_to(*p)
        ctx.stroke()
        ctx.arc(pts[-1][0], pts[-1][1], 4.0, 0, 2 * math.pi)
        ctx.fill()
    ctx.restore()

    # 6. Soft vignette to maximize legibility of log tail (left) and Cyberpunk Conky HUD (right)
    vig = cairo.RadialGradient(W * 0.48, H * 0.5, W * 0.22, W * 0.5, H * 0.5, W * 0.65)
    vig.add_color_stop_rgba(0.0, 0.0, 0.0, 0.0, 0.0)
    vig.add_color_stop_rgba(1.0, 0.02, 0.03, 0.05, 0.58)
    ctx.set_source(vig)
    ctx.paint()

    surface.write_to_png(OUT_4K)
    print(f"Generated 4K wallpaper:   {OUT_4K}")

    # Downscale 2x with high-quality filter for low-RAM swaybg default (1920x1080)
    surf_1080 = cairo.ImageSurface(cairo.FORMAT_ARGB32, W // 2, H // 2)
    c2 = cairo.Context(surf_1080)
    c2.scale(0.5, 0.5)
    c2.set_source_surface(surface, 0, 0)
    c2.get_source().set_filter(cairo.FILTER_BEST)
    c2.paint()
    surf_1080.write_to_png(OUT_1080)
    print(f"Generated 1080p wallpaper: {OUT_1080}")


if __name__ == "__main__":
    main()
