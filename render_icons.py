# -*- coding: utf-8 -*-
"""把定稿的 8 类彩色图标渲染成透明 PNG（纯 ctypes + GDI+，无 Pillow / 无窗口）。"""
import ctypes
import os
import re
import math
import struct
import zlib
from ctypes import wintypes

P = ctypes.c_void_p
gdiplus = ctypes.windll.gdiplus

SIZE = 128
BASE = 80.0
SCALE = SIZE / BASE

# ---------- GDI+ structures ----------
class GpStartupInput(ctypes.Structure):
    _fields_ = [("GdiplusVersion", wintypes.UINT), ("DebugEventCallback", P),
                ("SuppressBackgroundThread", wintypes.BOOL), ("SuppressExternalCodecs", wintypes.BOOL)]

class BitmapData(ctypes.Structure):
    _fields_ = [("Width", wintypes.UINT), ("Height", wintypes.UINT),
                ("Stride", ctypes.c_int), ("PixelFormat", ctypes.c_int),
                ("Scan0", P), ("Reserved", P)]

class RectF(ctypes.Structure):
    _fields_ = [("X", ctypes.c_float), ("Y", ctypes.c_float),
                ("W", ctypes.c_float), ("H", ctypes.c_float)]

# ---------- signatures ----------
SIG = [
    (gdiplus.GdiplusStartup, [ctypes.POINTER(wintypes.UINT), ctypes.POINTER(GpStartupInput), P], ctypes.c_int),
    (gdiplus.GdiplusShutdown, [wintypes.UINT], None),
    (gdiplus.GdipCreateBitmapFromScan0, [ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int, P, ctypes.POINTER(P)], ctypes.c_int),
    (gdiplus.GdipGetImageGraphicsContext, [P, ctypes.POINTER(P)], ctypes.c_int),
    (gdiplus.GdipDeleteGraphics, [P], ctypes.c_int),
    (gdiplus.GdipSetSmoothingMode, [P, ctypes.c_int], ctypes.c_int),
    (gdiplus.GdipGraphicsClear, [P, wintypes.UINT], ctypes.c_int),
    (gdiplus.GdipCreatePath, [ctypes.c_int, ctypes.POINTER(P)], ctypes.c_int),
    (gdiplus.GdipDeletePath, [P], ctypes.c_int),
    (gdiplus.GdipAddPathLine, [P, ctypes.c_float, ctypes.c_float, ctypes.c_float, ctypes.c_float], ctypes.c_int),
    (gdiplus.GdipClosePathFigure, [P], ctypes.c_int),
    (gdiplus.GdipCreateSolidFill, [wintypes.UINT, ctypes.POINTER(P)], ctypes.c_int),
    (gdiplus.GdipDeleteBrush, [P], ctypes.c_int),
    (gdiplus.GdipFillPath, [P, P, P], ctypes.c_int),
    (gdiplus.GdipCreatePen1, [wintypes.UINT, ctypes.c_float, ctypes.c_int, ctypes.POINTER(P)], ctypes.c_int),
    (gdiplus.GdipDeletePen, [P], ctypes.c_int),
    (gdiplus.GdipSetPenLineJoin, [P, ctypes.c_int], ctypes.c_int),
    (gdiplus.GdipSetPenStartCap, [P, ctypes.c_int], ctypes.c_int),
    (gdiplus.GdipSetPenEndCap, [P, ctypes.c_int], ctypes.c_int),
    (gdiplus.GdipDrawPath, [P, P, P], ctypes.c_int),
    (gdiplus.GdipSetClipPath, [P, P, ctypes.c_int], ctypes.c_int),
    (gdiplus.GdipResetClip, [P], ctypes.c_int),
    (gdiplus.GdipCreateFontFamilyFromName, [ctypes.c_wchar_p, P, ctypes.POINTER(P)], ctypes.c_int),
    (gdiplus.GdipDeleteFontFamily, [P], ctypes.c_int),
    (gdiplus.GdipCreateFont, [P, ctypes.c_float, ctypes.c_int, ctypes.c_int, ctypes.POINTER(P)], ctypes.c_int),
    (gdiplus.GdipDeleteFont, [P], ctypes.c_int),
    (gdiplus.GdipCreateStringFormat, [ctypes.c_int, wintypes.WORD, ctypes.POINTER(P)], ctypes.c_int),
    (gdiplus.GdipDeleteStringFormat, [P], ctypes.c_int),
    (gdiplus.GdipSetStringFormatAlign, [P, ctypes.c_int], ctypes.c_int),
    (gdiplus.GdipSetStringFormatLineAlign, [P, ctypes.c_int], ctypes.c_int),
    (gdiplus.GdipDrawString, [P, ctypes.c_wchar_p, ctypes.c_int, P, ctypes.POINTER(RectF), P, P], ctypes.c_int),
    (gdiplus.GdipBitmapLockBits, [P, P, ctypes.c_int, ctypes.c_int, ctypes.POINTER(BitmapData)], ctypes.c_int),
    (gdiplus.GdipBitmapUnlockBits, [P, ctypes.POINTER(BitmapData)], ctypes.c_int),
    (gdiplus.GdipDisposeImage, [P], ctypes.c_int),
]
for fn, arg, res in SIG:
    fn.argtypes = arg
    fn.restype = res

# ---------- constants ----------
PixelFormat32bppARGB = 0x0026200A
SmoothingModeHighQuality = 2
FillModeAlternate = 0
LineJoinRound = 2
LineCapRound = 1
UnitPixel = 2
CombineModeReplace = 0
LockModeRead = 1
FontStyleRegular = 0

def argb(hexrgb):
    h = hexrgb.lstrip("#")
    r, g, b = int(h[0:2], 16), int(h[2:4], 16), int(h[4:6], 16)
    return 0xFF000000 | (r << 16) | (g << 8) | b

# ---------- GDI+ session ----------
_token = wintypes.UINT(0)
_inp = GpStartupInput(); _inp.GdiplusVersion = 1
assert gdiplus.GdiplusStartup(ctypes.byref(_token), ctypes.byref(_inp), None) == 0

def new_surface():
    bmp = P()
    assert gdiplus.GdipCreateBitmapFromScan0(SIZE, SIZE, SIZE * 4, PixelFormat32bppARGB, None, ctypes.byref(bmp)) == 0
    gfx = P()
    assert gdiplus.GdipGetImageGraphicsContext(bmp, ctypes.byref(gfx)) == 0
    gdiplus.GdipSetSmoothingMode(gfx, SmoothingModeHighQuality)
    gdiplus.GdipGraphicsClear(gfx, 0)
    return bmp, gfx

def png_write(path, bmp):
    bd = BitmapData()
    assert gdiplus.GdipBitmapLockBits(bmp, None, LockModeRead, PixelFormat32bppARGB, ctypes.byref(bd)) == 0
    data = ctypes.string_at(bd.Scan0, bd.Stride * bd.Height)
    gdiplus.GdipBitmapUnlockBits(bmp, ctypes.byref(bd))
    rows = []
    for y in range(SIZE):
        row = bytearray()
        base = y * bd.Stride
        for x in range(SIZE):
            b, g, r, a = data[base + x * 4: base + x * 4 + 4]
            row.extend((r, g, b, a))
        rows.append(bytes(row))
    def chunk(tag, payload):
        return struct.pack(">I", len(payload)) + tag + payload + struct.pack(">I", zlib.crc32(tag + payload) & 0xFFFFFFFF)
    raw = b"".join(b"\x00" + r for r in rows)
    out = b"\x89PNG\r\n\x1a\n"
    out += chunk(b"IHDR", struct.pack(">IIBBBBB", SIZE, SIZE, 8, 6, 0, 0, 0))
    out += chunk(b"IDAT", zlib.compress(raw, 9))
    out += chunk(b"IEND", b"")
    with open(path, "wb") as f:
        f.write(out)

# ---------- path helpers ----------
def _arc_points(x1, y1, rx, ry, phi_deg, large, sweep, x2, y2, n=28):
    phi = math.radians(phi_deg)
    dx2, dy2 = (x1 - x2) / 2.0, (y1 - y2) / 2.0
    x1p = math.cos(phi) * dx2 + math.sin(phi) * dy2
    y1p = -math.sin(phi) * dx2 + math.cos(phi) * dy2
    rx, ry = abs(rx), abs(ry)
    lam = x1p * x1p / (rx * rx) + y1p * y1p / (ry * ry)
    if lam > 1:
        s = math.sqrt(lam); rx *= s; ry *= s
    num = rx * rx * ry * ry - rx * rx * y1p * y1p - ry * ry * x1p * x1p
    den = rx * rx * y1p * y1p + ry * ry * x1p * x1p
    co = math.sqrt(max(0.0, num / den)) * (-1 if bool(large) == bool(sweep) else 1)
    cxp = co * rx * y1p / ry
    cyp = -co * ry * x1p / rx
    cx = math.cos(phi) * cxp - math.sin(phi) * cyp + (x1 + x2) / 2.0
    cy = math.sin(phi) * cxp + math.cos(phi) * cyp + (y1 + y2) / 2.0
    def angle(ux, uy, vx, vy):
        return math.atan2(ux * vy - uy * vx, ux * vx + uy * vy)
    u1, v1 = (x1p - cxp) / rx, (y1p - cyp) / ry
    u2, v2 = (-x1p - cxp) / rx, (-y1p - cyp) / ry
    th1 = angle(1, 0, u1, v1)
    dth = angle(u1, v1, u2, v2)
    if not sweep and dth > 0: dth -= 2 * math.pi
    if sweep and dth < 0: dth += 2 * math.pi
    pts = []
    for i in range(n + 1):
        t = th1 + dth * i / n
        px = math.cos(phi) * rx * math.cos(t) - math.sin(phi) * ry * math.sin(t) + cx
        py = math.sin(phi) * rx * math.cos(t) + math.cos(phi) * ry * math.sin(t) + cy
        pts.append((px, py))
    return pts

TOKEN_RE = re.compile(r"[A-Za-z]|[-+]?(?:\d*\.\d+|\d+\.?)(?:[eE][-+]?\d+)?")

def parse_path(d):
    toks = TOKEN_RE.findall(d)
    subs, cur = [], []
    i = 0
    cmd = None
    x = y = 0.0
    sx = sy = 0.0
    def num():
        nonlocal i
        v = float(toks[i]); i += 1; return v
    while i < len(toks):
        if toks[i].isalpha():
            cmd = toks[i]; i += 1
        if cmd in ("M", "m"):
            nx, ny = num(), num()
            if cur: subs.append(cur); cur = []
            x, y = nx, ny; sx, sy = x, y
            cur.append((x, y))
            cmd = "L"
        elif cmd in ("L", "l"):
            x, y = num(), num(); cur.append((x, y))
        elif cmd in ("H", "h"):
            x = num(); cur.append((x, y))
        elif cmd in ("V", "v"):
            y = num(); cur.append((x, y))
        elif cmd in ("Q", "q"):
            cx, cy, nx, ny = num(), num(), num(), num()
            x0, y0 = x, y
            for k in range(1, 17):
                t = k / 16.0; u = 1 - t
                cur.append((u*u*x0 + 2*u*t*cx + t*t*nx, u*u*y0 + 2*u*t*cy + t*t*ny))
            x, y = nx, ny
        elif cmd in ("C", "c"):
            c1x, c1y, c2x, c2y, nx, ny = num(), num(), num(), num(), num(), num()
            x0, y0 = x, y
            for k in range(1, 17):
                t = k / 16.0; u = 1 - t
                cur.append((u*u*u*x0 + 3*u*u*t*c1x + 3*u*t*t*c2x + t*t*t*nx,
                            u*u*u*y0 + 3*u*u*t*c1y + 3*u*t*t*c2y + t*t*t*ny))
            x, y = nx, ny
        elif cmd in ("A", "a"):
            rx, ry, rot, large, sweep, nx, ny = num(), num(), num(), num(), num(), num(), num()
            pts = _arc_points(x, y, rx, ry, rot, large, sweep, nx, ny)
            cur.extend(pts[1:])
            x, y = nx, ny
        elif cmd in ("Z", "z"):
            if cur:
                cur.append((sx, sy)); subs.append(cur); cur = []
            x, y = sx, sy
        else:
            raise ValueError("unsupported cmd " + str(cmd))
    if cur: subs.append(cur)
    return subs

def make_path(subs, close=True):
    path = P()
    assert gdiplus.GdipCreatePath(FillModeAlternate, ctypes.byref(path)) == 0
    for pts in subs:
        for idx, (px, py) in enumerate(pts):
            if idx == 0:
                continue
        if len(pts) >= 2:
            ax, ay = pts[0]
            for (bx, by) in pts[1:]:
                gdiplus.GdipAddPathLine(path, ax * SCALE, ay * SCALE, bx * SCALE, by * SCALE)
                ax, ay = bx, by
        if close and len(pts) >= 2:
            gdiplus.GdipAddPathLine(path, ax * SCALE, ay * SCALE, pts[0][0] * SCALE, pts[0][1] * SCALE)
            gdiplus.GdipClosePathFigure(path)
    return path

def fill(g, d, color):
    path = make_path(parse_path(d), close=True)
    brush = P()
    gdiplus.GdipCreateSolidFill(argb(color), ctypes.byref(brush))
    gdiplus.GdipFillPath(g, brush, path)
    gdiplus.GdipDeleteBrush(brush)
    gdiplus.GdipDeletePath(path)
    return path

def stroke(g, d, color, width):
    path = make_path(parse_path(d), close=False)
    pen = P()
    gdiplus.GdipCreatePen1(argb(color), width * SCALE, UnitPixel, ctypes.byref(pen))
    gdiplus.GdipSetPenLineJoin(pen, LineJoinRound)
    gdiplus.GdipSetPenStartCap(pen, LineCapRound)
    gdiplus.GdipSetPenEndCap(pen, LineCapRound)
    gdiplus.GdipDrawPath(g, pen, path)
    gdiplus.GdipDeletePen(pen)
    gdiplus.GdipDeletePath(path)

def rounded_rect(x, y, w, h, r):
    d = "M%.2f %.2f H%.2f Q%.2f %.2f %.2f %.2f V%.2f Q%.2f %.2f %.2f %.2f H%.2f Q%.2f %.2f %.2f %.2f V%.2f Q%.2f %.2f %.2f %.2f Z" % (
        x + r, y, x + w - r, x + w, y, x + w, y + r,
        y + h - r, x + w, y + h, x + w - r, y + h,
        x + r, x, y + h, x, y + h - r,
        y + r, x, y, x, y + r)
    return d

def highlight(g, shape_d, top_h, color):
    clip = make_path(parse_path(shape_d), close=True)
    gdiplus.GdipSetClipPath(g, clip, CombineModeReplace)
    fill(g, "M0 0 H80 V%.2f H0 Z" % top_h, color)
    gdiplus.GdipResetClip(g)
    gdiplus.GdipDeletePath(clip)

def text(g, s, box, size, color):
    fam, font, sf, brush = P(), P(), P(), P()
    gdiplus.GdipCreateFontFamilyFromName("Segoe UI", None, ctypes.byref(fam))
    gdiplus.GdipCreateFont(fam, size * SCALE, FontStyleRegular, UnitPixel, ctypes.byref(font))
    gdiplus.GdipCreateStringFormat(0, 0, ctypes.byref(sf))
    gdiplus.GdipSetStringFormatAlign(sf, 1)
    gdiplus.GdipSetStringFormatLineAlign(sf, 1)
    gdiplus.GdipCreateSolidFill(argb(color), ctypes.byref(brush))
    r = RectF(box[0] * SCALE, box[1] * SCALE, box[2] * SCALE, box[3] * SCALE)
    gdiplus.GdipDrawString(g, s, -1, font, ctypes.byref(r), sf, brush)
    gdiplus.GdipDeleteBrush(brush); gdiplus.GdipDeleteStringFormat(sf)
    gdiplus.GdipDeleteFont(font); gdiplus.GdipDeleteFontFamily(fam)

# ---------- 8 icons ----------
def draw_app(g):
    fill(g, "M40 10 L66 25 L40 40 L14 25 Z", "#8FC0EA")
    fill(g, "M14 25 L40 40 L40 70 L14 55 Z", "#5B9BD5")
    fill(g, "M40 40 L66 25 L66 55 L40 70 Z", "#407CB8")

def draw_folder(g):
    d = "M6 24 Q6 16 14 16 H32 L40 26 H66 Q74 26 74 34 V58 Q74 66 66 66 H14 Q6 66 6 58 Z"
    fill(g, d, "#3CBFA0")
    highlight(g, d, 38, "#7DDCC0")

def draw_url(g):
    d = "M24 60 Q9 60 9 45 Q9 33 21 32 Q24 19 37 19 Q50 19 53 31 Q65 32 65 45 Q65 60 50 60 Z"
    fill(g, d, "#9B7FD4")
    highlight(g, d, 34, "#C4B0E8")

def draw_action(g):
    fill(g, "M20 12 L20 52 L31 41 L39 58 L47 54 L39 38 L54 36 Z", "#EF8A62")
    stroke(g, "M58 20 A16 16 0 0 1 62 38", "#EF8A62", 6)

def draw_script(g):
    fill(g, "M14 8 H48 L66 26 V70 H14 Z", "#E583B5")
    fill(g, "M48 8 V26 H66 Z", "#F2B4D5")
    stroke(g, "M30 40 L22 48 L30 56", "#FFFFFF", 5)
    stroke(g, "M38 58 L48 38", "#FFFFFF", 5)
    stroke(g, "M46 48 H56", "#FFFFFF", 5)

def draw_hotkey(g):
    d = rounded_rect(8, 16, 64, 48, 12)
    fill(g, d, "#6C9BE8")
    highlight(g, d, 38, "#9DBDF2")
    text(g, "Ctrl +", (8, 16, 64, 48), 17, "#FFFFFF")

def draw_shell(g):
    d = rounded_rect(8, 14, 64, 44, 6)
    fill(g, d, "#8794A8")
    highlight(g, d, 28, "#B3BDCC")
    fill(g, rounded_rect(14, 20, 52, 32, 3), "#2E2E2E")
    stroke(g, "M40 58 V66", "#8794A8", 7)
    stroke(g, "M26 68 H54", "#8794A8", 7)

def draw_search(g):
    stroke(g, "M49 30 A19 19 0 1 0 11 30 A19 19 0 1 0 49 30", "#8DC63F", 10)
    stroke(g, "M46 46 L63 63", "#8DC63F", 10)

ICONS = [
    ("app", draw_app), ("folder", draw_folder), ("url", draw_url),
    ("action", draw_action), ("script", draw_script), ("hotkey", draw_hotkey),
    ("shell", draw_shell), ("search", draw_search),
]

outdir = os.path.join(os.path.dirname(os.path.abspath(__file__)), "icons")
os.makedirs(outdir, exist_ok=True)
for name, fn in ICONS:
    bmp, gfx = new_surface()
    try:
        fn(gfx)
        path = os.path.join(outdir, name + ".png")
        png_write(path, bmp)
        print("OK", name, path)
    finally:
        gdiplus.GdipDeleteGraphics(gfx)
        gdiplus.GdipDisposeImage(bmp)

gdiplus.GdiplusShutdown(_token.value)
