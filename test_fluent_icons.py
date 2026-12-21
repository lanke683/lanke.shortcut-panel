# -*- coding: utf-8 -*-
"""测试 fluent_icons：渲染全部类型图标看效果。直接运行: python test_fluent_icons.py"""
import ctypes
from ctypes import wintypes
import fluent_icons as F

# 要展示的全部类型
KINDS = ["app", "folder", "url", "action", "script", "hotkey", "shell", "search"]
LABELS = {
    "app": "app 程序/文件", "folder": "folder 文件夹", "url": "url 网址",
    "action": "action 运行程序", "script": "script 执行脚本",
    "hotkey": "hotkey 快捷键", "shell": "shell 系统文件", "search": "search 搜索",
}

g = ctypes.windll.gdi32
u = ctypes.windll.user32
WNDPROC = ctypes.WINFUNCTYPE(ctypes.c_long, wintypes.HWND, wintypes.UINT,
                             wintypes.WPARAM, wintypes.LPARAM)


class WNDCLASSW(ctypes.Structure):
    _fields_ = [("style", wintypes.UINT), ("lpfnWndProc", WNDPROC),
                ("cbClsExtra", ctypes.c_int), ("cbWndExtra", ctypes.c_int),
                ("hInstance", wintypes.HINSTANCE), ("hIcon", wintypes.HICON),
                ("hCursor", wintypes.HCURSOR), ("hbrBackground", wintypes.HBRUSH),
                ("lpszMenuName", wintypes.LPCWSTR), ("lpszClassName", wintypes.LPCWSTR)]


class PAINTSTRUCT(ctypes.Structure):
    _fields_ = [("hdc", wintypes.HDC), ("fErase", wintypes.BOOL),
                ("rcPaint", wintypes.RECT), ("fRestore", wintypes.BOOL),
                ("fIncUpdate", wintypes.BOOL), ("rgbReserved", ctypes.c_byte * 32)]


renderer = F.IconRenderer()
COLS = 4
CELL_W, CELL_H = 180, 130
PAD = 20
ROWS = (len(KINDS) + COLS - 1) // COLS
WIN_W = COLS * CELL_W + PAD * 2
WIN_H = ROWS * CELL_H + PAD * 2 + 60

# 文字字体（标签用）
label_font = g.CreateFontW(-16, 0, 0, 0, 400, 0, 0, 0, 1, 0, 0, 0, 0, "Microsoft YaHei UI")
title_font = g.CreateFontW(-20, 0, 0, 0, 500, 0, 0, 0, 1, 0, 0, 0, 0, "Microsoft YaHei UI")
u.DrawTextW.argtypes = [wintypes.HDC, wintypes.LPCWSTR, ctypes.c_int, ctypes.c_void_p, wintypes.UINT]
g.SelectObject.argtypes = [wintypes.HDC, wintypes.HGDIOBJ]
g.SelectObject.restype = wintypes.HGDIOBJ
g.SetTextColor.argtypes = [wintypes.HDC, wintypes.COLORREF]
g.SetBkMode.argtypes = [wintypes.HDC, ctypes.c_int]
g.FillRect.argtypes = [wintypes.HDC, ctypes.c_void_p, wintypes.HBRUSH]


def wndproc(hwnd, msg, wparam, lparam):
    if msg == 0x000F:  # WM_PAINT
        ps = PAINTSTRUCT()
        hdc = u.BeginPaint(hwnd, ctypes.byref(ps))
        try:
            bg = g.CreateSolidBrush(0x00202020)  # BGR: 深灰 #202020
            g.FillRect(hdc, ctypes.byref(ps.rcPaint), bg)
            g.DeleteObject(bg)
            g.SetBkMode(hdc, 1)

            # 标题
            title = "Fluent Icons 图标测试  |  字体: %s  |  Win11: %s" % (
                F.font_name(), F.is_win11())
            rc = F.RECT(PAD, 12, WIN_W - PAD, 44)
            old = g.SelectObject(hdc, title_font)
            g.SetTextColor(hdc, 0x00FFFFFF)
            u.DrawTextW(hdc, title, -1, ctypes.byref(rc), 0x00000004 | 0x00000040)
            g.SelectObject(hdc, old)

            # 每个图标
            for i, kind in enumerate(KINDS):
                row, col = divmod(i, COLS)
                cx = PAD + col * CELL_W
                cy = PAD + 50 + row * CELL_H

                # 卡片底色
                card = F.RECT(cx, cy, cx + CELL_W - 12, cy + CELL_H - 12)
                br = g.CreateSolidBrush(0x002B2B2B)
                g.FillRect(hdc, ctypes.byref(card), br)
                g.DeleteObject(br)

                # 图标（白色，48px，居中在卡片上半部）
                renderer.draw_centered(hdc, kind, (cx, cy + 6, cx + CELL_W - 12, cy + 78),
                                       size=48, color=0x00FFFFFF)

                # 标签 + 码点
                cp = F.codepoint(kind)
                rc2 = F.RECT(cx + 4, cy + 82, cx + CELL_W - 16, cy + CELL_H - 14)
                old = g.SelectObject(hdc, label_font)
                g.SetTextColor(hdc, 0x00BFBFBF)
                u.DrawTextW(hdc, LABELS[kind], -1, ctypes.byref(rc2),
                            0x00000001 | 0x00000004 | 0x00000020)
                g.SelectObject(hdc, old)
                rc3 = F.RECT(cx + 4, cy + 100, cx + CELL_W - 16, cy + CELL_H - 14)
                old = g.SelectObject(hdc, label_font)
                g.SetTextColor(hdc, 0x00808080)
                u.DrawTextW(hdc, "U+%04X" % cp, -1, ctypes.byref(rc3),
                            0x00000001 | 0x00000004 | 0x00000020)
                g.SelectObject(hdc, old)
        finally:
            u.EndPaint(hwnd, ctypes.byref(ps))
        return 0
    if msg == 0x0002:  # WM_DESTROY
        u.PostQuitMessage(0)
        return 0
    return u.DefWindowProcW(hwnd, msg, wparam, lparam)


def main():
    wc = WNDCLASSW()
    wc.style = 0
    wc.lpfnWndProc = WNDPROC(wndproc)
    wc.hInstance = g.GetModuleHandleW(None)
    wc.hCursor = u.LoadCursorW(None, ctypes.cast(ctypes.c_void_p(32512), wintypes.LPCWSTR))
    wc.hbrBackground = None
    wc.lpszClassName = "FluentIconsTest"
    u.RegisterClassW(ctypes.byref(wc))
    hwnd = u.CreateWindowExW(0, "FluentIconsTest", "Fluent Icons 测试", 0x00C00000,
                             100, 100, WIN_W, WIN_H, None, None, wc.hInstance, None)
    u.ShowWindow(hwnd, 5)
    u.UpdateWindow(hwnd)
    msg = wintypes.MSG()
    while u.GetMessageW(ctypes.byref(msg), None, 0, 0) > 0:
        u.TranslateMessage(ctypes.byref(msg))
        u.DispatchMessageW(ctypes.byref(msg))
    renderer.close()


if __name__ == "__main__":
    main()
