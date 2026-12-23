#!/usr/bin/env python3
"""
Renders the UAS Zone Filter app icon at every size macOS needs and packages
them into an .iconset. Pure numpy + stdlib (no Pillow / external libs).

Concept: a location pin (a UAS restriction zone) inside a drawn circular
search area, on a rounded blue "aviation" tile — i.e. "filter UAS zones by
circle", which is exactly what the app does.
"""
import os, sys, zlib, struct
import numpy as np

OUTDIR = sys.argv[1] if len(sys.argv) > 1 else "AppIcon.iconset"
os.makedirs(OUTDIR, exist_ok=True)


def lerp(a, b, t):
    return a + (b - a) * t


def cov(sdf, aa=1.0):
    """Anti-aliased coverage from a signed distance (positive = outside)."""
    return np.clip(0.5 - sdf / aa, 0.0, 1.0)


def over(dst, color, alpha):
    """Composite `color` (3, in 0..255) with coverage `alpha` (H,W) over dst."""
    a = alpha[..., None]
    c = np.array(color, float) / 255.0
    dst[..., :3] = dst[..., :3] * (1 - a) + c * a
    dst[..., 3:4] = a + dst[..., 3:4] * (1 - a)
    return dst


def tri_sdf(xx, yy, verts):
    """Approximate signed distance to a convex triangle (neg inside)."""
    import numpy as np
    a, b, c = [np.array(v, float) for v in verts]
    edges = [(a, b, c), (b, c, a), (c, a, b)]
    sdf = None
    for p0, p1, opp in edges:
        e = p1 - p0
        n = np.array([e[1], -e[0]], float)
        n /= (np.hypot(*n) + 1e-9)
        if np.dot(opp - p0, n) > 0:      # make normal point away from the opposite vertex
            n = -n
        d = (xx - p0[0]) * n[0] + (yy - p0[1]) * n[1]
        sdf = d if sdf is None else np.maximum(sdf, d)
    return sdf


def rounded_rect_sdf(xx, yy, cx, cy, hw, hh, r):
    qx = np.abs(xx - cx) - (hw - r)
    qy = np.abs(yy - cy) - (hh - r)
    ax = np.maximum(qx, 0.0)
    ay = np.maximum(qy, 0.0)
    outside = np.hypot(ax, ay)
    inside = np.minimum(np.maximum(qx, qy), 0.0)
    return outside + inside - r


def render(s):
    xx, yy = np.meshgrid(np.arange(s) + 0.5, np.arange(s) + 0.5)
    img = np.zeros((s, s, 4), float)
    aa = max(s / 256.0, 0.8)

    # --- rounded-rect tile with vertical gradient ---
    m = s * 0.055
    r = s * 0.2237
    rr = rounded_rect_sdf(xx, yy, s / 2, s / 2, s / 2 - m, s / 2 - m, r)
    tile = cov(rr, aa)
    t = (yy / s)[..., None]
    top = np.array([33, 150, 243], float) / 255.0      # #2196F3
    bot = np.array([13, 60, 140], float) / 255.0        # deep blue
    grad = lerp(top, bot, t)
    a = tile[..., None]
    img[..., :3] = img[..., :3] * (1 - a) + grad * a
    img[..., 3:4] = a + img[..., 3:4] * (1 - a)

    cx = s / 2
    cyc = s * 0.52                               # circle centre

    # --- faint filled search area ---
    disc = np.hypot(xx - cx, yy - cyc) - s * 0.30
    over(img, (255, 255, 255), cov(disc, aa) * tile * 0.12)

    # --- geofence ring (the drawn circle) ---
    ro, ri = s * 0.335, s * 0.285
    ring = np.maximum(np.hypot(xx - cx, yy - cyc) - ro,
                      ri - np.hypot(xx - cx, yy - cyc))
    over(img, (255, 255, 255), cov(ring, aa) * tile * 0.95)

    # --- location pin (teardrop = head circle + triangle) ---
    pin_cx = cx
    head_cy = s * 0.44
    rp = s * 0.11
    tip = (pin_cx, s * 0.665)
    left = (pin_cx - rp * 0.80, head_cy + rp * 0.55)
    right = (pin_cx + rp * 0.80, head_cy + rp * 0.55)
    head = np.hypot(xx - pin_cx, yy - head_cy) - rp
    tri = tri_sdf(xx, yy, [left, right, tip])
    pin = np.minimum(head, tri)

    # soft shadow under the pin for depth
    sh = np.hypot(xx - pin_cx, (yy - (s * 0.69)) * 2.4) - s * 0.075
    over(img, (10, 30, 70), cov(sh, aa * 2.2) * tile * 0.33)

    over(img, (229, 57, 53), cov(pin, aa) * tile)                 # red pin
    hole = np.hypot(xx - pin_cx, yy - head_cy) - rp * 0.42
    over(img, (255, 255, 255), cov(hole, aa) * tile)             # white dot

    return np.clip(img * 255.0 + 0.5, 0, 255).astype(np.uint8)


def write_png(path, arr):
    h, w, _ = arr.shape
    filt = np.concatenate([np.zeros((h, 1, 1), np.uint8),
                           arr.reshape(h, w, 4)], axis=1) if False else None
    rows = np.concatenate([np.zeros((h, 1), np.uint8),
                           arr.reshape(h, w * 4)], axis=1).astype(np.uint8)
    raw = rows.tobytes()
    comp = zlib.compress(raw, 9)

    def chunk(typ, data):
        return (struct.pack(">I", len(data)) + typ + data +
                struct.pack(">I", zlib.crc32(typ + data) & 0xffffffff))

    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n")
        f.write(chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)))
        f.write(chunk(b"IDAT", comp))
        f.write(chunk(b"IEND", b""))


# macOS .iconset required members: base size -> filename(s)
specs = [
    (16,  "icon_16x16.png"),
    (32,  "icon_16x16@2x.png"),
    (32,  "icon_32x32.png"),
    (64,  "icon_32x32@2x.png"),
    (128, "icon_128x128.png"),
    (256, "icon_128x128@2x.png"),
    (256, "icon_256x256.png"),
    (512, "icon_256x256@2x.png"),
    (512, "icon_512x512.png"),
    (1024, "icon_512x512@2x.png"),
]
cache = {}
for size, name in specs:
    if size not in cache:
        cache[size] = render(size)
    write_png(os.path.join(OUTDIR, name), cache[size])
    print("wrote", name, f"({size}x{size})")

# also drop a standalone preview
write_png(os.path.join(os.path.dirname(OUTDIR) or ".", "icon-preview.png"), cache[1024])
print("wrote icon-preview.png (1024x1024)")
