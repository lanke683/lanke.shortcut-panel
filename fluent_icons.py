# -*- coding: utf-8 -*-
"""Win11 风格符号图标渲染（Segoe Fluent Icons / Win10 回退 Segoe MDL2 Assets）。

只使用系统字体 glyph 渲染：不读取文件关联图标、不使用任何图片资源。
渲染时强制指定字体 face name，避免系统默认字体导致乱码/豆腐块。

用法::

    from fluent_icons import IconRenderer
    r = IconRenderer()                      # 自动按 OS 选字体和码点表
    r.draw(hdc, "folder", x, y, size=32, color=0x00FFFFFF)

API:
    is_win11()                  -> bool
    font_name()                 -> str   当前应使用的字体 face name
    codepoint(kind)             -> int   当前 OS 下该类型的码点
    IconRenderer(font=None)     -> 渲染器（按 OS 自动选字体/码点表）
        .draw(hdc, kind, x, y, size, color)      画单个图标，返回 bool
        .draw_centered(hdc, kind, rect, size, color)
        .close()                                  释放字体资源
"""

import ctypes
import sys
from ctypes import wintypes

# ---------------- 码点映射 ----------------
# Win11: Segoe Fluent Icons；Win10: Segoe MDL2 Assets（仅 app/action/shell 变，其余不变）
CODES_WIN11 = {
    "app":    0xEB3B,  # 程序/文件
    "folder": 0xE8B7,  # 文件夹
    "url":    0xE774,  # 网址/网页（地球）
    "action": 0xE755,  # 运行程序
    "script": 0xE755,  # 执行脚本
    "hotkey": 0xE755,  # 快捷键
    "shell":  0xE7F4,  # 系统文件/显示器
    "search": 0xE721,  # 搜索放大镜
}
CODES_WIN10 = {
    "app":    0xE7B4,  # 旧码点
    "folder": 0xE8B7,
    "url":    0xE774,
    "action": 0xE7F8,  # 旧码点
    "script": 0xE7F8,  # 同 action
    "hotkey": 0xE7F8,  # 同 action
    "shell":  0xE7C5,  # 旧码点
    "search": 0xE721,
}
FONT_WIN11 = "Segoe Fluent Icons"
FONT_WIN10 = "Segoe MDL2 Assets"

# ---------------- Win32 绑定 ----------------
g = ctypes.windll.gdi32
u = ctypes.windll.user32

g.CreateFontW.argtypes = [ctypes.c_int] * 5 + [wintypes.DWORD] * 8 + [wintypes.LPCWSTR]
g.CreateFontW.restype = wintypes.HFONT
g.SelectObject.argtypes = [wintypes.HDC, wintypes.HGDIOBJ]
g.SelectObject.restype = wintypes.HGDIOBJ
g.DeleteObject.argtypes = [wintypes.HGDIOBJ]
g.DeleteObject.restype = wintypes.BOOL
g.SetTextColor.argtypes = [wintypes.HDC, wintypes.COLORREF]
g.SetTextColor.restype = wintypes.COLORREF
g.SetBkMode.argtypes = [wintypes.HDC, ctypes.c_int]
g.SetBkMode.restype = ctypes.c_int
u.DrawTextW.argtypes = [wintypes.HDC, wintypes.LPCWSTR, ctypes.c_int,
                        ctypes.c_void_p, wintypes.UINT]
u.DrawTextW.restype = ctypes.c_int

TRANSPARENT = 1
DEFAULT_CHARSET = 1
DT_CENTER = 0x00000001
DT_VCENTER = 0x00000004
DT_SINGLELINE = 0x00000020


class RECT(ctypes.Structure):
    _fields_ = [("left", ctypes.c_long), ("top", ctypes.c_long),
                ("right", ctypes.c_long), ("bottom", ctypes.c_long)]


def is_win11():
    """Windows 11 = build >= 22000（Win10 与 Win11 的 major/minor 都是 10.0）。"""
    try:
        v = sys.getwindowsversion()
        return v.major > 10 or (v.major == 10 and v.build >= 22000)
    except Exception:
        return False


def font_name():
    return FONT_WIN11 if is_win11() else FONT_WIN10


def codes():
    return CODES_WIN11 if is_win11() else CODES_WIN10


def codepoint(kind):
    """返回当前 OS 下 kind 对应的码点；未知 kind 回退到 app。"""
    return codes().get(kind, codes()["app"])


def rgb(r, g_, b):
    """把 (r,g,b) 0-255 三元组转 COLORREF（注意低位是 R）。"""
    return (b << 16) | (g_ << 8) | r


class IconRenderer:
    """按 OS 自动选择字体与码点表，用 GDI 绘制符号图标。"""

    def __init__(self, font=None, size=32):
        self.font_face = font or font_name()
        self.size = size
        self._fonts = {}  # size -> HFONT，缓存避免重复创建

    def _get_font(self, size):
        size = int(size)
        if size not in self._fonts:
            hf = g.CreateFontW(-size, 0, 0, 0, 400, 0, 0, 0,
                               DEFAULT_CHARSET, 0, 0, 0, 0, self.font_face)
            self._fonts[size] = hf
        return self._fonts[size]

    def draw(self, hdc, kind, x, y, size=None, color=0x00FFFFFF):
        """在 (x,y) 左上角画一个图标。size 为像素边长，color 为 COLORREF。
        返回是否成功创建字体并绘制。"""
        size = size or self.size
        hf = self._get_font(size)
        if not hf:
            return False
        cp = codepoint(kind)
        old_font = g.SelectObject(hdc, hf)
        old_color = g.SetTextColor(hdc, color)
        old_bk = g.SetBkMode(hdc, TRANSPARENT)
        try:
            rc = RECT(x, y, x + size, y + size)
            u.DrawTextW(hdc, chr(cp), -1, ctypes.byref(rc),
                        DT_CENTER | DT_VCENTER | DT_SINGLELINE)
            return True
        finally:
            g.SelectObject(hdc, old_font)
            g.SetTextColor(hdc, old_color)
            g.SetBkMode(hdc, old_bk)

    def draw_centered(self, hdc, kind, rect, size=None, color=0x00FFFFFF):
        """在给定 RECT 内居中画图标。rect 为 RECT 实例或 (l,t,r,b) 四元组。"""
        if not isinstance(rect, RECT):
            rect = RECT(*rect)
        size = size or self.size
        cx = (rect.left + rect.right) // 2
        cy = (rect.top + rect.bottom) // 2
        return self.draw(hdc, kind, cx - size // 2, cy - size // 2, size, color)

    def close(self):
        for hf in self._fonts.values():
            if hf:
                g.DeleteObject(hf)
        self._fonts.clear()
