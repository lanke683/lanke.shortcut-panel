# -*- coding: utf-8 -*-
"""纯 Win32 自绘启动器窗口（零第三方依赖，只用 ctypes）。

为什么自绘：Win顺 hostUi 是宿主渲染的标准窗口，拖动/缩放/Aero Snap 都归系统，
插件无法做贴边隐藏。本模块直接用 user32/gdi32 画一个 WS_POPUP 无边框分层窗口：
  * Aero Snap 只接管"标题栏拖动"(WM_NC...HTCAPTION)，本窗口整块是客户区，
    拖动自己用 SetWindowPos 处理 -> 系统分屏永不触发，也不会抢占。
  * 边缘用 WM_NCHITTEST 返回 HTLEFT 等 -> 系统提供缩放手柄，自由缩放。
  * WM_TIMER 轮询鼠标 + SetWindowPos -> 自由态/贴边态，靠近边缘滑出。

线程：窗口在独立线程创建并跑消息循环；主线程留给 winshun.serve()。
窗口线程调 plugin.tool() 是 SDK 明确支持的。
"""
import ctypes
from ctypes import wintypes
import math
import os
import re
import sys
import threading
import time

u = ctypes.windll.user32
g = ctypes.windll.gdi32
k = ctypes.windll.kernel32
ole32 = ctypes.windll.ole32
shell32 = ctypes.windll.shell32   # 不能叫 sh：_thread 等处用 sh 表示屏幕高度，会覆盖它
dwmapi = ctypes.windll.dwmapi     # 菜单窗口去白边 / 深色边框

# ---- constants ----
CS_HREDRAW, CS_VREDRAW, CS_DBLCLKS = 0x0002, 0x0001, 0x0008
WS_POPUP, WS_THICKFRAME, WS_VISIBLE = 0x80000000, 0x00040000, 0x10000000
WS_EX_LAYERED, WS_EX_TOOLWINDOW, WS_EX_TOPMOST = 0x00080000, 0x00000080, 0x00000008
WS_EX_NOACTIVATE = 0x08000000   # 面板永不抢焦点：点击磁贴时焦点仍在目标窗口，模拟按键才能发给它
LWA_ALPHA = 0x00000002
# 逐像素 alpha：让背景半透明、图标文字保持不透明（UpdateLayeredWindow）
ULW_ALPHA = 0x00000002
AC_SRC_OVER = 0x00
AC_SRC_ALPHA = 0x01
IDC_ARROW = 32512
WM_CREATE, WM_DESTROY, WM_SIZE, WM_PAINT, WM_CLOSE = 0x0001, 0x0002, 0x0005, 0x000F, 0x0010
WM_LBUTTONDOWN, WM_LBUTTONUP, WM_LBUTTONDBLCLK = 0x0201, 0x0202, 0x0203
WM_RBUTTONDOWN, WM_RBUTTONUP, WM_MOUSEMOVE, WM_NCHITTEST = 0x0204, 0x0205, 0x0200, 0x0084
WM_SETCURSOR = 0x0020
WM_KEYDOWN, WM_ERASEBKGND = 0x0100, 0x0014
WM_QUIT = 0x0012
PM_REMOVE = 0x0001
VK_ESCAPE, VK_RETURN, VK_LEFT, VK_UP, VK_RIGHT, VK_DOWN = 0x1B, 0x0D, 0x25, 0x26, 0x27, 0x28
# 快捷键录制 / 模拟发出：修饰键与按键事件标志
VK_SHIFT, VK_CONTROL, VK_MENU = 0x10, 0x11, 0x12   # Alt = VK_MENU
VK_LWIN, VK_RWIN = 0x5B, 0x5C
VK_CAPITAL, VK_NUMLOCK, VK_SCROLL = 0x14, 0x90, 0x91
KEYEVENTF_KEYUP = 0x0002
WM_TIMER, WM_COMMAND, WM_EXITSIZEMOVE = 0x0113, 0x0111, 0x0232
WM_DROPFILES = 0x0233
WM_GETMINMAXINFO = 0x0024
# 就地重命名（磁贴文字上直接编辑）
WS_CHILD, WS_BORDER = 0x40000000, 0x00800000
ES_AUTOHSCROLL, ES_CENTER = 0x00000080, 0x00000001
EM_SETSEL, WM_SETFONT = 0x00B1, 0x0030
WM_GETTEXT, WM_GETTEXTLENGTH = 0x000D, 0x000E
WM_GETDLGCODE, WM_KILLFOCUS, WM_CTLCOLOREDIT = 0x0087, 0x0008, 0x0133
DLGC_WANTALLKEYS = 0x0004
GWLP_WNDPROC = -4
VK_TAB = 0x09
WM_DRAWITEM, WM_MEASUREITEM = 0x002B, 0x002C
ODT_MENU, MF_OWNERDRAW, MF_GRAYED = 1, 0x100, 0x1
ODS_SELECTED, ODS_GRAYED, ODS_DISABLED, ODS_CHECKED = 0x1, 0x2, 0x4, 0x8
WM_APP = 0x8000
# SHGetFileInfo flags
SHGFI_ICON = 0x000000100
SHGFI_LARGEICON = 0x000000000
SHGFI_SMALLICON = 0x000000001
SHGFI_ADDOVERLAYS = 0x000000020
SHGFI_PIDL = 0x000000008   # SHGFI_PIDL 真实值为 0x8（0x1 是 SHGFI_SMALLICON）
DI_NORMAL = 0x0003
APP_SHOW, APP_HIDE, APP_REFRESH, APP_QUIT, APP_TOP, APP_DOCK, APP_REDRAW, APP_RELOAD, APP_STYLE = (
    WM_APP + 1, WM_APP + 2, WM_APP + 3, WM_APP + 4, WM_APP + 5, WM_APP + 6, WM_APP + 7, WM_APP + 8, WM_APP + 9)
WM_SHELL_DROP = WM_APP + 30   # 原生 IDropTarget 的 Drop 桩 PostMessage 过来的消息
GWL_EXSTYLE = -20
DWMWA_USE_IMMERSIVE_DARK_MODE = 20   # Win10 20H1+ / Win11
DWMWA_BORDER_COLOR = 34              # Win11 22000+
HTCLIENT, HTLEFT, HTRIGHT, HTTOP, HTTOPLEFT, HTTOPRIGHT = 1, 10, 11, 12, 13, 14
HTBOTTOM, HTBOTTOMLEFT, HTBOTTOMRIGHT = 15, 16, 17
SW_HIDE, SW_SHOW = 0, 5
HWND_TOP, HWND_TOPMOST, HWND_NOTOPMOST = 0, -1, -2
SWP_NOSIZE, SWP_NOMOVE, SWP_NOZORDER, SWP_NOACTIVATE, SWP_SHOWWINDOW = 0x1, 0x2, 0x4, 0x10, 0x40
SPI_GETWORKAREA, SM_CXSCREEN, SM_CYSCREEN = 0x0030, 0, 1
# 多显示器：按窗口所在屏取工作区/尺寸，不再只认主屏
MONITOR_DEFAULTTONULL, MONITOR_DEFAULTTOPRIMARY, MONITOR_DEFAULTTONEAREST = 0, 1, 2
WM_DPICHANGED = 0x02E0
# 线程级 DPI 感知：PER_MONITOR_AWARE_V2 = (DPI_AWARENESS_CONTEXT)-4
# 用线程级而非进程级，避免被宿主已设的感知级别挡住，跨到不同 DPI 的屏时不被系统整体放大。
DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 = ctypes.c_void_p(-4)
MF_STRING, MF_SEPARATOR, MF_CHECKED, MF_POPUP = 0x0, 0x800, 0x8, 0x10
TPM_RIGHTBUTTON, TPM_RETURNCMD, TPM_NONOTIFY = 0x2, 0x100, 0x80
DT_CENTER, DT_VCENTER, DT_SINGLELINE, DT_CALCRECT, DT_LEFT = 1, 4, 0x20, 0x400, 0
TRANSPARENT, SRCCOPY = 1, 0x00CC0020
MK_LBUTTON = 0x0001
TIMER_ID = 1

# ---- structs ----
WNDPROC = ctypes.WINFUNCTYPE(ctypes.c_ssize_t, wintypes.HWND, wintypes.UINT,
                             wintypes.WPARAM, wintypes.LPARAM)

# ---- 就地重命名的 Edit 子类化 ----
# 模块级唯一 WNDPROC + 全局状态：Edit 是临时子窗口，回调指针必须全程保活，
# 否则被 GC 后下一次子类化会崩（与图标选择器同样的坑）。
_INLINE_EDITS = {}   # edit_hwnd -> dict(launcher, orig, ref, is_cat, finishing)


def _inline_edit_proc(hwnd, msg, wparam, lparam):
    st = _INLINE_EDITS.get(hwnd)
    try:
        # 顶层 Edit 的 WM_CTLCOLOREDIT 发给自己（不再是子窗口、父面板收不到），
        # 在这里设深色底 + 浅色字，和面板配色一致。画刷模块级保活。
        if msg == WM_CTLCOLOREDIT:
            hdc = wparam
            g.SetBkColor(hdc, C_EDIT_BG)
            g.SetTextColor(hdc, C_TEXT)
            if not getattr(_inline_edit_proc, "_brush", None):
                _inline_edit_proc._brush = g.CreateSolidBrush(C_EDIT_BG)
            return _inline_edit_proc._brush
        if st and not st.get("finishing"):
            if msg == WM_KEYDOWN:
                if wparam == VK_RETURN:
                    st["launcher"]._finish_inline_rename(hwnd, True)
                    return 0
                if wparam == VK_ESCAPE:
                    st["launcher"]._finish_inline_rename(hwnd, False)
                    return 0
            if msg == WM_KILLFOCUS:
                # 点到别处/失焦即视为确认，和 Windows 资源管理器重命名一致
                st["launcher"]._finish_inline_rename(hwnd, True)
                return 0
    except Exception:
        pass
    if st and st.get("orig"):
        return u.CallWindowProcW(st["orig"], hwnd, msg, wparam, lparam)
    return u.DefWindowProcW(hwnd, msg, wparam, lparam)


_INLINE_EDIT_WNDPROC = WNDPROC(_inline_edit_proc)


class WNDCLASSW(ctypes.Structure):
    _fields_ = [("style", wintypes.UINT), ("lpfnWndProc", WNDPROC),
                ("cbClsExtra", ctypes.c_int), ("cbWndExtra", ctypes.c_int),
                ("hInstance", wintypes.HINSTANCE), ("hIcon", wintypes.HICON),
                ("hCursor", wintypes.HANDLE), ("hbrBackground", wintypes.HBRUSH),
                ("lpszMenuName", wintypes.LPCWSTR), ("lpszClassName", wintypes.LPCWSTR)]


class PAINTSTRUCT(ctypes.Structure):
    _fields_ = [("hdc", wintypes.HDC), ("fErase", wintypes.BOOL),
                ("rcPaint", wintypes.RECT), ("fRestore", wintypes.BOOL),
                ("fIncUpdate", wintypes.BOOL), ("rgbReserved", ctypes.c_byte * 32)]


class MINMAXINFO(ctypes.Structure):
    """WM_GETMINMAXINFO：窗口最小/最大可拖动尺寸。"""
    _fields_ = [("ptReserved", wintypes.POINT), ("ptMaxSize", wintypes.POINT),
                ("ptMaxPosition", wintypes.POINT), ("ptMinTrackSize", wintypes.POINT),
                ("ptMaxTrackSize", wintypes.POINT)]


class MONITORINFO(ctypes.Structure):
    """多显示器：单个显示器的尺寸与工作区（给 GetMonitorInfoW 用）。"""
    _fields_ = [("cbSize", wintypes.DWORD), ("rcMonitor", wintypes.RECT),
                ("rcWork", wintypes.RECT), ("dwFlags", wintypes.DWORD)]


class BLENDFUNCTION(ctypes.Structure):
    """UpdateLayeredWindow 的混合参数：源按逐像素 alpha 混合。"""
    _fields_ = [("BlendOp", ctypes.c_ubyte), ("BlendFlags", ctypes.c_ubyte),
                ("SourceConstantAlpha", ctypes.c_ubyte), ("AlphaFormat", ctypes.c_ubyte)]


class BITMAPINFOHEADER(ctypes.Structure):
    _fields_ = [("biSize", wintypes.DWORD), ("biWidth", wintypes.LONG),
                ("biHeight", wintypes.LONG), ("biPlanes", wintypes.WORD),
                ("biBitCount", wintypes.WORD), ("biCompression", wintypes.DWORD),
                ("biSizeImage", wintypes.DWORD), ("biXPelsPerMeter", wintypes.LONG),
                ("biYPelsPerMeter", wintypes.LONG), ("biClrUsed", wintypes.DWORD),
                ("biClrImportant", wintypes.DWORD)]


class BITMAPINFO(ctypes.Structure):
    _fields_ = [("bmiHeader", BITMAPINFOHEADER), ("bmiColors", wintypes.DWORD * 3)]


class MSG(ctypes.Structure):
    _fields_ = [("hwnd", wintypes.HWND), ("message", wintypes.UINT),
                ("wParam", wintypes.WPARAM), ("lParam", wintypes.LPARAM),
                ("time", wintypes.DWORD), ("pt", wintypes.POINT)]


# ---- native file / folder dialog structs ----
class OPENFILENAMEW(ctypes.Structure):
    _fields_ = [("lStructSize", wintypes.DWORD), ("hwndOwner", wintypes.HWND),
                ("hInstance", wintypes.HINSTANCE), ("lpstrFilter", wintypes.LPCWSTR),
                ("lpstrCustomFilter", wintypes.LPWSTR), ("nMaxCustFilter", wintypes.DWORD),
                ("nFilterIndex", wintypes.DWORD), ("lpstrFile", wintypes.LPWSTR),
                ("nMaxFile", wintypes.DWORD), ("lpstrFileTitle", wintypes.LPWSTR),
                ("nMaxFileTitle", wintypes.DWORD), ("lpstrInitialDir", wintypes.LPCWSTR),
                ("lpstrTitle", wintypes.LPCWSTR), ("Flags", wintypes.DWORD),
                ("nFileOffset", wintypes.WORD), ("nFileExtension", wintypes.WORD),
                ("lpstrDefExt", wintypes.LPCWSTR), ("lCustData", wintypes.LPARAM),
                ("lpfnHook", ctypes.c_void_p), ("lpTemplateName", wintypes.LPCWSTR),
                ("pvReserved", ctypes.c_void_p), ("dwReserved", wintypes.DWORD),
                ("FlagsEx", wintypes.DWORD)]


class SHFILEINFOW(ctypes.Structure):
    _fields_ = [("hIcon", wintypes.HICON), ("iIcon", ctypes.c_int),
                ("dwAttributes", wintypes.DWORD),
                ("szDisplayName", wintypes.WCHAR * 260),
                ("szTypeName", wintypes.WCHAR * 80)]


OFN_EXPLORER = 0x00080000
OFN_FILEMUSTEXIST = 0x00001000
OFN_PATHMUSTEXIST = 0x00000800
OFN_OVERWRITEPROMPT = 0x00000002
BIF_RETURNONLYFSDIRS = 0x00000001
BIF_NEWDIALOGSTYLE = 0x00000040


def _hk_log(msg):
    """录制/发出辅助函数的日志钩子：由 main 注入，默认静默。"""
    try:
        return _hk_log.fn(msg)
    except Exception:
        return None
_hk_log.fn = lambda m: None


# ---------------- 快捷键录制 / 模拟发出 ----------------
# 录制用 GetAsyncKeyState 轮询按键边沿（全局, 不依赖窗口焦点, 最稳）；
# 发出用 keybd_event 逐键按下/松开。组合键统一存成 "Ctrl+Alt+K" 这样的字符串。

# 修饰键：名称 -> VK 码
_HK_MODS = [("Ctrl", VK_CONTROL), ("Alt", VK_MENU), ("Shift", VK_SHIFT), ("Win", VK_LWIN)]
_HK_MOD_VKS = {VK_CONTROL, VK_MENU, VK_SHIFT, VK_LWIN, VK_RWIN}
# 这些键按住不代表"主键按下"，录制时忽略（否则单独按 Ctrl 就完成了）
_HK_IGNORE = _HK_MOD_VKS | {VK_CAPITAL, VK_NUMLOCK, VK_SCROLL}


def _vk_to_name(vk):
    """把虚拟键码转成可读名称，用于录制时生成组合键字符串。"""
    if 0x41 <= vk <= 0x5A:            # A-Z
        return chr(vk)
    if 0x30 <= vk <= 0x39:            # 0-9
        return chr(vk)
    if 0x70 <= vk <= 0x7B:            # F1-F12
        return "F%d" % (vk - 0x70 + 1)
    special = {
        VK_RETURN: "Enter", VK_ESCAPE: "Esc", VK_TAB: "Tab", 0x20: "Space",
        VK_LEFT: "Left", VK_UP: "Up", VK_RIGHT: "Right", VK_DOWN: "Down",
        0x08: "Backspace", 0x2E: "Delete", 0x2D: "Insert",
        0x24: "Home", 0x23: "End", 0x21: "PgUp", 0x22: "PgDn",
        0xBC: ",", 0xBD: "-", 0xBE: ".", 0xBF: "/", 0xBA: ";", 0xDB: "[",
        0xDC: "\\", 0xDD: "]", 0xC0: "`",
    }
    return special.get(vk)


def _name_to_vk(name):
    """把组合键字符串里的主键名转回 VK 码，用于模拟发出。"""
    s = str(name or "").strip()
    if len(s) == 1:
        ch = s.upper()
        if "A" <= ch <= "Z" or "0" <= ch <= "9":
            return ord(ch)
    if s.upper().startswith("F") and s[1:].isdigit():
        n = int(s[1:])
        if 1 <= n <= 12:
            return 0x70 + n - 1
    reverse = {
        "Enter": VK_RETURN, "Esc": VK_ESCAPE, "Tab": VK_TAB, "Space": 0x20,
        "Left": VK_LEFT, "Up": VK_UP, "Right": VK_RIGHT, "Down": VK_DOWN,
        "Backspace": 0x08, "Delete": 0x2E, "Insert": 0x2D, "Home": 0x24,
        "End": 0x23, "PgUp": 0x21, "PgDn": 0x22,
        ",": 0xBC, "-": 0xBD, ".": 0xBE, "/": 0xBF, ";": 0xBA,
        "[": 0xDB, "\\": 0xDC, "]": 0xDD, "`": 0xC0,
    }
    return reverse.get(s)


def parse_hotkey(combo):
    """把 "Ctrl+Alt+K" 解析成 ([修饰键VK...], 主键VK)；无效返回 (None, None)。"""
    parts = [p.strip() for p in re.split(r"[+＋\s]+", str(combo or "")) if p.strip()]
    mods, main = [], None
    alias = {"ctrl": VK_CONTROL, "alt": VK_MENU, "shift": VK_SHIFT,
             "win": VK_LWIN, "windows": VK_LWIN}
    for p in parts:
        low = p.lower()
        if low in alias:
            v = alias[low]
            if v not in mods:
                mods.append(v)
            continue
        main = _name_to_vk(p)
    if main is None:
        return None, None
    return mods, main


def send_hotkey(combo):
    """模拟发出一组按键：先按下修饰键，再按主键，松开主键，最后松开修饰键。"""
    mods, main = parse_hotkey(combo)
    if main is None:
        _hk_log("send_hotkey: invalid combo %r" % (combo,))
        return False
    # 诊断：记录发送瞬间的前台窗口。keybd_event 作用于前台窗口，若前台是面板
    # 自身或桌面，按键就没有可见效果——这是"点了没反应"最常见的原因。
    try:
        fg = u.GetForegroundWindow()
        _title_buf = ctypes.create_unicode_buffer(256)
        u.GetWindowTextW(fg, _title_buf, 256)
        _hk_log("send_hotkey %r: foreground=%s title=%r" % (combo, fg, _title_buf.value))
    except Exception:
        pass
    try:
        for vk in mods:
            u.keybd_event(vk, 0, 0, 0)
        u.keybd_event(main, 0, 0, 0)
        time.sleep(0.02)
        u.keybd_event(main, 0, KEYEVENTF_KEYUP, 0)
        for vk in reversed(mods):
            u.keybd_event(vk, 0, KEYEVENTF_KEYUP, 0)
        return True
    except Exception as e:
        _hk_log("send_hotkey failed: %r" % (e,))
        return False


def _down(vk):
    """读取虚拟键当前是否按下（全局，不依赖窗口焦点）。模块级共用。"""
    return bool(u.GetAsyncKeyState(vk) & 0x8000)


def record_hotkey(timeout=15.0, on_start=None):
    """录制一组按键：轮询 GetAsyncKeyState 检测主键按下的边沿，带上当前按住的修饰键。

    在调用线程里阻塞轮询（调用方放在后台线程）；Esc 取消返回空串，超时返回空串。
    返回规范化的组合键字符串，如 "Ctrl+Alt+K" / "F8" / "Ctrl+Shift+S"。
    """
    if on_start:
        try:
            on_start()
        except Exception:
            pass

    # 先记录当前按下的键，避免把录制前就按住的键算作新按下
    prev = {}
    scan_vks = list(range(0x41, 0x5B)) + list(range(0x30, 0x3A)) + \
               list(range(0x70, 0x7C)) + [VK_RETURN, VK_TAB, 0x20, VK_LEFT,
               VK_UP, VK_RIGHT, VK_DOWN, 0x08, 0x2E, 0x2D, 0x24, 0x23, 0x21,
               0x22, 0xBC, 0xBD, 0xBE, 0xBF, 0xBA, 0xDB, 0xDC, 0xDD, 0xC0]
    for vk in scan_vks:
        prev[vk] = _down(vk)

    deadline = time.time() + timeout
    while time.time() < deadline:
        # Esc 取消
        if _down(VK_ESCAPE):
            return ""
        # 逐个扫描主键的"松开->按下"边沿
        for vk in scan_vks:
            now = _down(vk)
            if now and not prev.get(vk):
                name = _vk_to_name(vk)
                if not name:
                    continue
                mods = [label for label, mvk in _HK_MODS if _down(mvk)]
                # Win 键（右 Win 也算）
                if _down(VK_RWIN) and "Win" not in mods:
                    mods.append("Win")
                return "+".join(mods + [name])
            prev[vk] = now
        time.sleep(0.02)
    return ""


# ---------------- 可见的快捷键录制窗口 ----------------
# 点击「添加快捷键」后弹出一个自绘窗口，实时显示录到的组合键，Esc 或点关闭取消。
# 录制逻辑复用 record_hotkey 的边沿检测；窗口在独立线程里跑自己的消息循环。
_REC_DLG = {"hwnd": None, "on_done": None, "combo": "", "preview": "",
            "deadline": 0.0, "lock_at": 0.0, "done": False, "prev": {},
            "scan_vks": [], "font_title": None, "font_big": None, "proc_ref": None}
_REC_CLASS_OK = False


def _rec_scan_vks():
    return list(range(0x41, 0x5B)) + list(range(0x30, 0x3A)) + \
           list(range(0x70, 0x7C)) + [VK_RETURN, VK_TAB, 0x20, VK_LEFT,
           VK_UP, VK_RIGHT, VK_DOWN, 0x08, 0x2E, 0x2D, 0x24, 0x23, 0x21,
           0x22, 0xBC, 0xBD, 0xBE, 0xBF, 0xBA, 0xDB, 0xDC, 0xDD, 0xC0]


def _rec_paint(hwnd):
    ps = PAINTSTRUCT()
    hdc = u.BeginPaint(hwnd, ctypes.byref(ps))
    try:
        rc = wintypes.RECT()
        u.GetClientRect(hwnd, ctypes.byref(rc))
        W, H = rc.right, rc.bottom
        # 深色底 + 圆角（窗口已 SetWindowRgn，这里只填色）
        br = g.CreateSolidBrush(C_BG)
        g.FillRect(hdc, ctypes.byref(_rect(0, 0, W, H)), br)
        g.DeleteObject(br)
        g.SetBkMode(hdc, TRANSPARENT)
        # 标题
        old = g.SelectObject(hdc, _REC_DLG["font_title"])
        g.SetTextColor(hdc, C_SUB)
        g.DrawTextW(hdc, "录制快捷键", -1, ctypes.byref(_rect(0, 12, W, 40)),
                    DT_CENTER | DT_VCENTER | DT_SINGLELINE)
        # 中间的按键显示（录到后高亮成大号）
        combo = _REC_DLG["combo"] or _REC_DLG["preview"]
        big = bool(_REC_DLG["combo"])
        f = _REC_DLG["font_big"] if big else _REC_DLG["font_title"]
        g.SelectObject(hdc, f)
        g.SetTextColor(hdc, C_ICON if big else C_TEXT)
        shown = combo if combo else "请按下组合键…"
        g.DrawTextW(hdc, shown, -1, ctypes.byref(_rect(12, 46, W - 12, 100)),
                    DT_CENTER | DT_VCENTER | DT_SINGLELINE)
        # 底部提示
        g.SelectObject(hdc, _REC_DLG["font_title"])
        g.SetTextColor(hdc, C_SUB)
        tip = "Esc / 点此窗口取消" if not _REC_DLG["combo"] else "松开按键后自动添加"
        g.DrawTextW(hdc, tip, -1, ctypes.byref(_rect(0, H - 34, W, H - 10)),
                    DT_CENTER | DT_VCENTER | DT_SINGLELINE)
        g.SelectObject(hdc, old)
    finally:
        u.EndPaint(hwnd, ctypes.byref(ps))


def _rec_finish(combo):
    """结束录制会话：回调 main 生成磁贴，然后关闭窗口。只执行一次。"""
    if _REC_DLG["done"]:
        return
    _REC_DLG["done"] = True
    hwnd = _REC_DLG["hwnd"]
    cb = _REC_DLG["on_done"]
    _hk_log("record dialog finished: combo=%r" % (combo,))
    if hwnd and u.IsWindow(hwnd):
        u.ShowWindow(hwnd, SW_HIDE)
    # 回调放后台线程，避免阻塞窗口消息循环
    if cb:
        threading.Thread(target=lambda: _safe_done(cb, combo), daemon=True).start()
    # 退出该线程的消息循环
    try:
        u.PostQuitMessage(0)
    except Exception:
        pass


def _safe_done(cb, combo):
    try:
        cb(combo)
    except Exception as e:
        _hk_log("record dialog callback failed: %r" % (e,))


def _rec_wndproc(hwnd, msg, wparam, lparam):
    if msg == WM_PAINT:
        _rec_paint(hwnd)
        return 0
    if msg == WM_ERASEBKGND:
        return 1
    if msg == WM_TIMER:
        now = time.time()
        if now >= _REC_DLG["deadline"]:
            _rec_finish("")
            return 0
        # Esc 取消
        if _down(VK_ESCAPE):
            _rec_finish("")
            return 0
        # 已锁定组合键：短暂显示后完成
        if _REC_DLG["combo"]:
            if now - _REC_DLG["lock_at"] >= 0.9:
                _rec_finish(_REC_DLG["combo"])
            return 0
        # 实时预览：当前按住的修饰键
        mods = [label for label, mvk in _HK_MODS if _down(mvk)]
        if _down(VK_RWIN):
            mods.append("Win")
        preview = "+".join(mods) + ("+" if mods else "")
        if preview != _REC_DLG["preview"]:
            _REC_DLG["preview"] = preview
            u.InvalidateRect(hwnd, None, True)
        # 边沿检测：按下新主键
        for vk in _REC_DLG["scan_vks"]:
            now_down = _down(vk)
            if now_down and not _REC_DLG["prev"].get(vk):
                name = _vk_to_name(vk)
                if name:
                    combo = "+".join(mods + [name])
                    _REC_DLG["combo"] = combo
                    _REC_DLG["lock_at"] = now
                    _hk_log("record dialog got combo=%r" % (combo,))
                    u.InvalidateRect(hwnd, None, True)
                    break
            _REC_DLG["prev"][vk] = now_down
        return 0
    if msg == WM_LBUTTONDOWN:
        _rec_finish("")
        return 0
    if msg == WM_CLOSE:
        _rec_finish("")
        return 0
    return u.DefWindowProcW(hwnd, msg, wparam, lparam)


def open_record_dialog(on_done, timeout=15.0):
    """弹出可见的录制窗口：实时显示按键，Esc/点击取消，录到后回调 on_done(combo)。
    在调用线程里阻塞跑消息循环；调用方应放后台线程。"""
    global _REC_CLASS_OK
    # 重置会话状态
    _REC_DLG.update({"combo": "", "preview": "", "deadline": time.time() + timeout,
                     "lock_at": 0.0, "done": False, "prev": {},
                     "on_done": on_done, "scan_vks": _rec_scan_vks()})
    for vk in _REC_DLG["scan_vks"]:
        _REC_DLG["prev"][vk] = _down(vk)

    # 窗口类（模块级引用保活 WNDPROC）
    if not _REC_CLASS_OK:
        _REC_DLG["proc_ref"] = WNDPROC(_rec_wndproc)
        wc = WNDCLASSW()
        wc.style = 0
        wc.lpfnWndProc = _REC_DLG["proc_ref"]
        wc.hInstance = k.GetModuleHandleW(None)
        wc.hCursor = u.LoadCursorW(None, ctypes.cast(ctypes.c_void_p(IDC_ARROW), wintypes.LPCWSTR))
        wc.hbrBackground = None
        wc.lpszClassName = "LankeRecordHotkeyWin"
        atom = u.RegisterClassW(ctypes.byref(wc))
        _REC_CLASS_OK = bool(atom) or ctypes.get_last_error() == 1410

    # 录制窗用系统 DPI 缩放，和主面板视觉一致
    try:
        _dc = u.GetDC(None)
        _dpi = g.GetDeviceCaps(_dc, 88)  # LOGPIXELSX
        u.ReleaseDC(None, _dc)
        s = _dpi / 96.0 if _dpi else 1.0
    except Exception:
        s = 1.0
    W, H = int(360 * s), int(150 * s)
    # 居中于主屏工作区
    mi = _monitor_info(point=None)
    cx = (mi.rcWork.left + mi.rcWork.right) // 2
    cy = (mi.rcWork.top + mi.rcWork.bottom) // 2
    x, y = cx - W // 2, cy - H // 2
    hwnd = u.CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_TOPMOST,
        "LankeRecordHotkeyWin", "录制快捷键", WS_POPUP,
        x, y, W, H, None, None, k.GetModuleHandleW(None), None)
    if not hwnd:
        _hk_log("record dialog CreateWindowEx failed err=%s" % ctypes.get_last_error())
        if on_done:
            _safe_done(on_done, "")
        return
    _REC_DLG["hwnd"] = hwnd
    r = max(4, int(round(10 * s)))
    hrgn = g.CreateRoundRectRgn(0, 0, W + 1, H + 1, r, r)
    if hrgn:
        u.SetWindowRgn(hwnd, hrgn, True)
    u.SetLayeredWindowAttributes(hwnd, 0, 255, LWA_ALPHA)
    _REC_DLG["font_title"] = g.CreateFontW(-int(round(13 * s)), 0, 0, 0, 400, 0, 0, 0, 1, 0, 0, 0, 0,
                                            "Microsoft YaHei UI")
    _REC_DLG["font_big"] = g.CreateFontW(-int(round(26 * s)), 0, 0, 0, 600, 0, 0, 0, 1, 0, 0, 0, 0,
                                          "Microsoft YaHei UI")
    u.ShowWindow(hwnd, SW_SHOW)
    u.UpdateWindow(hwnd)
    u.SetTimer(hwnd, 1, 30, None)
    try:
        u.SetForegroundWindow(hwnd)
    except Exception:
        pass
    msg = MSG()
    while not _REC_DLG["done"]:
        if u.PeekMessageW(ctypes.byref(msg), None, 0, 0, PM_REMOVE):
            if msg.message == WM_QUIT:
                break
            u.TranslateMessage(ctypes.byref(msg))
            u.DispatchMessageW(ctypes.byref(msg))
        else:
            time.sleep(0.004)
    # 清理
    try:
        u.KillTimer(hwnd, 1)
    except Exception:
        pass
    for key in ("font_title", "font_big"):
        if _REC_DLG[key]:
            g.DeleteObject(_REC_DLG[key])
            _REC_DLG[key] = None
    if u.IsWindow(hwnd):
        u.DestroyWindow(hwnd)
    _REC_DLG["hwnd"] = None


def pick_file(owner=None, title="选择文件", flt=None, initial_dir=None, prefill=None):
    """原生「打开文件」对话框：owner 传 None 便于从后台线程安全调用，返回路径或 None。

    现代文件对话框（Vista+ 的 IFileDialog）基于 COM、要求 STA。后台线程默认未初始化
    COM，若不初始化 GetOpenFileNameW 会静默失败（返回 False、无对话框），表现为"点了没反应"。
    这里按需初始化为 STA，调用结束后若是本次初始化的再反初始化。
    """
    ole = ctypes.windll.ole32
    inited = False
    try:
        hr = ole.CoInitializeEx(None, 0x2)  # COINIT_APARTMENTTHREADED
        inited = (hr == 0)                  # S_OK=本次初始化；S_FALSE=线程已初始化
    except Exception:
        pass
    try:
        cd = ctypes.windll.comdlg32
        fn = cd.GetOpenFileNameW
        fn.argtypes = [ctypes.POINTER(OPENFILENAMEW)]
        fn.restype = wintypes.BOOL
        buf = ctypes.create_unicode_buffer(1024)
        ofn = OPENFILENAMEW()
        ofn.lStructSize = ctypes.sizeof(OPENFILENAMEW)
        ofn.hwndOwner = owner or None
        ofn.lpstrFilter = flt or "所有文件\0*.*\0\0"
        # 指定初始目录：Windows 桌面把「用户桌面」和「公共桌面」合并显示，
        # 但文件对话框只看一个目录；不指定就会停在上次目录，公共桌面的程序全看不到。
        if initial_dir:
            ofn.lpstrInitialDir = str(initial_dir)
        # 强制打开目标目录的可靠做法：预填 lpstrFile 为「该目录下一个真实存在的
        # 文件路径」（不是目录路径！）。GetOpenFileName 见到完整文件路径会跳到它
        # 所在目录并预选它。注意：预填以 \ 结尾的目录路径会被 FILEMUSTEXIST 当成
        # 非法文件名（FNERR_INVALIDFILENAME=12290），导致对话框根本不弹——别那么做。
        if prefill:
            pf = str(prefill)[:len(buf) - 1]
            for _i, _ch in enumerate(pf):
                buf[_i] = _ch
        # lpstrFile 字段类型是 LPWSTR(c_wchar_p)，直接赋 c_wchar_Array 会触发
        # TypeError: incompatible types ... 导致对话框还没弹出就抛异常（点了没反应）。
        # 必须 cast 成 c_wchar_p 指针再赋值；buf 仍是原数组，对话框写入后 buf.value 可读。
        ofn.lpstrFile = ctypes.cast(buf, wintypes.LPWSTR)
        ofn.nMaxFile = len(buf)
        ofn.lpstrTitle = title
        ofn.Flags = OFN_EXPLORER | OFN_PATHMUSTEXIST | OFN_FILEMUSTEXIST
        ok = fn(ctypes.byref(ofn))
        if not ok:
            try:
                cd.CommDlgExtendedError.restype = wintypes.DWORD
                print("[pick_file] GetOpenFileNameW failed, err=%s" % cd.CommDlgExtendedError(),
                      file=sys.stderr, flush=True)
            except Exception:
                pass
        return buf.value if ok else None
    except Exception as e:
        print("[pick_file] exception: %r" % (e,), file=sys.stderr, flush=True)
        return None
    finally:
        if inited:
            try:
                ole.CoUninitialize()
            except Exception:
                pass


def _bind():
    # FillRect / DrawTextW 实际在 user32，这里挂到 g 上统一调用写法
    g.FillRect = u.FillRect
    g.DrawTextW = u.DrawTextW
    u.RegisterClassW.restype = wintypes.ATOM
    u.RegisterClassW.argtypes = [ctypes.POINTER(WNDCLASSW)]
    u.CreateWindowExW.restype = wintypes.HWND
    u.CreateWindowExW.argtypes = [wintypes.DWORD, wintypes.LPCWSTR, wintypes.LPCWSTR,
        wintypes.DWORD, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int,
        wintypes.HWND, wintypes.HMENU, wintypes.HINSTANCE, ctypes.c_void_p]
    u.DefWindowProcW.restype = ctypes.c_ssize_t
    u.DefWindowProcW.argtypes = [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM]
    u.BeginPaint.restype = wintypes.HDC
    u.BeginPaint.argtypes = [wintypes.HWND, ctypes.POINTER(PAINTSTRUCT)]
    u.EndPaint.argtypes = [wintypes.HWND, ctypes.POINTER(PAINTSTRUCT)]
    u.GetWindowRect.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.RECT)]
    u.GetClientRect.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.RECT)]
    u.SetWindowPos.argtypes = [wintypes.HWND, wintypes.HWND, ctypes.c_int, ctypes.c_int,
        ctypes.c_int, ctypes.c_int, wintypes.UINT]
    u.GetWindowLongW.argtypes = [wintypes.HWND, ctypes.c_int]
    u.GetWindowLongW.restype = ctypes.c_long
    u.GetCursorPos.argtypes = [ctypes.POINTER(wintypes.POINT)]
    u.GetAsyncKeyState.argtypes = [ctypes.c_int]
    u.GetAsyncKeyState.restype = ctypes.c_short
    u.ScreenToClient.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.POINT)]
    u.ClientToScreen.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.POINT)]
    u.SetCapture.argtypes = [wintypes.HWND]
    u.SetCapture.restype = wintypes.HWND
    u.GetCapture.restype = wintypes.HWND
    u.ReleaseCapture.restype = wintypes.BOOL
    u.SetFocus.argtypes = [wintypes.HWND]
    u.SetFocus.restype = wintypes.HWND
    u.SetForegroundWindow.argtypes = [wintypes.HWND]
    u.SetForegroundWindow.restype = wintypes.BOOL
    # 诊断：确认模拟按键时前台到底是哪个窗口（面板自己抢焦点会导致按键发给自己=没反应）
    u.GetForegroundWindow.restype = wintypes.HWND
    u.GetWindowTextW.argtypes = [wintypes.HWND, wintypes.LPWSTR, ctypes.c_int]
    u.GetWindowTextW.restype = ctypes.c_int
    u.DestroyWindow.argtypes = [wintypes.HWND]
    u.DestroyWindow.restype = wintypes.BOOL
    u.InvalidateRect.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.RECT), wintypes.BOOL]
    u.InvalidateRect.restype = wintypes.BOOL
    u.UpdateWindow.argtypes = [wintypes.HWND]
    u.UpdateWindow.restype = wintypes.BOOL
    u.LoadCursorW.restype = wintypes.HANDLE
    u.LoadCursorW.argtypes = [wintypes.HINSTANCE, wintypes.LPCWSTR]
    u.SetCursor.restype = wintypes.HANDLE
    u.SetCursor.argtypes = [wintypes.HANDLE]
    u.CreatePopupMenu.restype = wintypes.HMENU
    u.AppendMenuW.argtypes = [wintypes.HMENU, wintypes.UINT, ctypes.c_size_t, ctypes.c_void_p]
    g.GetTextExtentPoint32W.argtypes = [wintypes.HDC, wintypes.LPCWSTR, ctypes.c_int,
                                        ctypes.POINTER(wintypes.SIZE)]
    g.GetTextExtentPoint32W.restype = wintypes.BOOL
    try:
        u.GetDpiForSystem.restype = wintypes.UINT
    except Exception:
        pass
    u.DeleteMenu.argtypes = [wintypes.HMENU, wintypes.UINT, wintypes.UINT]
    u.DestroyMenu.argtypes = [wintypes.HMENU]
    u.DestroyMenu.restype = wintypes.BOOL
    u.TrackPopupMenu.argtypes = [wintypes.HMENU, wintypes.UINT, ctypes.c_int, ctypes.c_int,
        ctypes.c_int, wintypes.HWND, ctypes.c_void_p]
    u.GetSystemMetrics.argtypes = [ctypes.c_int]
    u.SystemParametersInfoW.argtypes = [wintypes.UINT, wintypes.UINT, ctypes.c_void_p, wintypes.UINT]
    # 多显示器：按窗口/点所在屏取显示器句柄与工作区
    u.MonitorFromWindow.argtypes = [wintypes.HWND, wintypes.DWORD]
    u.MonitorFromWindow.restype = wintypes.HMONITOR
    u.MonitorFromPoint.argtypes = [wintypes.POINT, wintypes.DWORD]
    u.MonitorFromPoint.restype = wintypes.HMONITOR
    u.GetMonitorInfoW.argtypes = [wintypes.HMONITOR, ctypes.POINTER(MONITORINFO)]
    u.GetMonitorInfoW.restype = wintypes.BOOL
    # 线程级 DPI 感知（Win10 1607+）：老系统没有则跳过，用进程级兜底
    try:
        u.SetThreadDpiAwarenessContext.argtypes = [ctypes.c_void_p]
        u.SetThreadDpiAwarenessContext.restype = ctypes.c_void_p
    except Exception:
        pass
    u.SetLayeredWindowAttributes.argtypes = [wintypes.HWND, wintypes.COLORREF, wintypes.BYTE, wintypes.DWORD]
    u.SetWindowRgn.argtypes = [wintypes.HWND, wintypes.HRGN, wintypes.BOOL]
    u.SetTimer.argtypes = [wintypes.HWND, ctypes.c_size_t, wintypes.UINT, ctypes.c_void_p]
    u.KillTimer.argtypes = [wintypes.HWND, ctypes.c_size_t]
    u.PostMessageW.argtypes = [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM]
    u.GetMessageW.argtypes = [ctypes.POINTER(MSG), wintypes.HWND, wintypes.UINT, wintypes.UINT]
    u.PeekMessageW.argtypes = [ctypes.POINTER(MSG), wintypes.HWND, wintypes.UINT, wintypes.UINT, wintypes.UINT]
    u.PeekMessageW.restype = wintypes.BOOL
    u.TranslateMessage.argtypes = [ctypes.POINTER(MSG)]
    u.DispatchMessageW.argtypes = [ctypes.POINTER(MSG)]
    u.PostQuitMessage.argtypes = [ctypes.c_int]
    u.IsWindow.argtypes = [wintypes.HWND]
    u.IsIconic.argtypes = [wintypes.HWND]
    u.ShowWindow.argtypes = [wintypes.HWND, ctypes.c_int]
    u.GetDC.argtypes = [wintypes.HWND]
    u.GetDC.restype = wintypes.HDC
    u.ReleaseDC.argtypes = [wintypes.HWND, wintypes.HDC]
    g.GetDeviceCaps.argtypes = [wintypes.HDC, ctypes.c_int]
    g.GetDeviceCaps.restype = ctypes.c_int
    # gdi32
    g.CreateCompatibleDC.argtypes = [wintypes.HDC]
    g.CreateCompatibleDC.restype = wintypes.HDC
    g.CreateCompatibleBitmap.argtypes = [wintypes.HDC, ctypes.c_int, ctypes.c_int]
    g.CreateCompatibleBitmap.restype = wintypes.HBITMAP
    g.SelectObject.argtypes = [wintypes.HDC, ctypes.c_void_p]
    g.SelectObject.restype = ctypes.c_void_p
    g.DeleteObject.argtypes = [ctypes.c_void_p]
    g.DeleteDC.argtypes = [wintypes.HDC]
    g.CreateSolidBrush.argtypes = [wintypes.COLORREF]
    g.CreateSolidBrush.restype = wintypes.HBRUSH
    g.FillRect.argtypes = [wintypes.HDC, ctypes.POINTER(wintypes.RECT), wintypes.HBRUSH]
    g.RoundRect.argtypes = [wintypes.HDC, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int,
        ctypes.c_int, ctypes.c_int]
    g.SetTextColor.argtypes = [wintypes.HDC, wintypes.COLORREF]
    g.SetBkMode.argtypes = [wintypes.HDC, ctypes.c_int]
    g.DrawTextW.argtypes = [wintypes.HDC, wintypes.LPCWSTR, ctypes.c_int,
        ctypes.POINTER(wintypes.RECT), wintypes.UINT]
    g.CreateFontW.restype = wintypes.HFONT
    g.CreateFontW.argtypes = [ctypes.c_int] * 13 + [wintypes.LPCWSTR]
    g.BitBlt.argtypes = [wintypes.HDC, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int,
        wintypes.HDC, ctypes.c_int, ctypes.c_int, wintypes.DWORD]
    # 逐像素 alpha：32bpp DIB + UpdateLayeredWindow（背景半透明、图标文字不透明）
    g.CreateDIBSection.argtypes = [wintypes.HDC, ctypes.POINTER(BITMAPINFO), wintypes.UINT,
        ctypes.POINTER(ctypes.c_void_p), wintypes.HANDLE, wintypes.DWORD]
    g.CreateDIBSection.restype = wintypes.HBITMAP
    u.UpdateLayeredWindow.argtypes = [wintypes.HWND, wintypes.HDC, ctypes.POINTER(wintypes.POINT),
        ctypes.POINTER(wintypes.SIZE), wintypes.HDC, ctypes.POINTER(wintypes.POINT),
        wintypes.COLORREF, ctypes.POINTER(BLENDFUNCTION), wintypes.DWORD]
    u.UpdateLayeredWindow.restype = wintypes.BOOL
    g.CreateRoundRectRgn.argtypes = [ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int,
        ctypes.c_int, ctypes.c_int]
    g.CreateRoundRectRgn.restype = wintypes.HRGN
    # 分层窗口 ULW 不认 SetWindowRgn：圆角必须在 DIB 里用 clip region 画出来
    g.SelectClipRgn.argtypes = [wintypes.HDC, wintypes.HRGN]
    g.SelectClipRgn.restype = ctypes.c_int
    # 拖拽排序的视觉反馈：高亮边框 + 越界红圈打叉
    g.CreatePen.argtypes = [ctypes.c_int, ctypes.c_int, wintypes.COLORREF]
    g.CreatePen.restype = ctypes.c_void_p
    g.GetStockObject.argtypes = [ctypes.c_int]
    g.GetStockObject.restype = ctypes.c_void_p   # NULL_PEN：RoundRect 只填充不描边
    g.MoveToEx.argtypes = [wintypes.HDC, ctypes.c_int, ctypes.c_int, ctypes.c_void_p]
    g.LineTo.argtypes = [wintypes.HDC, ctypes.c_int, ctypes.c_int]
    g.Ellipse.argtypes = [wintypes.HDC, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int]
    # drag & drop: WM_DROPFILES (shell32 sends plain file paths, no COM target needed)
    shell32.DragAcceptFiles.argtypes = [wintypes.HWND, wintypes.BOOL]
    shell32.DragQueryFileW.argtypes = [wintypes.HANDLE, wintypes.UINT, wintypes.LPWSTR, wintypes.UINT]
    shell32.DragQueryFileW.restype = wintypes.UINT
    shell32.DragFinish.argtypes = [wintypes.HANDLE]
    shell32.DragQueryPoint.argtypes = [wintypes.HANDLE, ctypes.POINTER(wintypes.POINT)]
    # real shell icons
    shell32.SHGetFileInfoW.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, ctypes.POINTER(SHFILEINFOW),
        wintypes.UINT, wintypes.UINT]
    shell32.SHGetFileInfoW.restype = ctypes.c_size_t
    # Shell 虚拟项（::{GUID}）解析 PIDL 取图标：纯 API 调用，窗口线程执行
    shell32.SHParseDisplayName.argtypes = [wintypes.LPCWSTR, ctypes.c_void_p,
        ctypes.POINTER(ctypes.c_void_p), ctypes.c_void_p, ctypes.POINTER(wintypes.DWORD)]
    shell32.SHParseDisplayName.restype = ctypes.c_long
    ole32.CoTaskMemFree.argtypes = [ctypes.c_void_p]
    u.DrawIconEx.argtypes = [wintypes.HDC, ctypes.c_int, ctypes.c_int, wintypes.HICON,
        ctypes.c_int, ctypes.c_int, wintypes.UINT, wintypes.HANDLE, wintypes.UINT]
    # ShellExecuteW：打开 shell:命名空间 / ::{GUID} 虚拟项
    shell32.ShellExecuteW.argtypes = [wintypes.HWND, wintypes.LPCWSTR, wintypes.LPCWSTR,
        wintypes.LPCWSTR, wintypes.LPCWSTR, ctypes.c_int]
    shell32.ShellExecuteW.restype = ctypes.c_void_p
    # 右键菜单深色外框 + 跟随面板透明度：枚举本进程的 #32768 菜单窗口并设置 DWM / 分层属性
    dwmapi.DwmSetWindowAttribute.argtypes = [wintypes.HWND, wintypes.DWORD,
        ctypes.c_void_p, wintypes.DWORD]
    dwmapi.DwmSetWindowAttribute.restype = ctypes.c_long
    u.FindWindowExW.argtypes = [wintypes.HWND, wintypes.HWND, wintypes.LPCWSTR, wintypes.LPCWSTR]
    u.FindWindowExW.restype = wintypes.HWND
    u.GetWindowThreadProcessId.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.DWORD)]
    u.GetWindowThreadProcessId.restype = wintypes.DWORD
    u.IsWindowVisible.argtypes = [wintypes.HWND]
    u.IsWindowVisible.restype = wintypes.BOOL
    u.GetWindowLongPtrW.argtypes = [wintypes.HWND, ctypes.c_int]
    u.GetWindowLongPtrW.restype = ctypes.c_ssize_t
    u.SetWindowLongPtrW.argtypes = [wintypes.HWND, ctypes.c_int, ctypes.c_ssize_t]
    u.SetWindowLongPtrW.restype = ctypes.c_ssize_t
    u.GetPropW.argtypes = [wintypes.HWND, wintypes.LPCWSTR]
    u.GetPropW.restype = wintypes.HANDLE
    u.SetPropW.argtypes = [wintypes.HWND, wintypes.LPCWSTR, wintypes.HANDLE]
    u.SetPropW.restype = wintypes.BOOL
    # 就地重命名所需的消息/子类化绑定
    u.SendMessageW.argtypes = [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM]
    u.SendMessageW.restype = ctypes.c_ssize_t
    u.CallWindowProcW.argtypes = [ctypes.c_ssize_t, wintypes.HWND, wintypes.UINT,
                                  wintypes.WPARAM, wintypes.LPARAM]
    u.CallWindowProcW.restype = ctypes.c_ssize_t
    g.SetBkColor.argtypes = [wintypes.HDC, wintypes.COLORREF]
    g.SetBkColor.restype = wintypes.COLORREF


_bind()

# 真实图标缓存：路径 -> HICON（进程内复用，避免每次重绘都向 shell 要图标）
_ICON_CACHE = {}

# 弹层专用小图标缓存（48x48）：弹层只把图标画到 16~32 px，无需 256x256 源图。
# 关闭弹层时整批释放，避免反复打开文件夹弹层导致内存只增不减。
_ICON_CACHE_POPUP = {}
_POPUP_ICON_MAX = 128

# ---- .lnk 快捷方式目标解析：用真实目标取图标，去掉左下角小箭头 ----
class _GUID(ctypes.Structure):
    _fields_ = [("Data1", ctypes.c_ulong), ("Data2", ctypes.c_ushort),
                ("Data3", ctypes.c_ushort), ("Data4", ctypes.c_ubyte * 8)]


def _mk_guid(d1, d2, d3, *b):
    return _GUID(d1, d2, d3, (ctypes.c_ubyte * 8)(*b))


_CLSID_SHELL_LINK = _mk_guid(0x00021401, 0, 0, 0xC0, 0, 0, 0, 0, 0, 0, 0x46)
_IID_ISHELL_LINKW = _mk_guid(0x000214F9, 0, 0, 0xC0, 0, 0, 0, 0, 0, 0, 0x46)
_IID_IPERSIST_FILE = _mk_guid(0x0000010B, 0, 0, 0xC0, 0, 0, 0, 0, 0, 0, 0x46)
_LNK_CACHE = {}  # lnk 规范路径 -> 目标路径（None 表示失败，不重复尝试）

# ---- 系统图标列表：磁贴取 SHIL_JUMBO 的 256x256，弹层取 SHIL_EXTRALARGE 的 48x48 ----
# 磁贴尺寸 55+ / 高DPI 需要 Jumbo 缩小绘制才无锯齿；弹层图标只画 16~32 px，
# 用 48x48 源图已足够（1.5~3 倍超采样），避免为每个弹层文件缓存 256x256 大图。
SHIL_EXTRALARGE = 2
SHIL_JUMBO = 4
SHGFI_SYSICONINDEX = 0x000004000
ILD_TRANSPARENT = 0x00000001
_IID_IImageList = _mk_guid(0x46EB5926, 0x582E, 0x4017,
                           0x9F, 0xDF, 0xE8, 0x99, 0x8D, 0xAA, 0x09, 0x50)
# IImageList vtable 布局：0-2 = IUnknown, 10 = GetIcon(int, uint, HICON*)
_GetIconProto = ctypes.WINFUNCTYPE(ctypes.c_long, ctypes.c_void_p, ctypes.c_int,
                                   ctypes.c_uint, ctypes.POINTER(wintypes.HICON))
_IMAGE_LISTS = {}
_IMAGE_LISTS_TRIED = set()


def _image_list(which):
    """按 SHIL_* 取 IImageList 指针并进程内缓存；失败返回 None 后不再重试。"""
    if which in _IMAGE_LISTS_TRIED:
        return _IMAGE_LISTS.get(which)
    _IMAGE_LISTS_TRIED.add(which)
    try:
        try:
            fn = shell32.SHGetImageList
        except AttributeError:
            fn = getattr(shell32, "#154")   # 部分系统只按序号导出
        fn.argtypes = [ctypes.c_int, ctypes.POINTER(_GUID), ctypes.POINTER(ctypes.c_void_p)]
        fn.restype = ctypes.c_long
        p = ctypes.c_void_p()
        hr = fn(which, ctypes.byref(_IID_IImageList), ctypes.byref(p))
        if hr == 0 and p.value:
            _IMAGE_LISTS[which] = p
    except Exception:
        pass
    return _IMAGE_LISTS.get(which)


def _jumbo_list():
    """取 IImageList(Jumbo) 指针，进程内缓存；失败返回 None 后不再重试。"""
    return _image_list(SHIL_JUMBO)


def _hd_icon_from_index(iicon, which=SHIL_JUMBO):
    """按系统图标索引从指定 IImageList 取 HICON；失败返回 None。"""
    p = _image_list(which)
    if not p or iicon < 0:
        return None
    try:
        vtbl = ctypes.cast(p, ctypes.POINTER(ctypes.POINTER(ctypes.c_void_p))).contents
        geticon = _GetIconProto(vtbl[10])
        hicon = wintypes.HICON()
        hr = geticon(p, iicon, ILD_TRANSPARENT, ctypes.byref(hicon))
        if hr == 0 and hicon.value:
            return hicon.value
    except Exception:
        pass
    return None


def _com_vtable(ptr):
    # 返回 POINTER(c_void_p)（可下标的 vtable 数组指针），不能是 c_void_p 标量，
    # 否则 _com_call 里 vt[index] 会抛 TypeError 并被静默吞掉，导致 .lnk 解析永远失败。
    return ctypes.cast(ptr, ctypes.POINTER(ctypes.POINTER(ctypes.c_void_p))).contents


def _com_call(vt, index, restype, argtypes, this, *args):
    fnptr = ctypes.cast(vt[index], ctypes.c_void_p).value
    return ctypes.WINFUNCTYPE(restype, ctypes.c_void_p, *argtypes)(fnptr)(this, *args)


def _resolve_lnk(path):
    """在独立线程里用 IShellLinkW 解析 .lnk 目标路径，失败返回 None。
    独立线程自带 COM 初始化，不干扰窗口线程的 COM 状态（拖放用了 COM）。"""
    result = {}

    def worker():
        ole = ctypes.windll.ole32
        ole.CoInitializeEx(None, 0)  # COINIT_MULTITHREADED
        link = ctypes.c_void_p()
        vt = None
        pf = ctypes.c_void_p()
        pvt = None
        try:
            hr = ole.CoCreateInstance(ctypes.byref(_CLSID_SHELL_LINK), None, 1,
                                      ctypes.byref(_IID_ISHELL_LINKW), ctypes.byref(link))
            if hr < 0 or not link.value:
                return
            vt = _com_vtable(link)
            hr = _com_call(vt, 0, ctypes.c_long,
                           [ctypes.POINTER(_GUID), ctypes.POINTER(ctypes.c_void_p)],
                           link, ctypes.byref(_IID_IPERSIST_FILE), ctypes.byref(pf))
            if hr < 0 or not pf.value:
                return
            pvt = _com_vtable(pf)
            hr = _com_call(pvt, 5, ctypes.c_long, [wintypes.LPCWSTR, ctypes.c_ulong],
                           pf, path, 0)  # IPersistFile::Load, STGM_READ
            if hr < 0:
                return
            buf = ctypes.create_unicode_buffer(1024)
            hr = _com_call(vt, 3, ctypes.c_long,
                           [wintypes.LPWSTR, ctypes.c_int, ctypes.c_void_p, ctypes.c_ulong],
                           link, buf, 1024, None, 0)  # IShellLinkW::GetPath
            if hr >= 0 and buf.value:
                result["target"] = buf.value
        except Exception:
            pass
        finally:
            try:
                if pvt is not None and pf.value:
                    _com_call(pvt, 2, ctypes.c_ulong, [], pf)  # IPersistFile::Release
                if vt is not None and link.value:
                    _com_call(vt, 2, ctypes.c_ulong, [], link)  # IShellLink::Release
            except Exception:
                pass
            try:
                ole.CoUninitialize()
            except Exception:
                pass

    t = threading.Thread(target=worker, daemon=True)
    t.start()
    t.join(timeout=2.0)
    return result.get("target")


def lnk_target(path):
    """带缓存地解析 .lnk 真实目标；非 .lnk 或失败返回 None。"""
    if not path or not path.lower().endswith(".lnk"):
        return None
    key = os.path.normcase(os.path.abspath(path))
    if key not in _LNK_CACHE:
        _LNK_CACHE[key] = _resolve_lnk(path)
    return _LNK_CACHE[key]


def open_shell(path):
    """用 ShellExecute 打开 shell:命名空间 / ::{GUID} / 普通路径。返回是否成功。"""
    if not path:
        return False
    try:
        r = shell32.ShellExecuteW(None, "open", path, None, None, 1)  # SW_SHOWNORMAL
        ok = int(r or 0) > 32
        if not ok:
            _log_last = ctypes.get_last_error()
        return ok
    except Exception:
        return False


def _shell_icon(path, small=False):
    """取文件/文件夹的真实系统图标（HICON），失败返回 None。结果缓存复用。
    small=True 供弹层使用：取 48x48 源图，放入可随时释放的独立缓存。"""
    if not path:
        return None
    # .lnk 快捷方式：换成真实目标再取图标，避免系统叠加的小箭头；
    # 目标不存在时退回原 .lnk 路径（此时仍可能有箭头，属少数情况）。
    if path.lower().endswith(".lnk"):
        target = lnk_target(path)
        if target and os.path.exists(target):
            path = target
    is_virtual = path.startswith("::{") or path.lower().startswith("shell:")
    key = path.upper() if is_virtual else os.path.normcase(os.path.abspath(path))
    cache = _ICON_CACHE_POPUP if small else _ICON_CACHE
    which = SHIL_EXTRALARGE if small else SHIL_JUMBO
    if key in cache:
        return cache[key]
    hicon = None
    try:
        # 先取系统图标索引，再从对应的 IImageList 取 HICON：
        # 磁贴用 Jumbo 256x256，弹层用 ExtraLarge 48x48，都按目标尺寸缩小绘制。
        fi = SHFILEINFOW()
        if os.path.exists(path):
            shell32.SHGetFileInfoW(path, 0, ctypes.byref(fi),
                                   ctypes.sizeof(fi), SHGFI_SYSICONINDEX)
            hicon = _hd_icon_from_index(fi.iIcon, which)
        elif path.startswith("::{") or path.lower().startswith("shell:"):
            # Shell 虚拟项（此电脑/回收站等）：解析成 PIDL 后取真实系统图标。
            # 这是纯 API 调用，在窗口线程正常执行，不涉及 COM 拖放回调。
            pidl = ctypes.c_void_p()
            attr = wintypes.DWORD()
            if hasattr(shell32, "SHParseDisplayName"):
                hr = shell32.SHParseDisplayName(path, None, ctypes.byref(pidl),
                                                0, ctypes.byref(attr))
                if hr == 0 and pidl.value:
                    fi = SHFILEINFOW()
                    flags = SHGFI_SYSICONINDEX | SHGFI_PIDL
                    shell32.SHGetFileInfoW(ctypes.cast(pidl, wintypes.LPCWSTR), 0,
                                           ctypes.byref(fi), ctypes.sizeof(fi), flags)
                    hicon = _hd_icon_from_index(fi.iIcon, which)
                    ole32.CoTaskMemFree(pidl)
        # 图标列表路径失败时回退到旧的 32x32 取法，保证不丢图标
        if not hicon:
            fi2 = SHFILEINFOW()
            if os.path.exists(path):
                shell32.SHGetFileInfoW(path, 0, ctypes.byref(fi2),
                                       ctypes.sizeof(fi2), SHGFI_ICON | SHGFI_LARGEICON)
                hicon = fi2.hIcon
    except Exception:
        hicon = None
    if small and len(cache) >= _POPUP_ICON_MAX:
        try:
            old_h = cache.pop(next(iter(cache)))
            if old_h:
                u.DestroyIcon(wintypes.HICON(old_h))
        except Exception:
            pass
    cache[key] = hicon
    return hicon


# ---- 自定义图片图标（GDI+）：img:<路径> ----
# GDI+ 能正确按 alpha 混合透明 PNG，纯 GDI 做不到，所以走 gdiplus.dll。
gdiplus = ctypes.windll.gdiplus


class _GpStartupInput(ctypes.Structure):
    _fields_ = [("GdiplusVersion", wintypes.UINT),
                ("DebugEventCallback", ctypes.c_void_p),
                ("SuppressBackgroundThread", wintypes.BOOL),
                ("SuppressExternalCodecs", wintypes.BOOL)]


_GP_TOKEN = None
_PIC_CACHE = {}   # 规范路径 -> (GpImage*, mtime_ns)；None 值表示加载失败，不再重试


def _init_gdiplus():
    global _GP_TOKEN
    if _GP_TOKEN is not None:
        return True
    try:
        inp = _GpStartupInput()
        inp.GdiplusVersion = 1
        tok = ctypes.c_size_t()
        if gdiplus.GdiplusStartup(ctypes.byref(tok), ctypes.byref(inp), None) == 0:
            _GP_TOKEN = tok.value
            gdiplus.GdipLoadImageFromFile.argtypes = [ctypes.c_wchar_p, ctypes.POINTER(ctypes.c_void_p)]
            gdiplus.GdipLoadImageFromFile.restype = ctypes.c_int
            gdiplus.GdipGetImageWidth.argtypes = [ctypes.c_void_p, ctypes.POINTER(wintypes.UINT)]
            gdiplus.GdipGetImageHeight.argtypes = [ctypes.c_void_p, ctypes.POINTER(wintypes.UINT)]
            gdiplus.GdipCreateFromHDC.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_void_p)]
            gdiplus.GdipCreateFromHDC.restype = ctypes.c_int
            gdiplus.GdipDrawImageRectI.argtypes = [ctypes.c_void_p, ctypes.c_void_p,
                                                   ctypes.c_int, ctypes.c_int,
                                                   ctypes.c_int, ctypes.c_int]
            gdiplus.GdipDrawImageRectI.restype = ctypes.c_int
            gdiplus.GdipDeleteGraphics.argtypes = [ctypes.c_void_p]
            gdiplus.GdipDisposeImage.argtypes = [ctypes.c_void_p]
            # 内存流加载：避免 GdipLoadImageFromFile 持有文件句柄锁住本地图片
            # （被锁的文件无法在资源管理器里重命名/删除）。
            gdiplus.GdipLoadImageFromStream.argtypes = [ctypes.c_void_p,
                                                        ctypes.POINTER(ctypes.c_void_p)]
            gdiplus.GdipLoadImageFromStream.restype = ctypes.c_int
            ole32.CreateStreamOnHGlobal.argtypes = [ctypes.c_void_p, wintypes.BOOL,
                                                    ctypes.POINTER(ctypes.c_void_p)]
            ole32.CreateStreamOnHGlobal.restype = ctypes.c_long  # HRESULT
            k.GlobalAlloc.argtypes = [wintypes.UINT, ctypes.c_size_t]
            k.GlobalAlloc.restype = ctypes.c_void_p
            k.GlobalLock.argtypes = [ctypes.c_void_p]
            k.GlobalLock.restype = ctypes.c_void_p
            k.GlobalUnlock.argtypes = [ctypes.c_void_p]
            k.GlobalUnlock.restype = wintypes.BOOL
            k.GlobalFree.argtypes = [ctypes.c_void_p]
            return True
    except Exception:
        pass
    return False


def clear_popup_icon_cache():
    """弹层关闭时释放弹层专用 48x48 图标，保留主面板 256x256 高清缓存。"""
    for h in list(_ICON_CACHE_POPUP.values()):
        if h:
            try:
                u.DestroyIcon(wintypes.HICON(h))
            except Exception:
                pass
    _ICON_CACHE_POPUP.clear()


def clear_icon_caches():
    """刷新时清掉所有图标/路径缓存，让磁贴图标按磁盘最新状态重新读取。
    场景：增删改文件夹内容、卸载程序、快捷方式目标变化后，右键「刷新」即可看到
    最新图标；此前失败的条目（缓存里是 None）也借这次刷新重新尝试加载。
    释放句柄避免泄漏：Shell 图标用 DestroyIcon，GDI+ 图片用 GdipDisposeImage。"""
    for h in list(_ICON_CACHE.values()):
        if h:
            try:
                u.DestroyIcon(wintypes.HICON(h))
            except Exception:
                pass
    _ICON_CACHE.clear()
    _LNK_CACHE.clear()
    for val, _mt in list(_PIC_CACHE.values()):
        if val:
            try:
                if _init_gdiplus():
                    gdiplus.GdipDisposeImage(ctypes.c_void_p(val))
            except Exception:
                pass
    _PIC_CACHE.clear()
    clear_popup_icon_cache()


def _img_from_file_unlocked(path):
    """把图片文件读进内存、经 IStream 加载为 GpImage*，加载后立即释放流与内存。
    关键：GdipLoadImageFromFile 会在 GpImage 存活期间一直持有文件句柄（Windows 上
    表现为「文件已在 Python 中打开」），导致用户无法重命名/删除本地图标文件。
    改走内存 IStream 后，GDI+ 只持有内存副本、与磁盘文件彻底解耦；即使图片仍被
    缓存显示，原文件也能自由改名/移动/删除。失败返回 None。"""
    hglob = None
    stream = None
    try:
        with open(path, "rb") as f:
            data = f.read()
        if not data:
            return None
        GMEM_MOVEABLE = 0x0002
        hglob = k.GlobalAlloc(GMEM_MOVEABLE, len(data))
        if not hglob:
            return None
        dst = k.GlobalLock(hglob)
        if not dst:
            return None
        try:
            ctypes.memmove(dst, data, len(data))
        finally:
            k.GlobalUnlock(hglob)
        stream = ctypes.c_void_p()
        # fDeleteOnRelease=True：流 Release 时自动释放 hglob，无需手动 GlobalFree
        if ole32.CreateStreamOnHGlobal(ctypes.c_void_p(hglob), True,
                                       ctypes.byref(stream)) != 0 or not stream.value:
            return None
        hglob = None  # 所有权移交流
        img = ctypes.c_void_p()
        hr = gdiplus.GdipLoadImageFromStream(stream, ctypes.byref(img))
        if hr != 0 or not img.value:
            return None
        return img.value
    except Exception:
        return None
    finally:
        if hglob:
            try:
                k.GlobalFree(ctypes.c_void_p(hglob))
            except Exception:
                pass
        if stream and stream.value:
            # IStream::Release 是虚函数表第 3 项（QueryInterface/AddRef/Release）
            try:
                vtbl = ctypes.cast(stream, ctypes.POINTER(ctypes.POINTER(ctypes.c_void_p))).contents
                release = ctypes.WINFUNCTYPE(ctypes.c_ulong, ctypes.c_void_p)(vtbl[2])
                release(stream)
            except Exception:
                pass


def _load_picture(path):
    """加载图片为 GpImage*（缓存，按 mtime 失效）。失败返回 None。
    用内存流加载，不持有文件句柄，被用作图标的本地图片仍可改名/删除。"""
    if not path or not os.path.exists(path):
        return None
    try:
        key = os.path.normcase(os.path.abspath(path))
        mt = os.path.getmtime(path)
    except Exception:
        return None
    hit = _PIC_CACHE.get(key)
    if hit is not None and hit[1] == mt:
        return hit[0]
    if hit is not None and hit[0]:
        try:
            gdiplus.GdipDisposeImage(hit[0])
        except Exception:
            pass
    if not _init_gdiplus():
        _PIC_CACHE[key] = (None, mt)
        return None
    img = _img_from_file_unlocked(path)
    _PIC_CACHE[key] = (img if img else None, mt)
    return img


def _draw_picture(mem, rc, path):
    """把图片按比例缩放居中画进 rc（保持宽高比、透明混合）。成功返回 True。"""
    img = _load_picture(path)
    if not img:
        return False
    gp = ctypes.c_void_p()
    try:
        if gdiplus.GdipCreateFromHDC(mem, ctypes.byref(gp)) != 0 or not gp.value:
            return False
        w, h = wintypes.UINT(), wintypes.UINT()
        gdiplus.GdipGetImageWidth(img, ctypes.byref(w))
        gdiplus.GdipGetImageHeight(img, ctypes.byref(h))
        iw, ih = rc.right - rc.left, rc.bottom - rc.top
        if not w.value or not h.value or iw <= 0 or ih <= 0:
            return False
        scale = min(iw / float(w.value), ih / float(h.value))
        dw, dh = max(1, int(w.value * scale)), max(1, int(h.value * scale))
        x = rc.left + (iw - dw) // 2
        y = rc.top + (ih - dh) // 2
        gdiplus.GdipDrawImageRectI(gp, img, x, y, dw, dh)
        return True
    except Exception:
        return False
    finally:
        if gp.value:
            try:
                gdiplus.GdipDeleteGraphics(gp)
            except Exception:
                pass


def RGB(r, gg, b):
    return (b << 16) | (gg << 8) | r


# colors (COLORREF)
C_BG = RGB(30, 30, 34)
C_EDIT_BG = RGB(52, 52, 58)   # 就地重命名输入框底色（比面板略亮，深色一致）
C_TITLE = RGB(24, 24, 27)
C_TAB = RGB(38, 38, 43)
C_TAB_ON = RGB(62, 90, 140)
C_TILE = RGB(46, 46, 52)
C_TILE_HOVER = RGB(62, 62, 70)
C_TILE_SELECT = RGB(78, 78, 88)   # 磁贴选中实心块固定底色（透明度由 tile_alpha_pct 滑块控制）
C_TEXT = RGB(238, 238, 242)
C_SUB = RGB(150, 150, 160)
C_ICON = RGB(120, 190, 255)
C_DRAG = RGB(120, 190, 255)   # 拖拽中磁贴的高亮边框
C_STOP = RGB(240, 70, 70)     # 越界禁止标记（红圈打叉）
C_CLOSE = RGB(230, 120, 120)

# 右键菜单配色：与面板同源（改面板色常量，菜单自动一致）；但菜单固定不透明，
# 不跟随面板底板透明度，避免面板调淡后菜单文字看不清。
C_MENU_BG = C_BG
C_MENU_HOT = C_TILE_HOVER
C_MENU_TEXT = C_TEXT
C_MENU_DISABLED = C_SUB
C_MENU_SEP = RGB(58, 58, 66)
C_MENU_ACCENT = C_ICON
C_MENU_ARROW = C_SUB

# Segoe MDL2 Assets glyphs
G = {
    "gear": 0xE713, "plus": 0xE948, "close": 0xE711, "pin": 0xE718, "unpin": 0xE77A,
    "folder": 0xE8B7, "desktop": 0xE7C5, "web": 0xE774, "globe": 0xE774,
    "note": 0xE8A5, "file": 0xE8A5, "text": 0xE8A5, "app": 0xE7B4,
    "code": 0xE943, "github": 0xE943, "mail": 0xE715, "envelope": 0xE715,
    "star": 0xE734, "search": 0xE721, "download": 0xE896, "play": 0xE768,
    "music": 0xE8D6, "screenshot": 0xE7C5, "terminal": 0xE7F8, "setting": 0xE713,
}


def glyph(item, icon_hint=""):
    """根据条目的 ph:icon 或名称返回一个 Segoe MDL2 字形字符。"""
    hay = ((icon_hint or "") + " " + (item.get("name") or "") + " " + (item.get("value") or "")).lower()
    order = ["github", "screenshot", "download", "setting", "terminal", "mail", "envelope",
             "music", "play", "star", "search", "code", "folder", "desktop", "globe", "web",
             "note", "file", "text", "app"]
    for key in order:
        if key in hay:
            return chr(G[key])
    kind = item.get("kind", "text")
    return chr(G.get({"app": "app", "folder": "folder", "url": "web", "text": "note",
                      "action": "terminal"}.get(kind, "note")))


# ---- 默认兜底图标：彩色 PNG（icons/），只在没有用户图标/真实图标时使用 ----
# 这 8 个是定稿的彩色实心图标。kind 直接映射；ph: 标记按关键字兜底，与 glyph() 同理。
_DEFAULT_ICON_DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), "icons")
_KIND_DEFAULT_PNG = {
    "app": "app.png", "folder": "folder.png", "url": "url.png",
    "action": "action.png", "script": "script.png", "hotkey": "hotkey.png",
    "shell": "shell.png", "search": "search.png",
}
# ph: 关键字 -> PNG（名称命中时用；顺序与 glyph() 的 order 对齐，越具体越靠前）
_PH_DEFAULT_PNG = [
    ("search", "search.png"), ("folder", "folder.png"), ("globe", "url.png"),
    ("web", "url.png"), ("desktop", "shell.png"), ("screenshot", "shell.png"),
    ("code", "script.png"), ("terminal", "script.png"), ("github", "script.png"),
    ("play", "action.png"), ("note", "app.png"), ("file", "app.png"),
    ("text", "app.png"), ("app-window", "app.png"), ("app", "app.png"),
]


def default_icon_png(item, icon_hint=""):
    """返回默认兜底彩色图标的绝对路径；找不到返回空串。"""
    hay = ((icon_hint or "") + " " + (item.get("name") or "") + " " + (item.get("value") or "")).lower()
    low = (icon_hint or "").lower()
    tag = low[3:].strip() if low.startswith("ph:") else ""
    fn = ""
    # 1) ph: 精确 tag 优先；terminal 太通用（action/script/hotkey 共用），交给 kind 区分。
    if tag and tag != "terminal":
        for key, png in _PH_DEFAULT_PNG:
            if key == tag:
                fn = png
                break
    # 2) kind 映射：运行程序/脚本/快捷键都靠这里区分。
    if not fn:
        fn = _KIND_DEFAULT_PNG.get(item.get("kind", ""), "")
    # 3) 名称关键词兜底。
    if not fn:
        for key, png in _PH_DEFAULT_PNG:
            if key in hay:
                fn = png
                break
    if not fn:
        fn = "app.png"
    path = os.path.join(_DEFAULT_ICON_DIR, fn)
    return path if os.path.exists(path) else ""


# layout —— 纯图标浮层，无标题栏/分类栏
# 200% 缩放下这些是物理像素（进程已设 PER_MONITOR_AWARE_V2）
TITLE_H = 0
TAB_H = 0
TILE = 96             # 历史默认磁贴边长（已弃用）：格子现由「图标间距 iconGap」推导
GAP = 8              # 横向基础间距（参与格子大小推导与动态列数，不随纵向间距改）
VGAP = 24            # 纵向行间距：行与行之间的垂直空隙，独立于 GAP，可调（主屏基准像素）
PAD = 14             # 左右边距：第一排磁贴到面板左右边框的距离（主屏基准像素）
TOP_PAD = 30         # 顶部留白：图标不贴面板上沿，留出一段舒服的距离（不居中）
PEEK = 0           # 贴边收起后完全滑出屏幕，不留黑边；靠鼠标靠近边缘触发滑出
EDGE = 8           # 缩放手柄命中宽度
CORNER = 40        # 面板四角圆润度：圆角椭圆直径（主屏基准像素），越大越圆润


def _alpha255(v):
    """透明度换算：新配置存 0-100 百分比，兼容旧的 0-255 值，统一返回 Win32 用的 0-255。"""
    try:
        x = float(v)
    except (TypeError, ValueError):
        x = 92
    if x > 100:            # 旧格式（0-255）按比例折回百分比
        x = x / 255.0 * 100.0
    return max(0, min(255, int(round(x / 100.0 * 255.0))))


def _rect(l, t, r, b):
    rc = wintypes.RECT()
    rc.left, rc.top, rc.right, rc.bottom = int(l), int(t), int(r), int(b)
    return rc


def _point(x, y):
    p = wintypes.POINT()
    p.x, p.y = int(x), int(y)
    return p


def _monitor_info(hwnd=None, point=None):
    """取显示器信息：优先 hwnd 所在屏，其次指定点所在屏，再次鼠标所在屏；失败退回主屏。
    返回 MONITORINFO（rcMonitor=整屏, rcWork=工作区）。多屏下不再只认主屏。
    """
    mi = MONITORINFO()
    mi.cbSize = ctypes.sizeof(MONITORINFO)
    hmon = None
    try:
        if hwnd and u.IsWindow(hwnd):
            hmon = u.MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST)
        if not hmon and point is not None:
            hmon = u.MonitorFromPoint(_point(point[0], point[1]), MONITOR_DEFAULTTONEAREST)
        if not hmon:
            p = _point(0, 0)
            u.GetCursorPos(ctypes.byref(p))
            hmon = u.MonitorFromPoint(p, MONITOR_DEFAULTTONEAREST)
    except Exception:
        hmon = None
    if hmon and u.GetMonitorInfoW(hmon, ctypes.byref(mi)):
        return mi
    # 兜底：主屏工作区
    u.SystemParametersInfoW(SPI_GETWORKAREA, 0, ctypes.byref(mi.rcWork), 0)
    mi.rcMonitor = mi.rcWork
    return mi


def _work_area(hwnd=None):
    mi = _monitor_info(hwnd)
    rc = mi.rcWork
    return rc.left, rc.top, rc.right, rc.bottom


def screen_size(hwnd=None):
    """当前显示器整屏尺寸（逻辑像素）。未给 hwnd 时按鼠标所在屏。"""
    mi = _monitor_info(hwnd)
    return mi.rcMonitor.right - mi.rcMonitor.left, mi.rcMonitor.bottom - mi.rcMonitor.top


def screen_bottom(hwnd=None):
    """当前显示器底边的绝对 y 坐标（多屏下副屏 y 不一定从 0 起）。"""
    return _monitor_info(hwnd).rcMonitor.bottom


def _primary_dpi():
    """主屏 DPI（所有设置值的基准）。取不到时退回 96。"""
    try:
        sh = ctypes.windll.shcore
        sh.GetDpiForMonitor.argtypes = [wintypes.HMONITOR, ctypes.c_int,
                                        ctypes.POINTER(wintypes.UINT), ctypes.POINTER(wintypes.UINT)]
        h = u.MonitorFromWindow(None, MONITOR_DEFAULTTOPRIMARY)
        x = wintypes.UINT()
        y = wintypes.UINT()
        if sh.GetDpiForMonitor(h, 0, ctypes.byref(x), ctypes.byref(y)) == 0:
            return int(x.value) or 96
    except Exception:
        pass
    return 96


def _monitor_dpi(mi):
    """给定 MONITORINFO，取该显示器的 DPI；取不到退回主屏 DPI。"""
    try:
        sh = ctypes.windll.shcore
        sh.GetDpiForMonitor.argtypes = [wintypes.HMONITOR, ctypes.c_int,
                                        ctypes.POINTER(wintypes.UINT), ctypes.POINTER(wintypes.UINT)]
        h = u.MonitorFromPoint(_point((mi.rcWork.left + mi.rcWork.right) // 2,
                                      (mi.rcWork.top + mi.rcWork.bottom) // 2),
                               MONITOR_DEFAULTTONEAREST)
        x = wintypes.UINT()
        y = wintypes.UINT()
        if sh.GetDpiForMonitor(h, 0, ctypes.byref(x), ctypes.byref(y)) == 0:
            return int(x.value) or _primary_dpi()
    except Exception:
        pass
    return _primary_dpi()


def _window_dpi(hwnd=None):
    """窗口（或鼠标）所在屏的 DPI；取不到退回主屏 DPI。"""
    try:
        if hwnd and u.IsWindow(hwnd):
            return int(u.GetDpiForWindow(hwnd)) or _primary_dpi()
    except Exception:
        pass
    return _monitor_dpi(_monitor_info(hwnd))


def seam_edges(hwnd=None):
    """窗口所在屏上「朝向另一块屏」的边集合（中间侧，不该吸附滑出）。

    多屏布局下，两块屏之间那条边在系统眼里也是「屏幕边缘」，贴上去会滑出到
    另一块屏上或卡在缝里。这里枚举所有显示器，只要某条边的外侧方向上还有别的屏
    （不必紧挨，中间隔多远都算），该边就是中间侧，排除掉不参与贴边。
    """
    seams = set()
    try:
        hmon = (u.MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST)
                if hwnd and u.IsWindow(hwnd) else None)
        if not hmon:
            hmon = u.MonitorFromPoint(_point(0, 0), MONITOR_DEFAULTTONEAREST)
        if not hmon:
            return seams
        mi = MONITORINFO()
        mi.cbSize = ctypes.sizeof(MONITORINFO)
        if not u.GetMonitorInfoW(hmon, ctypes.byref(mi)):
            return seams
        r = mi.rcMonitor
        others = []
        cb_type = ctypes.WINFUNCTYPE(ctypes.c_int, wintypes.HMONITOR, wintypes.HDC,
                                     ctypes.POINTER(wintypes.RECT), ctypes.c_long)
        def _cb(h, dc, rc, data):
            if h != hmon:
                m = MONITORINFO()
                m.cbSize = ctypes.sizeof(MONITORINFO)
                if u.GetMonitorInfoW(h, ctypes.byref(m)):
                    others.append(m.rcMonitor)
            return 1
        u.EnumDisplayMonitors(None, None, cb_type(_cb), 0)
        for o in others:
            # 沿边方向有重叠才算「朝向」这块屏，避免斜角位置误判
            v_overlap = o.top < r.bottom and o.bottom > r.top
            h_overlap = o.left < r.right and o.right > r.left
            if v_overlap:
                if o.right <= r.left:
                    seams.add("left")
                if o.left >= r.right:
                    seams.add("right")
            if h_overlap:
                if o.bottom <= r.top:
                    seams.add("top")
                if o.top >= r.bottom:
                    seams.add("bottom")
    except Exception:
        pass
    return seams


def dock_targets(edge, wl, wt, wr, wb, ww, wh, s_bottom, peek=0, margin=0, along=None):
    """返回 (展开位置, 收起位置)，窗口左上角坐标。
    along = 沿边方向的窗口坐标：top/bottom 是 x，left/right 是 y。
    给定则固定在该坐标（任意位置贴边），否则居中。会 clamp 到工作区内。
    s_bottom = 当前显示器底边的绝对 y（多屏下副屏 y 不从 0 起，不能用屏幕高度）。
    """
    cx = wl + ((wr - wl) - ww) // 2
    cy = wt + ((wb - wt) - wh) // 2
    if along is not None:
        if edge in ("top", "bottom"):
            cx = max(wl, min(int(along), wr - ww))
        else:
            cy = max(wt, min(int(along), wb - wh))
    if edge == "top":
        return (cx, wt + margin), (cx, wt - wh + peek)
    if edge == "bottom":
        return (cx, wb - wh - margin), (cx, s_bottom - peek)
    if edge == "left":
        return (wl + margin, cy), (wl - ww + peek, cy)
    return (wr - ww - margin, cy), (wr - peek, cy)


def nearest_edge(l, t, ww, wh, wl, wt, wr, wb, zone, seams=None):
    """松手时离哪条边最近（且足够近），否则 None。
    seams = 中间侧边集合（朝向另一块屏），这些边排除，不吸附。
    """
    d = {"top": t - wt, "bottom": wb - (t + wh), "left": l - wl, "right": wr - (l + ww)}
    if seams:
        d = {e: v for e, v in d.items() if e not in seams}
    if not d:
        return None
    near = min(d, key=lambda e: d[e])
    return near if d[near] <= zone else None


def in_trigger(edge, mx, my, wl, wt, wr, wb, ex, ey, ww, wh, band):
    """鼠标是否进入该边的滑出触发带（且落在窗口跨度内）。"""
    if edge == "top":
        return wt <= my <= wt + band and ex - 30 <= mx <= ex + ww + 30
    if edge == "bottom":
        return wb - band <= my <= wb and ex - 30 <= mx <= ex + ww + 30
    if edge == "left":
        return wl <= mx <= wl + band and ey - 30 <= my <= ey + wh + 30
    return wr - band <= mx <= wr and ey - 30 <= my <= ey + wh + 30


class Launcher:
    def __init__(self, plugin, hooks):
        self.plugin = plugin
        self.hooks = hooks
        self.log = hooks.get("log", lambda m: None)
        self.hwnd = None
        self.alive = False
        self.data = hooks.get("get_data", lambda: {"categories": [], "current": ""})()
        self.current = self.data.get("current", "")
        self.hover = -1
        # window geometry / state
        self.mode = "free"       # free | docked
        self.edge = None
        self.dock_along = None   # 贴边时沿边方向的窗口坐标（top/bottom=x, left/right=y）；None=居中
        self.shown = True
        self.dragging = False
        self.drag_moved = False
        self.drag_off = (0, 0)
        self.left_at = 0.0
        self.anim = None
        self._wndproc_ref = WNDPROC(self._wndproc)
        # settings
        self.columns = max(2, min(8, int(hooks.get("columns", 4) or 4)))
        # 图标间距/字号：以「主屏 DPI 下的物理像素」为基准值，可由设置覆盖。
        # 滑块直接控制「图标间距」（相邻图标边缘间的空隙），格子边长由间距推导：
        # 间距 = GAP + (格子 - 图标) -> 格子 = 间距 + 图标 - GAP，所见即所得。
        # 先读图标/文字字号，再据此推导格子，并保证图标与名称始终完整不被缩小。
        # 基准值（主屏 DPI 下的像素）；绘制用值 = 基准 × dpi_scale，见 _sync_dpi()。
        self.base_icon_size = max(16, min(96, int(hooks.get("iconSize", 40) or 40)))
        self.base_name_size = max(9, min(32, int(hooks.get("nameSize", 15) or 15)))
        self.base_icon_gap = max(42, min(160, int(hooks.get("iconGap", 44) or 44)))
        self.icon_size = self.base_icon_size
        self.name_size = self.base_name_size
        self.icon_gap = self.base_icon_gap
        # 磁贴选中块透明度 0-100 百分比（越大越不透明），合成时用 _alpha255 换算
        self.tile_alpha_pct = max(0, min(100, int(hooks.get("tileAlpha", 92) or 92)))
        # 面板四角圆润度（主屏基准像素，越大越圆润），右键设置窗步进可调
        self.base_corner = max(4, min(160, int(hooks.get("panelCorner", CORNER) or CORNER)))
        # 跨屏 DPI 自适应：窗口用 PMv2 感知，物理尺寸跨屏不变；若绘制尺寸也固定，
        # 则同一面板在 200% 主屏上看着正常、到 100% 分屏上就会视觉放大一倍。
        # 这里记录「当前屏 DPI / 主屏 DPI」作为绘制缩放系数：主屏=1，分屏=0.5，
        # 所有绘制尺寸乘它，保证两块屏上视觉大小一致（Quicker 的行为）。
        self.base_dpi = _primary_dpi()
        self.dpi_scale = 1.0
        self.tile = self._tile_from_gap()
        self.alpha = _alpha255(hooks.get("alpha", 92))
        # 默认置顶，与 plugin.json alwaysOnTop.default=true 一致
        self.topmost = bool(hooks.get("topmost", True))
        self.dock_on = bool(hooks.get("dock_on", True))
        self.snap_zone = 40
        self.band = 8             # 贴边触发带收窄到屏幕最边缘 8 物理像素：鼠标去点浏览器标签关闭按钮时不会误弹出
        self.hide_margin = 24     # 移出判定缓冲带（物理像素）：鼠标超出面板这么多才算真正移出，方便贴边缩放
        self.delay = 0.0          # 超出像素缓冲带后立即收起，不加时间延迟
        self._hide_at = 0.0       # 上次收起时间
        self._rearm = True        # 收起后必须先离开触发带、再靠近才会弹出（防点击后自己弹回）
        self._pending_hide = False  # 统一待隐藏标记：任何隐藏都等鼠标移出面板后才真正执行
        self._keep_until = 0.0      # 收藏夹弹层返回后的短暂保活截止时间
        self._dbl_guard = None      # (关闭时刻, 屏幕x, 屏幕y)：吞掉弹层返回后的双击第二击
        self._folder_open_guard = None  # (打开时刻, 磁贴屏幕 l,t,r,b)：双击收藏夹进入时忽略第二击
        self._swallow_next_up = 0.0  # >0 表示下一次落到面板的 UP 属于被吞掉的手势（带超时防残留）
        self._menu_back_down = False  # 收藏夹弹层「← 返回」在按下瞬间已关闭
        self._ui_freeze_until = 0.0  # 弹层关闭后的输入冻结截止：吞掉返回手势落到面板的 UP/双击余波
        self._folder_enter_at = 0.0  # 进入收藏夹视图的时刻：吞掉双击进入时第二击的返回
        self._down_docked = False # 按下时是否处于贴边展开态：只有真拖动才脱离
        # 磁贴拖拽排序：按下后先判定意图（超过阈值才算拖动）
        #   磁贴上拖动 -> 调换磁贴顺序；空白处拖动 -> 移动整窗；原地松开 -> 点击
        self._pressed = False
        self._decided = False
        self._tile_drag = False
        self._drag_from = -1
        self._drag_item = None       # 正在拖动的磁贴对象
        self._drag_grab = (0, 0)     # 按下点相对磁贴左上角的偏移
        self._drag_pt = (0, 0)       # 磁贴当前绘制位置（客户区，夹在面板内）
        self._drag_outside = False   # 鼠标是否移出面板
        self._down_x, self._down_y = 0, 0
        self._down_kind, self._down_idx = "blank", -1
        self._menu_busy = False   # 弹原生对话框/表单期间暂停自动收起
        self._settings_open = False  # 设置窗打开期间：面板保持显示，不自动收起
        self._menu_open = False   # 自绘菜单正打开（嵌套消息循环中）
        self._menu_proc_ref = WNDPROC(self._menu_wndproc)
        self._menus = []          # 当前打开的自绘菜单窗口（主菜单在前、子菜单在后）
        self._menu_by_hwnd = {}
        self._menu_done = False
        self._menu_result = 0
        self._menu_pick = None    # 收藏夹弹出列表里点中的条目（菜单选中时暂存）
        self._shell_drop = None   # shell_drop 模块（原生 IDropTarget 桥接）
        self._menu_idx = -1       # 右键命中的磁贴索引，用于「编辑/删除」
        self._menu_is_cat = False # 右键命中的是否是收藏夹磁贴
        # 面板自己点图标改置顶的时间戳：用来阻止 on_settings 用旧值反向覆盖
        self._self_top_at = 0.0
        # fonts created in start()
        self.font_icon = None
        self.font_small = None
        self.font_emoji = None
        self._lock = threading.Lock()

    # ---------- public ----------
    def start(self):
        if self.alive:
            return
        t = threading.Thread(target=self._thread, daemon=True)
        t.start()
        for _ in range(50):
            if self.hwnd:
                break
            time.sleep(0.05)
        self.log("launcher thread started hwnd=%r" % (self.hwnd,))

    def _post(self, msg, wparam=0, lparam=0):
        h = self.hwnd
        if h and u.IsWindow(h):
            u.PostMessageW(h, msg, wparam, lparam)

    def show(self):
        self._post(APP_SHOW)

    def hide(self):
        self._post(APP_HIDE)

    def request_hide(self, immediate=False):
        """统一隐藏入口：默认不立即消失，标记待隐藏，等鼠标真正移出面板矩形后再执行。
        immediate=True 用于右键「关闭」等明确指令：立即执行（贴边态滑回边缘 / 自由态隐藏），
        不受鼠标当前是否还在面板内影响。"""
        if immediate:
            self._pending_hide = False
            self._do_pending_hide()
            return
        self._pending_hide = True

    def _do_pending_hide(self):
        """执行待隐藏：贴边态滑回边缘（继续贴边），自由态隐藏整个窗口。"""
        self._pending_hide = False
        if self.mode == "docked":
            self._slide_out()
        else:
            self.hide()

    def set_settings_open(self, open_):
        """设置窗打开/关闭状态：打开期间面板保持显示、不自动收起（其他收起规则不变）。
        由 main.py 在 open_settings_ui 打开时置 True、设置窗 close 事件里置 False。
        """
        self._settings_open = bool(open_)
        if self._settings_open:
            # 撤销此前挂起的隐藏请求，避免设置窗刚弹出就被上一次的待隐藏收走。
            self._pending_hide = False

    def refresh(self):
        """重排尺寸 + 重绘（仅用户主动「刷新」或列数变化时才用）。"""
        # 清图标/路径缓存：增删改文件、卸载程序后，磁贴图标按磁盘最新状态重取
        clear_icon_caches()
        try:
            self.data = self.hooks["get_data"]()
        except Exception as e:
            self.log("refresh data failed: %r" % (e,))
        self._post(APP_REFRESH)

    def reload(self):
        """只换数据 + 重绘，保留用户手调的窗口尺寸。增删条目走这条。"""
        # 右键「刷新」也走这里：清缓存让文件/程序图标跟着磁盘内容更新
        clear_icon_caches()
        try:
            self.data = self.hooks["get_data"]()
        except Exception as e:
            self.log("reload data failed: %r" % (e,))
        self._post(APP_RELOAD)

    def quit(self):
        self._post(APP_QUIT)

    def _tile_from_gap(self):
        """由图标间距推导格子边长：间距 = GAP + (格子 - 图标) -> 格子 = 间距 + 图标 - GAP。

        下限 1：格子必须容得下图标(icon_size) + 顶部留白 4 + 名称区(name_h) + 底部余量，
        否则图标/文字会被缩小或裁掉——这是「图标字号不变」的硬约束。
        下限 2：不小于 48（历史最小格子）。图标间距滑块因此有一个物理下限，
        到这个下限后继续调小间距不再生效，但图标本身始终完整。
        """
        # 用「基准值」推导格子，再整体乘 scale，保证跨屏视觉比例一致：
        # 图标 + 顶部留白 4 + 图标/文字留白 4 + 名称区 + 底部余量 2；全是主屏基准像素。
        name_h = max(16, self.base_name_size + 11)
        min_tile = self.base_icon_size + 4 + 4 + name_h + 2
        base_tile = max(min_tile, 48, self.base_icon_gap + self.base_icon_size - GAP)
        return int(round(base_tile * self.dpi_scale))

    def _remember_window(self):
        """记录窗口位置/尺寸/贴边状态。
        贴边态记录'展开位置'（已含沿边坐标）而非收起时的屏幕外坐标，重启可还原到原贴边位置。
        """
        if not self.hwnd or not u.IsWindow(self.hwnd):
            return
        rc = wintypes.RECT()
        u.GetWindowRect(self.hwnd, ctypes.byref(rc))
        w, h = rc.right - rc.left, rc.bottom - rc.top
        wl, wt, wr, wb = _work_area(self.hwnd)
        if self.mode == "docked" and self.edge:
            # 用展开位置（含沿边固定坐标）作为记忆坐标
            ex, ey = dock_targets(self.edge, wl, wt, wr, wb, w, h, screen_bottom(self.hwnd),
                                  along=self.dock_along)[0]
            x, y, mode, edge = ex, ey, "docked", self.edge
        else:
            if rc.left < wl or rc.top < wt or rc.right > wr or rc.bottom > wb:
                return
            x, y, mode, edge = rc.left, rc.top, "free", ""
        try:
            self.hooks["save_window"](x, y, w, h, mode, edge)
        except Exception as e:
            self.log("save_window failed: %r" % (e,))

    def set_topmost(self, on):
        self.topmost = bool(on)
        self._post(APP_TOP, 1 if on else 0)

    def toggle_top_from_ui(self):
        """点图标/右键菜单切换置顶：本地立即生效 + 打时间戳，阻止设置回环用旧值覆盖。"""
        v = not self.topmost
        self._self_top_at = time.time()
        self.set_topmost(v)
        self.hooks.get("on_top_changed", lambda x: None)(v)
        return v

    def set_alpha(self, alpha):
        self.alpha = _alpha255(alpha)
        # 主面板用逐像素 alpha（UpdateLayeredWindow），不能再调 LWA_ALPHA，
        # 否则会覆盖逐像素 alpha 让整窗一起变淡。这里只重绘即可。
        if self.hwnd and u.IsWindow(self.hwnd):
            self._invalidate()

    def _sync_dpi(self, dpi=None):
        """按窗口当前所在屏 DPI 更新绘制缩放系数，并换算尺寸/格子。

        主屏（高 DPI）为基准：scale = 当前屏 DPI / 主屏 DPI。
        跨到 100% 分屏时 scale=0.5，所有绘制尺寸减半，视觉大小与主屏一致。
        dpi 参数用于窗口创建前按目标屏预同步；不传则按当前窗口所在屏。
        """
        cur = dpi if dpi is not None else _window_dpi(self.hwnd)
        scale = max(0.25, min(4.0, cur / float(self.base_dpi or 96)))
        self.dpi_scale = scale
        self.icon_size = max(8, int(round(self.base_icon_size * scale)))
        self.name_size = max(7, int(round(self.base_name_size * scale)))
        self.icon_gap = max(16, int(round(self.base_icon_gap * scale)))
        # 边距/间距/手柄宽度同样按 scale 缩放，保证整块面板视觉比例一致
        self.sGap = max(2, int(round(GAP * scale)))
        self.sVGap = max(2, int(round(VGAP * scale)))   # 纵向行间距，随 DPI 缩放，跨屏视觉一致
        self.sPad = max(3, int(round(PAD * scale)))
        self.sTopPad = max(6, int(round(TOP_PAD * scale)))
        self.sEdge = max(3, int(round(EDGE * scale)))
        self.tile = self._tile_from_gap()

    def _rescale_for_dpi(self, new_dpi):
        """按目标 DPI 重新换算绘制尺寸并同比缩放窗口物理尺寸，保持视觉大小一致。

        主屏（高 DPI）为基准：scale = 目标 DPI / 主屏 DPI。窗口物理尺寸随 scale
        同比变化，左上角保持不动——拖动时鼠标抓取偏移不变、跟手不跳。
        供跨屏 WM_DPICHANGED 与「拖动中主动检测」共用，保证两处行为一致。
        返回实际缩放比（新 scale / 旧 scale），供拖动方同步抓取偏移 drag_off。
        """
        old_scale = self.dpi_scale
        self._sync_dpi(new_dpi)       # 目标 DPI -> 新 scale / 绘制尺寸 / 格子
        self._make_fonts()
        self._drop_menu_res()         # 菜单字体按新屏 DPI 重建
        new_scale = self.dpi_scale
        ratio = 1.0
        if old_scale > 0 and abs(new_scale - old_scale) > 1e-6:
            ratio = new_scale / old_scale
            rc = wintypes.RECT()
            u.GetWindowRect(self.hwnd, ctypes.byref(rc))
            cw = max(self._min_size()[0], int(round((rc.right - rc.left) * ratio)))
            ch = max(self._min_size()[1], int(round((rc.bottom - rc.top) * ratio)))
            u.SetWindowPos(self.hwnd, 0, rc.left, rc.top, cw, ch,
                           SWP_NOZORDER | SWP_NOACTIVATE)
        # 高度不再自动贴合：跨屏只按 scale 同比缩放物理尺寸，松手后保持用户拖到的高度
        rc = wintypes.RECT()
        u.GetWindowRect(self.hwnd, ctypes.byref(rc))
        self._apply_region(max(rc.right - rc.left, 10), max(rc.bottom - rc.top, 10))
        self._invalidate()
        return ratio

    def _make_fonts(self):
        """按当前 icon_size/name_size 创建（或重建）字体。窗口线程内调用。"""
        if self.font_icon:
            g.DeleteObject(self.font_icon)
        if self.font_small:
            g.DeleteObject(self.font_small)
        if self.font_emoji:
            g.DeleteObject(self.font_emoji)
        self.font_icon = g.CreateFontW(-self.icon_size, 0, 0, 0, 400, 0, 0, 0, 1, 0, 0, 0, 0,
                                       "Segoe MDL2 Assets")
        self.font_small = g.CreateFontW(-self.name_size, 0, 0, 0, 400, 0, 0, 0, 1, 0, 0, 0, 0,
                                        "Microsoft YaHei UI")
        # 内置常用图标用彩色 emoji 绘制；字号与统一图标方框一致，
        # 保证 emoji 与图片/系统图标/字形视觉大小统一、顶部对齐。
        self.font_emoji = g.CreateFontW(-max(int(round(12 * self.dpi_scale)), int(self.icon_size)), 0, 0, 0, 400,
                                        0, 0, 0, 1, 0, 0, 0, 0, "Segoe UI Emoji")

    def set_style(self, gap=None, icon=None, name=None):
        """设置图标间距/图标字号/名称字号，重建字体并按新布局重排。
        格子边长不直接暴露，由这三者通过 _tile_from_gap() 推导。
        设置值按主屏 DPI 保存，绘制尺寸由 _sync_dpi() 换算。"""
        if gap is not None:
            self.base_icon_gap = max(42, min(160, int(gap or 44)))
        if icon is not None:
            self.base_icon_size = max(16, min(96, int(icon or 40)))
        if name is not None:
            self.base_name_size = max(9, min(32, int(name or 15)))
        self._sync_dpi()
        self._post(APP_STYLE)

    def set_tile_alpha(self, alpha):
        """设置磁贴选中实心块透明度 0-100（越大越不透明），即时重绘。
        只改选中块的不透明度，不动窗口尺寸/其它样式。"""
        self.tile_alpha_pct = max(0, min(100, int(alpha or 0)))
        if self.hwnd and u.IsWindow(self.hwnd):
            self._invalidate()

    def set_corner(self, corner):
        """设置面板四角圆润度（主屏基准像素，越大越圆润），即时重建窗口区域。
        只改圆角裁剪，不动窗口尺寸/其它样式；APP_STYLE 处理里会按 base_corner 重建 region。"""
        self.base_corner = max(4, min(160, int(corner or CORNER)))
        self._post(APP_STYLE)

    def redraw(self):
        self._post(APP_REDRAW)

    def set_dock(self, on):
        self.dock_on = bool(on)
        self._post(APP_DOCK, 1 if on else 0)

    # ---------- Shell 虚拟项拖放（此电脑/回收站等 PIDL） ----------
    def _register_shell_drop(self):
        """注册原生 IDropTarget 接收 Shell 虚拟项；失败静默降级，不影响普通文件拖放。

        shell_drop 用运行时生成的 x64 原生桩实现 IDropTarget（不含任何 Python
        回调），Drop 时把 CFSTR_SHELLIDLIST / CF_HDROP 的 HGLOBAL 复制到本进程，
        再 PostMessage(WM_SHELL_DROP) 给窗口线程解析——规避 Python 3.13 下
        ctypes COM 回调的 _PyThreadState_Attach 致命崩溃。
        """
        try:
            import shell_drop
            shell_drop.set_logger(self.log)
            ok = shell_drop.register(self.hwnd, WM_SHELL_DROP)
            self._shell_drop = shell_drop if ok else None
            self.log("shell drop native registered=%s hwnd=%s" % (ok, self.hwnd))
        except Exception as e:
            self._shell_drop = None
            self.log("shell drop register failed: %r" % (e,))

    # ---------- thread + loop ----------
    def _thread(self):
        # 记录 UI 线程 ID：层叠窗口用 UpdateLayeredWindow 后不再有 WM_PAINT，
        # 重绘必须在 UI 线程内直接提交 ULW；跨线程请求则投递消息，避免跨线程碰 GDI。
        self._ui_tid = threading.get_ident()
        # 多屏 DPI：本窗口必须在 Per-Monitor V2 感知下创建，否则跨到不同缩放的屏时
        # 系统会把整窗做位图放大（整体等比放大、发虚）。本插件跑在宿主进程里，
        # 进程级 SetProcessDpiAwareness 多半已被宿主设过而失败，故优先用线程级。
        _dpi_ok = False
        try:
            if hasattr(u, "SetThreadDpiAwarenessContext"):
                _dpi_ok = bool(u.SetThreadDpiAwarenessContext(
                    DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2))
        except Exception:
            _dpi_ok = False
        if not _dpi_ok:
            try:
                ctypes.windll.shcore.SetProcessDpiAwareness(2)
            except Exception:
                try:
                    u.SetProcessDPIAware()
                except Exception:
                    pass
        # 必须在 PMv2 上下文下取主屏真实 DPI：UNAWARE 下取到的是虚拟化的 96，
        # 会让 scale 算反（主屏本应 1 却变成 2）。所有设置值以真实主屏 DPI 为基准。
        self.base_dpi = _primary_dpi()
        self._make_fonts()
        wc = WNDCLASSW()
        # CS_DBLCLKS：必须加，否则收不到 WM_LBUTTONDBLCLK，收藏夹视图双击返回永远不生效
        wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS
        wc.lpfnWndProc = self._wndproc_ref
        wc.hInstance = k.GetModuleHandleW(None)
        wc.hCursor = u.LoadCursorW(None, ctypes.cast(ctypes.c_void_p(IDC_ARROW), wintypes.LPCWSTR))
        wc.hbrBackground = None
        wc.lpszClassName = "LankeShortcutPanelWin"
        if not u.RegisterClassW(ctypes.byref(wc)):
            err = ctypes.get_last_error()
            if err != 1410:  # ERROR_CLASS_ALREADY_EXISTS
                self.log("RegisterClass failed err=%s" % err)
        # 恢复上次位置/尺寸/贴边状态：先读记录，按其坐标定位到当时那块屏（多屏）
        saved = self.hooks.get("get_window", lambda: None)()
        if saved:
            sx, sy = int(saved["x"]), int(saved["y"])
            mi = _monitor_info(point=(sx, sy))
        else:
            mi = _monitor_info()
        wl, wt, wr, wb = mi.rcWork.left, mi.rcWork.top, mi.rcWork.right, mi.rcWork.bottom
        sh = mi.rcMonitor.bottom
        # 窗口按目标屏 DPI 预同步绘制尺寸（主屏=1，100% 分屏=0.5），
        # 这样 _layout_size 算出的初始窗口在两块屏上视觉大小一致。
        self._sync_dpi(_monitor_dpi(mi))
        self._make_fonts()
        W, H = self._layout_size()
        x = wr - W - 20
        y = wt + 20
        if saved:
            mw, mh = self._min_size()
            sw2 = max(mw, min(int(saved["w"]), wr - wl))
            sh2 = max(mh, min(int(saved["h"]), wb - wt))
            smode = saved.get("mode", "free")
            sedge = saved.get("edge")
            if smode == "docked" and sedge in ("top", "bottom", "left", "right"):
                # 贴边态：从保存的展开位置反推沿边坐标，还原为收起隐藏（窗口初始放屏幕外）
                W, H = sw2, sh2
                self.dock_along = sx if sedge in ("top", "bottom") else sy
                hide_pos = dock_targets(sedge, wl, wt, wr, wb, W, H, sh,
                                        along=self.dock_along)[1]
                self.mode, self.edge, self.shown = "docked", sedge, False
                self._rearm = True
                x, y = hide_pos
            elif wl <= sx <= wr - sw2 and wt <= sy <= wb - sh2:
                # 自由态：仅当记录仍落在当前工作区内才恢复（分辨率变化/多屏时避免跑出屏幕）
                W, H, x, y = sw2, sh2, sx, sy
        # 纯 WS_POPUP：绝不能带 WS_THICKFRAME，否则系统会画一圈白色非客户区边框，
        # 且 window rect 比 client rect 大一圈，圆角区域和绘制对不上会露白边。
        # 缩放手柄由 WM_NCHITTEST 返回 HTLEFT/HTRIGHT 等实现，不依赖该样式。
        self.hwnd = u.CreateWindowExW(WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
            "LankeShortcutPanelWin", "捷径面板", WS_POPUP,
            x, y, W, H, None, None, wc.hInstance, None)
        if not self.hwnd:
            self.log("CreateWindowEx failed err=%s" % ctypes.get_last_error())
            return
        # 用真实 hwnd 再校准一次 DPI（创建前是按目标屏预估的），字体随最终 scale 重建。
        # 这里不改窗口尺寸：恢复的物理尺寸已按目标屏 scale 对应好，WM_DPICHANGED 负责跨屏缩放。
        self._sync_dpi()
        self._make_fonts()
        # 主面板用 UpdateLayeredWindow 逐像素 alpha，不能再设 LWA_ALPHA：
        # 两者互斥，设了会覆盖逐像素 alpha，导致整窗一起变淡（背景半透明、内容清晰失效）。
        shell32.DragAcceptFiles(self.hwnd, True)  # 允许把文件/文件夹拖进面板
        self._register_shell_drop()
        self._apply_region(W, H)
        # 尺寸完全由用户拖动控制：加载时直接用恢复值，不自动贴合高度
        if self.topmost:
            u.SetWindowPos(self.hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE)
        u.ShowWindow(self.hwnd, SW_SHOW)
        # 分层窗口必须至少提交一次 UpdateLayeredWindow 才有内容；不依赖 WM_PAINT 触发。
        self._repaint_now()
        u.SetTimer(self.hwnd, TIMER_ID, 45, None)
        self.alive = True
        msg = MSG()
        while u.GetMessageW(ctypes.byref(msg), None, 0, 0) > 0:
            u.TranslateMessage(ctypes.byref(msg))
            u.DispatchMessageW(ctypes.byref(msg))
        self.alive = False
        self.hwnd = None

    def _apply_region(self, W, H):
        # 圆角按当前屏 DPI 缩放，跨屏视觉大小一致（主屏基准 base_corner，右键设置窗可调）
        r = max(4, int(round(self.base_corner * getattr(self, "dpi_scale", 1.0))))
        hrgn = g.CreateRoundRectRgn(0, 0, W + 1, H + 1, r, r)
        if hrgn:
            u.SetWindowRgn(self.hwnd, hrgn, True)

    # ---------- layout ----------
    def _cats(self):
        return self.data.get("categories") or []

    def _cat(self):
        cs = self._cats()
        for c in cs:
            if c.get("id") == self.current:
                return c
        return cs[0] if cs else {"items": []}

    def _is_main(self):
        """当前是否在初始面板（第一个分类）。"""
        cs = self._cats()
        return bool(cs) and self.current == cs[0].get("id")

    def _goto_main(self):
        """返回：只切数据+重绘，不动窗口尺寸。"""
        cs = self._cats()
        if cs:
            self.current = cs[0].get("id", "")
            self.hooks.get("on_tab", lambda c: None)(self.current)
        self.hover = -1
        self._invalidate()

    def _enter_folder(self, cid):
        """整屏进入收藏夹视图：记进入时刻，用于吞掉双击进入的第二击。"""
        self.current = cid
        self._folder_enter_at = time.time()
        self.hooks.get("on_tab", lambda c: None)(self.current)
        self.hover = -1
        self._invalidate()

    def _real_items(self):
        """当前分类里的真实条目（不含收藏夹磁贴）。"""
        return self._cat().get("items") or []

    @staticmethod
    def _key_of(item):
        """磁贴稳定 key：真实条目用 id，收藏夹磁贴用 c:分类id。"""
        if item.get("_cat"):
            return "c:" + str(item["_cat"])
        if item.get("id"):
            return "i:" + str(item["id"])
        return ""

    def _items(self):
        """初始面板：显示主界面条目 + 其他分类（收藏夹文件夹磁贴）。
        收藏夹视图：只显示该收藏夹自己的条目，不显示任何文件夹磁贴、
        也不混入初始面板的磁贴（空收藏夹即空白）。
        顺序由 data['orders'][分类id] 的 key 列表决定（拖拽排序后保存）。"""
        out = list(self._real_items())
        cur = self._cat().get("id")
        if self._is_main():
            for c in self._cats():
                if c.get("id") == cur:
                    continue
                out.append({"_cat": c.get("id", ""), "name": c.get("name") or "收藏夹",
                            "kind": "folder", "icon": c.get("icon") or "ph:folder"})
        order = (self.data.get("orders") or {}).get(cur)
        if order:
            by_key = {}
            for it in out:
                k = self._key_of(it)
                if k:
                    by_key[k] = it
            ordered = [by_key[k] for k in order if k in by_key]
            seen = set(k for k in order if k in by_key)
            ordered += [it for it in out if self._key_of(it) not in seen]
            out = ordered
        return out

    def _reorder_live(self, from_disp, to_disp):
        """拖拽中实时移动：把 from 位置的磁贴挪到 to 位置（真实条目/收藏夹均可）。"""
        items = self._items()
        if not (0 <= from_disp < len(items) and 0 <= to_disp < len(items)):
            return False
        if from_disp == to_disp:
            return False
        keys = [self._key_of(it) for it in items]
        if not all(keys):
            return False
        keys.insert(to_disp, keys.pop(from_disp))
        cur = self._cat().get("id")
        self.data.setdefault("orders", {})[cur] = keys
        return True

    def _commit_order(self):
        """把当前显示顺序写回 data，交给回调落盘。"""
        cur = self._cat().get("id")
        keys = [self._key_of(it) for it in self._items()]
        self.data.setdefault("orders", {})[cur] = keys
        self.hooks.get("on_reorder", lambda c, o: None)(cur, keys)

    def _min_size(self):
        """窗口最小尺寸：至少完整放下一个图标格子 + 四周边距。

        这样无论怎么拖，都不会缩成一条细缝把图标裁成小条；
        宽/高下限都按当前格子边长 self.tile 动态算，随设置变化自动跟随。
        """
        min_w = self.sPad * 2 + self.tile
        min_h = self.sTopPad + self.sPad + self.tile   # 顶部留白 + 一个格子 + 底部留白
        return min_w, min_h

    def _layout_size(self):
        n = len(self._items())
        cols = self.columns
        t = self.tile
        rows = max(1, int(math.ceil(n / float(cols))))
        W = self.sPad * 2 + cols * t + (cols - 1) * self.sGap
        W = max(W, int(round(240 * self.dpi_scale)))
        H = self.sPad * 2 + rows * (t + self.sVGap) - self.sVGap
        return W, H

    def _cols(self):
        """按当前客户区宽度动态算列数：缩放窗口时磁贴自动重排铺满每一行。"""
        w = self._client_w()
        t = self.tile
        fit = (w - self.sPad * 2 + self.sGap) // (t + self.sGap)
        return max(1, fit)

    def _tile_rect(self, i):
        cols = self._cols()
        t = self.tile
        row, col = divmod(i, cols)
        # 横向间距均摊：把窗口里富余的宽度平分到各列之间，让最右图标右缘
        # 正好贴到 w-PAD，与左边距 PAD 对称（整行铺满）。图标大小不变。
        # 注意这里直接算最终列间距，不在 GAP 上叠加，否则会超出面板、间距过大。
        avail = self._client_w() - self.sPad * 2
        gap = self.sGap
        if cols > 1 and avail > cols * t:
            gap = (avail - cols * t) / float(cols - 1)
        x = self.sPad + col * (t + gap)
        # 纵向固定间距：行与行之间用独立的 VGAP（默认 24px，比横向 GAP 宽松，不成挤），
        # 缩放后为 sVGap，跨屏视觉一致。间距固定不随窗口高度变化，高度完全由用户手动拖动。
        y = self.sTopPad + row * (t + self.sVGap)
        return _rect(int(round(x)), int(round(y)),
                     int(round(x)) + t, int(round(y)) + t)

    def _client_w(self):
        rc = wintypes.RECT()
        if self.hwnd:
            u.GetClientRect(self.hwnd, ctypes.byref(rc))
            return rc.right
        return self._layout_size()[0]

    def _client_h(self):
        rc = wintypes.RECT()
        if self.hwnd:
            u.GetClientRect(self.hwnd, ctypes.byref(rc))
            return rc.bottom
        return self._layout_size()[1]

    def _hit(self, x, y):
        for i in range(len(self._items())):
            rc = self._tile_rect(i)
            if rc.left <= x <= rc.right and rc.top <= y <= rc.bottom:
                return ("tile", i)
        return ("blank", -1)

    # ---------- 就地重命名（磁贴文字上直接编辑） ----------
    def _begin_inline_rename(self, idx, is_cat=False):
        """在磁贴文字位置叠一个原生 Edit，直接改名字；Enter/失焦保存，Esc 取消。"""
        items = self._items()
        if not (0 <= idx < len(items)) or not self.hwnd:
            return
        item = items[idx]
        rc = self._tile_rect(idx)
        name_h = max(16, self.name_size + 11)
        # 与 _paint_tile 里文字绘制矩形完全一致，输入框正好盖住文字
        ex, ey = rc.left + 1, rc.bottom - name_h
        ew, eh = (rc.right - 1) - ex, (rc.bottom - 2) - ey
        name = item.get("name") or ""
        try:
            # 主面板是 WS_EX_LAYERED + UpdateLayeredWindow 分层窗口，不会合成
            # WS_CHILD 子窗口——重命名输入框会成为「看不见但仍存在」的幽灵窗口，
            # 表现为点重命名没反应。改用独立的 WS_POPUP 顶层窗口（分层窗口不参与），
            # 屏幕坐标定位；owner 传 self.hwnd，面板置顶/移动时输入框跟随。
            pt = wintypes.POINT(ex, ey)
            u.ClientToScreen(self.hwnd, ctypes.byref(pt))
            hwnd = u.CreateWindowExW(
                WS_EX_TOOLWINDOW | WS_EX_TOPMOST, "Edit", name,
                WS_POPUP | WS_VISIBLE | WS_BORDER | ES_AUTOHSCROLL | ES_CENTER,
                pt.x, pt.y, ew, eh, self.hwnd, None, None, None)
            if not hwnd:
                raise RuntimeError("create edit failed")
            # 用和磁贴文字相同的字体
            u.SendMessageW(hwnd, WM_SETFONT, self.font_small, 0)
            # 子类化：接管 Enter/Esc/失焦。WNDPROC 必须先 cast 成整数指针，
            # 直接把回调对象传给 c_ssize_t 形参会 TypeError（回调指针靠模块级引用保活）。
            orig = u.SetWindowLongPtrW(hwnd, GWLP_WNDPROC,
                                       ctypes.cast(_INLINE_EDIT_WNDPROC, ctypes.c_void_p).value)
            _INLINE_EDITS[hwnd] = {"launcher": self, "orig": orig, "ref": item,
                                   "is_cat": is_cat, "finishing": False}
            # 顶层输入框要收到按键，必须让它自己持有前台（原来是子窗口时置前父面板即可）
            try:
                u.SetForegroundWindow(hwnd)
            except Exception:
                pass
            u.SetFocus(hwnd)
            u.SendMessageW(hwnd, EM_SETSEL, 0, -1)  # 全选，输入即替换
            self._active_edit = hwnd
            # 编辑期间禁止贴边自动收起：否则输入时鼠标一离开就滑走
            self._pending_hide = False
            self._keep_until = time.time() + 3600
        except Exception as e:
            self.log("inline rename start failed: %r" % (e,))

    def _finish_inline_rename(self, hwnd, commit):
        st = _INLINE_EDITS.pop(hwnd, None)
        if not st:
            return
        st["finishing"] = True
        # 关键：先把 WNDPROC 还原成 Edit 原始过程，再读文本。
        # 否则 WM_GETTEXT 会进 _inline_edit_proc，此时 st 已被 pop 为 None，
        # 回调只能走 DefWindowProcW（不认识 WM_GETTEXT），读到空字符串 → 改名不生效。
        try:
            u.SetWindowLongPtrW(hwnd, GWLP_WNDPROC, st["orig"])
        except Exception:
            pass
        new_name = ""
        if commit:
            try:
                n = u.SendMessageW(hwnd, WM_GETTEXTLENGTH, 0, 0)
                buf = ctypes.create_unicode_buffer(int(n) + 1)
                u.SendMessageW(hwnd, WM_GETTEXT, len(buf),
                               ctypes.cast(buf, ctypes.c_void_p).value)
                new_name = buf.value.strip()
            except Exception as e:
                self.log("inline rename get text failed: %r" % (e,))
        try:
            u.DestroyWindow(hwnd)
        except Exception:
            pass
        if getattr(self, "_active_edit", None) == hwnd:
            self._active_edit = None
        # 恢复正常的自动收起节奏
        self._keep_until = 0.0
        self._invalidate()
        ref, is_cat = st["ref"], st["is_cat"]
        if commit and new_name:
            try:
                self.hooks["rename_apply"](ref, new_name, is_cat)
            except Exception as e:
                self.log("inline rename apply failed: %r" % (e,))
        elif commit:
            # 空名字：还原原名，界面重绘即可
            self._invalidate()

    # ---------- paint ----------
    def _paint_tile(self, mem, item, rc, hot=False, ghost=False):
        """画一个磁贴。ghost=True 只画占位空框（拖动时原位留空）。
        常态不画方块背景：图标和文字直接浮在面板底色上；
        仅鼠标悬停时画一个实心深灰圆角块包住图标与文字，ghost 不画。"""
        if hot and not ghost:
            # 实心圆角块：固定底色 C_TILE_SELECT，把图标和名称整格包住。
            # 选入 NULL_PEN(=8) 让 RoundRect 只填充、不描边（参照图无边框）。
            # 不透明度由 tile_alpha_pct 在合成阶段统一处理（见 _draw）。圆角随 DPI 缩放。
            b = g.CreateSolidBrush(C_TILE_SELECT)
            oldb = g.SelectObject(mem, b)
            oldp = g.SelectObject(mem, g.GetStockObject(8))   # 8 = NULL_PEN
            rad = max(6, int(round(10 * self.dpi_scale)))
            g.RoundRect(mem, rc.left, rc.top, rc.right, rc.bottom, rad, rad)
            g.SelectObject(mem, oldp)
            g.SelectObject(mem, oldb)
            g.DeleteObject(b)
        if ghost:
            return
        # 名称区高度、图标顶部留白按基准值算再乘 scale，跨屏视觉比例一致
        name_h = int(round(max(16, self.base_name_size + 11) * self.dpi_scale))
        icon_top = int(round(4 * self.dpi_scale))
        icon_gap = int(round(4 * self.dpi_scale))   # 图标底部与文字顶部之间留白，避免图标被文字压住
        icon_rc = _rect(rc.left, rc.top + icon_top, rc.right, rc.bottom - name_h - icon_gap)
        iw, ih = icon_rc.right - icon_rc.left, icon_rc.bottom - icon_rc.top
        # 统一图标方框：四类图标（图片/emoji/系统图标/字形）都画进同一个正方形，
        # 位置与大小完全一致 —— 视觉大小统一、顶部边缘对齐，不再因来源不同而参差。
        # 边长以用户设定的 icon_size 为准，并限制在图标区内，避免撑满或溢出。
        side = max(int(round(16 * self.dpi_scale)),
                   min(self.icon_size, min(iw, ih) - int(round(4 * self.dpi_scale))))
        bx = icon_rc.left + (iw - side) // 2
        by = icon_rc.top + (ih - side) // 2
        icon_box = _rect(bx, by, bx + side, by + side)
        drawn = False
        icon = (item.get("icon") or "").strip()
        # 图标优先级：用户显式指定的 img:/ic:/ph: > 拖入文件的真实图标 > 名称自动匹配。
        low = icon.lower()
        if low.startswith("img:"):
            # 自定义图片：GDI+ 按比例缩放居中，透明 PNG 也能正确混合
            drawn = _draw_picture(mem, icon_box, icon[4:].strip())
        elif low.startswith("ic:"):
            # 内置常用图标：彩色 emoji（Segoe UI Emoji）
            # 用较大的 icon_rc 绘制、DT_VCENTER 居中：emoji 字形实际高度超过 side，
            # 若用 40x40 的 icon_box 会被 DrawTextW 裁掉边缘。icon_rc 与 icon_box 中心
            # 重合，居中后视觉大小/顶部仍与其它图标统一，只是不被裁切。
            ch = icon[3:].strip()
            if ch:
                g.SelectObject(mem, self.font_emoji)
                g.DrawTextW(mem, ch, -1, ctypes.byref(icon_rc),
                            DT_CENTER | DT_VCENTER | DT_SINGLELINE)
                drawn = True
        if not drawn:
            # 用户没选 img:/ic: 时一律用真实图标：有 iconPath 就画文件/文件夹原本的系统图标。
            # 注意 ph: 只是自动填充的兜底字形标记，不代表用户选过图标，不能挡住真实图标。
            icon_path = item.get("iconPath") or ""
            if icon_path:
                hicon = _shell_icon(icon_path)
                if hicon:
                    u.DrawIconEx(mem, bx, by, hicon, side, side, 0, None, DI_NORMAL)
                    drawn = True
        if not drawn:
            # 默认兜底：彩色 PNG（icons/）。没有用户图标/真实图标时才走到这里。
            fallback_png = default_icon_png(item, icon)
            if fallback_png:
                drawn = _draw_picture(mem, icon_box, fallback_png)
        if not drawn:
            # PNG 缺失时回退到原来的 MDL2 字形，保证任何情况下都有图标。
            g.SelectObject(mem, self.font_icon)
            g.SetTextColor(mem, C_ICON)
            g.DrawTextW(mem, glyph(item, icon), -1,
                        ctypes.byref(icon_rc),
                        DT_CENTER | DT_VCENTER | DT_SINGLELINE)
        g.SelectObject(mem, self.font_small)
        g.SetTextColor(mem, C_TEXT)
        # 名称默认居中显示，与图标对齐；只有名称宽到格子放不下时才改为左对齐，
        # 从左到右显示、保住开头，避免长名称居中时两头被裁（如 ubantu隧道→bantu隧）。
        name = item.get("name") or "(未命名)"
        text_rc = _rect(rc.left + 2, rc.bottom - name_h, rc.right - 2, rc.bottom - 3)
        sz = wintypes.SIZE()
        g.GetTextExtentPoint32W(mem, name, len(name), ctypes.byref(sz))
        align = DT_LEFT if sz.cx > (text_rc.right - text_rc.left) else DT_CENTER
        g.DrawTextW(mem, name, -1, ctypes.byref(text_rc),
                    align | DT_VCENTER | DT_SINGLELINE)

    def _paint_stop(self, mem, cx, cy, radius=13):
        """越界提示：红圈 + 叉（画在被夹住的磁贴中心，保证在面板内可见）。"""
        pen = g.CreatePen(0, 3, C_STOP)   # PS_SOLID = 0
        oldp = g.SelectObject(mem, pen)
        g.Ellipse(mem, cx - radius, cy - radius, cx + radius, cy + radius)
        d = 6
        g.MoveToEx(mem, cx - d, cy - d, None)
        g.LineTo(mem, cx + d, cy + d)
        g.MoveToEx(mem, cx + d, cy - d, None)
        g.LineTo(mem, cx - d, cy + d)
        g.SelectObject(mem, oldp)
        g.DeleteObject(pen)

    def _ulw_buffer(self, W, H):
        """惰性创建/复用 32bpp DIB（逐像素 alpha 绘制缓冲）。尺寸变化才重建。"""
        cached = getattr(self, "_ulw", None)
        if cached and cached["w"] == W and cached["h"] == H:
            return cached
        if cached:
            g.SelectObject(cached["dc"], cached["old"])
            g.DeleteObject(cached["bm"])
            g.DeleteDC(cached["dc"])
        screen = u.GetDC(0)
        bi = BITMAPINFO()
        bi.bmiHeader.biSize = ctypes.sizeof(BITMAPINFOHEADER)
        bi.bmiHeader.biWidth = W
        bi.bmiHeader.biHeight = H          # 正高度 = 自下而上 DIB
        bi.bmiHeader.biPlanes = 1
        bi.bmiHeader.biBitCount = 32
        bi.bmiHeader.biCompression = 0     # BI_RGB
        bits = ctypes.c_void_p()
        bm = g.CreateDIBSection(screen, ctypes.byref(bi), 0, ctypes.byref(bits), None, 0)
        dc = g.CreateCompatibleDC(screen)
        u.ReleaseDC(0, screen)
        old = g.SelectObject(dc, bm)
        self._ulw = {"w": W, "h": H, "bm": bm, "dc": dc, "old": old, "bits": bits.value}
        return self._ulw

    def _draw(self, hdc, W, H):
        """纯图标浮层：整块就是图标网格，没有标题栏/分类栏。

        逐像素 alpha：先用 GDI 画完整不透明画面，再把「背景色」像素的 alpha
        改成面板透明度、其余（图标/文字/高亮）保持 255 —— 于是只有底板半透明，
        内容始终清晰。最后用 UpdateLayeredWindow 提交。
        """
        buf = self._ulw_buffer(W, H)
        mem = buf["dc"]
        # 分层窗口（ULW）只认逐像素 alpha，SetWindowRgn 不决定可见形状。
        # 先把整块填成哨兵色，再用圆角 clip 画背景/图标，圆角外保持哨兵色，
        # 字节合成阶段把哨兵像素 alpha 清零 —— 这样圆角数值改变才真的看得见。
        sentinel = g.CreateSolidBrush(RGB(255, 0, 255))
        g.FillRect(mem, ctypes.byref(_rect(0, 0, W, H)), sentinel)
        g.DeleteObject(sentinel)
        r = max(4, int(round(getattr(self, "base_corner", 40) *
                             getattr(self, "dpi_scale", 1.0))))
        hrgn = g.CreateRoundRectRgn(0, 0, W + 1, H + 1, r, r)
        old_clip = None
        if hrgn:
            old_clip = g.SelectClipRgn(mem, hrgn)
        br = g.CreateSolidBrush(C_BG)
        g.FillRect(mem, ctypes.byref(_rect(0, 0, W, H)), br)
        g.DeleteObject(br)
        g.SetBkMode(mem, TRANSPARENT)
        items = self._items()
        for i, item in enumerate(items):
            rc = self._tile_rect(i)
            self._paint_tile(mem, item, rc, hot=(i == self.hover),
                             ghost=(self._tile_drag and i == self._drag_from))
        # 拖拽中：被拖磁贴脱离网格、跟手浮动；原位画空框，越界显示禁止标记
        if self._tile_drag and self._drag_item is not None:
            dx, dy = self._drag_pt
            t = self.tile
            rc = _rect(dx, dy, dx + t, dy + t)
            self._paint_tile(mem, self._drag_item, rc)
            pen = g.CreatePen(0, 2, C_STOP if self._drag_outside else C_DRAG)
            oldp = g.SelectObject(mem, pen)
            # 关键：RoundRect 用当前画刷填充。若沿用上面的底板画刷（已被
            # DeleteObject 或仍是 C_BG），会把刚画好的图标/文字整个盖成一块
            # 纯色 —— 拖动时看到白方块就是这么来的。这里选入 HOLLOW_BRUSH
            # (=5) 只描边、不填充，图标和文字才能保留。
            hollow = g.GetStockObject(5)   # 5 = HOLLOW_BRUSH / NULL_BRUSH
            oldb2 = g.SelectObject(mem, hollow)
            g.RoundRect(mem, rc.left, rc.top, rc.right, rc.bottom, 10, 10)
            g.SelectObject(mem, oldb2)
            g.SelectObject(mem, oldp)
            g.DeleteObject(pen)
            if self._drag_outside:
                self._paint_stop(mem, dx + t // 2, dy + t // 2)
        # 逐像素合成 alpha：alpha 通道先全设 255，再把背景色像素改成面板透明度，
        # 把磁贴选中块像素改成「选中色按自身透明度混合到底板色」并同样用面板 alpha。
        # 纯字节操作（切片 + replace），无需第三方库；颜色按 BGRA 字节序匹配。
        total = W * H
        data = bytearray(ctypes.string_at(buf["bits"], total * 4))
        data[3::4] = b"\xff" * total
        # 圆角外的哨兵像素改成全透明；ULW 提交后这些位置露出桌面，圆角真实生效
        data = bytearray(bytes(data).replace(bytes((255, 0, 255, 255)), bytes((0, 0, 0, 0))))
        bg_b, bg_g, bg_r = 34, 30, 30          # C_BG = RGB(30,30,34) 的 B,G,R 分量
        a = int(self.alpha)
        # AC_SRC_ALPHA 要求 RGB 预乘 alpha，否则调低透明度时背景反而偏亮。
        # 内容像素 alpha=255，预乘不变；底板像素按 a 预乘后与目标 alpha 一起写入。
        bg_opaque = bytes((bg_b, bg_g, bg_r, 255))
        bg_alpha = bytes((bg_b * a // 255, bg_g * a // 255, bg_r * a // 255, a))
        data = bytearray(bytes(data).replace(bg_opaque, bg_alpha))
        # 磁贴选中块：C_TILE_SELECT=RGB(78,78,88) -> B,G,R=(88,78,78)。
        # 按 tile_alpha 混合到底板色：调低时融入底板而非露出桌面；再按面板 alpha
        # 预乘，使整格与底板同层、图标文字（颜色不同、alpha=255）保持清晰。
        sel_b, sel_g, sel_r = 88, 78, 78
        ta = int(_alpha255(self.tile_alpha_pct))
        mb = (sel_b * ta + bg_b * (255 - ta)) // 255
        mg = (sel_g * ta + bg_g * (255 - ta)) // 255
        mr = (sel_r * ta + bg_r * (255 - ta)) // 255
        sel_opaque = bytes((sel_b, sel_g, sel_r, 255))
        sel_alpha = bytes((mb * a // 255, mg * a // 255, mr * a // 255, a))
        data = bytearray(bytes(data).replace(sel_opaque, sel_alpha))
        ctypes.memmove(buf["bits"], bytes(data), total * 4)
        if hrgn:
            g.SelectClipRgn(mem, old_clip)
            g.DeleteObject(hrgn)
        # 提交到分层窗口：源按逐像素 alpha 混合。
        screen = u.GetDC(0)
        bf = BLENDFUNCTION(AC_SRC_OVER, 0, 255, AC_SRC_ALPHA)
        pt_src = wintypes.POINT(0, 0)
        size = wintypes.SIZE(W, H)
        u.UpdateLayeredWindow(self.hwnd, screen, None, ctypes.byref(size), mem,
                              ctypes.byref(pt_src), 0, ctypes.byref(bf), ULW_ALPHA)
        u.ReleaseDC(0, screen)

    def _repaint_now(self):
        """在 UI 线程内直接重新绘制并提交 ULW（层叠窗口无 WM_PAINT）。"""
        if not self.hwnd or not u.IsWindow(self.hwnd):
            return
        rc = wintypes.RECT()
        u.GetClientRect(self.hwnd, ctypes.byref(rc))
        self._draw(0, rc.right, rc.bottom)

    def _invalidate(self):
        """请求重绘。ULW 层叠窗口不产生 WM_PAINT，InvalidateRect 不会触发 _draw。
        UI 线程内直接重绘提交；其它线程投递 APP_REDRAW 由 UI 线程处理。"""
        if not self.hwnd or not u.IsWindow(self.hwnd):
            return
        if threading.get_ident() == getattr(self, "_ui_tid", None):
            self._repaint_now()
        else:
            self._post(APP_REDRAW)

    # ---------- dock geometry ----------
    def _slide(self, target, steps=3, interval=0.006):
        if not self.hwnd:
            return
        rc = wintypes.RECT()
        u.GetWindowRect(self.hwnd, ctypes.byref(rc))
        sx, sy = rc.left, rc.top
        dx, dy = target[0] - sx, target[1] - sy
        for i in range(1, steps + 1):
            nx = int(sx + dx * i / steps)
            ny = int(sy + dy * i / steps)
            # 只改位置：不能带 SWP_NOMOVE，否则 nx/ny 被忽略、窗口根本不动
            u.SetWindowPos(self.hwnd, 0, nx, ny, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE)
            time.sleep(interval)

    def _enter_dock(self, edge):
        # 记录松手时沿边方向的坐标：top/bottom 取 x，left/right 取 y，
        # 之后收起/弹出都固定在这个位置，而不是强行居中
        rc = wintypes.RECT()
        u.GetWindowRect(self.hwnd, ctypes.byref(rc))
        self.dock_along = rc.left if edge in ("top", "bottom") else rc.top
        self.mode, self.edge, self.shown = "docked", edge, True
        self.left_at = 0.0
        self.log("dock enter edge=%s along=%s" % (edge, self.dock_along))

    def _leave_dock(self):
        was_hidden = (self.mode == "docked" and not self.shown)
        if self.mode == "docked":
            self.log("dock leave (hidden=%s)" % was_hidden)
        self.mode, self.edge, self.shown = "free", None, True
        self.left_at = 0.0
        # 脱离贴边回自由态：贴边时为了盖住全屏窗口用了临时置顶（_dock_z_top），
        # 现在必须按常驻「置顶」开关恢复层级——没勾就降回普通层，避免菜单没勾却仍浮在最上。
        self._dock_z_restore()
        # 若窗口停在屏幕外（收起态），拉回工作区可见位置
        if was_hidden and self.hwnd:
            wl, wt, wr, wb = _work_area(self.hwnd)
            rc = wintypes.RECT()
            u.GetWindowRect(self.hwnd, ctypes.byref(rc))
            ww, wh = rc.right - rc.left, rc.bottom - rc.top
            nx = min(max(rc.left, wl), wr - ww)
            ny = min(max(rc.top, wt), wb - wh)
            u.SetWindowPos(self.hwnd, 0, nx, ny, 0, 0,
                           SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE)

    def _sync_topmost(self):
        """置顶开关与实际层级对齐：贴边滑出/宿主重排等会让 WS_EX_TOPMOST
        悄悄丢失，而菜单里的「置顶」仍显示勾选。按 self.topmost 自愈，
        不勾时仍保持普通层。"""
        if not self.hwnd:
            return
        has = bool(u.GetWindowLongW(self.hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST)
        if has == bool(self.topmost):
            return
        u.SetWindowPos(self.hwnd,
                       HWND_TOPMOST if self.topmost else HWND_NOTOPMOST, 0, 0, 0, 0,
                       SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE)

    def _dock_z_top(self):
        """贴边滑入时的层级：严格跟随置顶开关。
        勾=TOPMOST（谁都盖不住），不勾=普通层（浏览器等可盖住）。
        这里只做"按开关对齐"，不再无条件置顶，避免勾选与实际层级相反。"""
        if self.hwnd:
            u.SetWindowPos(self.hwnd,
                           HWND_TOPMOST if self.topmost else HWND_NOTOPMOST, 0, 0, 0, 0,
                           SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE)

    def _dock_z_restore(self):
        """收起后恢复层级：用户没开常驻「置顶」就降回普通层，不长期抢占。"""
        if self.hwnd and not self.topmost:
            u.SetWindowPos(self.hwnd, HWND_NOTOPMOST, 0, 0, 0, 0,
                           SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE)

    def _slide_out(self):
        if not self.hwnd:
            return
        wl, wt, wr, wb = _work_area(self.hwnd)
        s_bottom = screen_bottom(self.hwnd)
        rc = wintypes.RECT()
        u.GetWindowRect(self.hwnd, ctypes.byref(rc))
        ww, wh = rc.right - rc.left, rc.bottom - rc.top
        # 完全滑出屏幕，不留黑边；收回稍慢，弹出保持快；固定在该边沿的坐标
        self._slide(dock_targets(self.edge, wl, wt, wr, wb, ww, wh, s_bottom,
                                 peek=PEEK, along=self.dock_along)[1],
                    steps=7, interval=0.016)
        self.shown = False
        self._hide_at = time.time()
        self._rearm = False   # 鼠标此刻多半还在触发带里，先不响应；等它离开再靠近才弹
        self._dock_z_restore()

    def _slide_in(self):
        if not self.hwnd:
            return
        # 滑动前按置顶开关对齐层级：勾=顶层、不勾=普通层（可被浏览器盖住）
        self._dock_z_top()
        wl, wt, wr, wb = _work_area(self.hwnd)
        s_bottom = screen_bottom(self.hwnd)
        rc = wintypes.RECT()
        u.GetWindowRect(self.hwnd, ctypes.byref(rc))
        ww, wh = rc.right - rc.left, rc.bottom - rc.top
        self._slide(dock_targets(self.edge, wl, wt, wr, wb, ww, wh, s_bottom,
                                 along=self.dock_along)[0])
        self.shown = True
        self._pending_hide = False

    def _on_timer(self):
        if self._menu_busy or self.dragging:
            return
        # 设置窗打开期间：面板保持显示，不因鼠标移到设置窗上而自动贴边收起。
        # 只跳过自动收起这一条；右键「关闭」等明确指令仍可正常收起。
        if getattr(self, "_settings_open", False):
            self.left_at = 0.0
            return
        # 就地重命名进行中：整段编辑期间都不自动收起，避免输入框被滑走
        if getattr(self, "_active_edit", None):
            self.left_at = 0.0
            return
        # 鼠标左键按住期间不收起：缩放走系统手柄（不经过 self.dragging），
        # 拖动缩放时鼠标常跑到窗口矩形外，必须整段按住过程都跳过收起
        if u.GetAsyncKeyState(0x01) & 0x8000:  # VK_LBUTTON
            self.left_at = 0.0
            return
        now = time.time()
        p = _point(0, 0)
        u.GetCursorPos(ctypes.byref(p))
        rc = wintypes.RECT()
        u.GetWindowRect(self.hwnd, ctypes.byref(rc))
        # 用向外扩展缓冲带的矩形判断"移出"：鼠标要离开面板 margin 像素才算真正移出，
        # 缩放时鼠标短暂越过边缘不会误触发收起
        m = self.hide_margin
        inside = (rc.left - m) <= p.x <= (rc.right + m) and (rc.top - m) <= p.y <= (rc.bottom + m)

        # 从收藏夹弹层返回后短暂保活：鼠标回到面板内（或超时）前不自动收起
        if getattr(self, "_keep_until", 0.0):
            if inside or now >= self._keep_until:
                self._keep_until = 0.0
            else:
                return

        # 统一隐藏逻辑：任何隐藏请求都不立即消失，必须等鼠标移出面板像素缓冲带才执行
        if self._pending_hide:
            if not inside and not self.anim:
                self._do_pending_hide()
            return

        if self.anim:
            return
        if not self.dock_on or self.mode != "docked":
            return
        wl, wt, wr, wb = _work_area(self.hwnd)
        ww, wh = rc.right - rc.left, rc.bottom - rc.top
        ex, ey = dock_targets(self.edge, wl, wt, wr, wb, ww, wh, screen_bottom(self.hwnd),
                              along=self.dock_along)[0]
        near = in_trigger(self.edge, p.x, p.y, wl, wt, wr, wb, ex, ey, ww, wh, self.band)
        if not self.shown:
            # 收起后必须先离开触发带、再靠近才会弹出：
            # 否则点击磁贴滑回边缘时鼠标还在触发带里，面板会自己又弹出来
            if not near:
                self._rearm = True
            elif self._rearm:
                self._slide_in()
                self.left_at = 0.0
        else:
            if inside:
                self.left_at = 0.0
            elif self.delay <= 0:
                # 无延迟：鼠标一移出立即收起
                self._slide_out()
            else:
                if not self.left_at:
                    self.left_at = now
                elif now - self.left_at >= self.delay:
                    self._slide_out()

    # ---------- dark ownerdraw popup menu ----------
    def _drop_menu_res(self):
        """跨屏 DPI 变化时丢弃菜单字体，下次打开按新屏 DPI 重建。"""
        for attr in ("_menu_font", "_menu_glyph_font", "_menu_emoji_font"):
            f = getattr(self, attr, None)
            if f:
                try:
                    g.DeleteObject(f)
                except Exception:
                    pass
                setattr(self, attr, None)

    def _ensure_menu_res(self):
        if getattr(self, "_menu_font", None):
            return
        # 用面板当前所在屏 DPI（而非恒为主屏的 GetDpiForSystem），分屏上菜单不会偏大
        try:
            dpi = _window_dpi(self.hwnd)
        except Exception:
            dpi = 96
        s = max(0.6, dpi / 96.0)
        self._menu_scale = s
        self._menu_gutter = int(round(28 * s))
        self._menu_pad_r = int(round(15 * s))
        self._menu_arrow = int(round(20 * s))
        self._menu_font = g.CreateFontW(-int(round(12.5 * s)), 0, 0, 0, 400, 0, 0, 0, 1, 0, 0, 5, 0,
                                        "Microsoft YaHei UI")
        # 收藏夹弹出列表里条目若没有真实图标，用 MDL2 字形兜底
        self._menu_glyph_font = g.CreateFontW(-int(round(16 * s)), 0, 0, 0, 400, 0, 0, 0, 1, 0, 0, 0, 0,
                                              "Segoe MDL2 Assets")
        # ic: 内置常用图标用彩色 emoji（字号与图标列一致），与磁贴视图同源
        self._menu_emoji_font = g.CreateFontW(-int(round(16 * s)), 0, 0, 0, 400, 0, 0, 0, 1, 0, 0, 0, 0,
                                              "Segoe UI Emoji")
        hdc = g.CreateCompatibleDC(None)
        old = g.SelectObject(hdc, self._menu_font)
        sz = wintypes.SIZE()
        g.GetTextExtentPoint32W(hdc, "捷径Ag", 5, ctypes.byref(sz))
        g.SelectObject(hdc, old)
        g.DeleteDC(hdc)
        th = int(sz.cy or round(17 * s))
        self._menu_row_h = max(int(round(28 * s)), th + int(round(11 * s)))
        # 带图标列表项（收藏夹/级联目录）专用行高，比普通菜单项更紧凑
        self._menu_row_h_icon = int(round(22 * s))
        self._menu_icon_size = int(round(16 * s))
        self._menu_sep_h = max(3, int(round(9 * s)))
        self._menu_brushes = {
            "bg": g.CreateSolidBrush(C_MENU_BG),
            "hot": g.CreateSolidBrush(C_MENU_HOT),
        }
        self._menu_pen_sep = g.CreatePen(0, 1, C_MENU_SEP)

    def _menu_measure_text(self, text):
        hdc = g.CreateCompatibleDC(None)
        old = g.SelectObject(hdc, self._menu_font)
        sz = wintypes.SIZE()
        g.GetTextExtentPoint32W(hdc, text or "", len(text or ""), ctypes.byref(sz))
        g.SelectObject(hdc, old)
        g.DeleteDC(hdc)
        return int(sz.cx)

    # ---------- 自绘菜单窗口 ----------
    # 不用系统 #32768 弹出菜单：它由系统绘制且不受 SetLayeredWindowAttributes 控制，
    # 底色永远不透明，跟面板的半透明对不上。这里用 WS_POPUP + WS_EX_LAYERED 自建菜单窗，
    # 底色直接复用面板的 C_BG，配色跟面板一致；但整窗 alpha 固定不透明（255），
    # 不跟面板透明度走，保证面板调得很淡时菜单文字依旧清晰可读。
    def _menu_register_class(self):
        if getattr(self, "_menu_class_ok", False):
            return
        wc = WNDCLASSW()
        wc.style = 0x0008  # CS_DBLCLKS：让双击产生 WM_LBUTTONDBLCLK
        wc.lpfnWndProc = self._menu_proc_ref
        wc.hInstance = k.GetModuleHandleW(None)
        wc.hCursor = u.LoadCursorW(None, ctypes.cast(ctypes.c_void_p(IDC_ARROW), wintypes.LPCWSTR))
        self._menu_hcursor = wc.hCursor
        wc.hbrBackground = None
        wc.lpszClassName = "LankeShortcutMenuWin"
        atom = u.RegisterClassW(ctypes.byref(wc))
        self._menu_class_ok = bool(atom) or ctypes.get_last_error() == 1410

    def _menu_layout(self, items):
        s = self._menu_scale
        has_sub = any(it["kind"] == "popup" for it in items)
        has_icon = any(it.get("icon_item") for it in items)
        # 带图标的列表（收藏夹弹出）给左侧留「图标 + 间距」的宽度
        gutter = int(round(40 * s)) if has_icon else self._menu_gutter
        widths = []
        for it in items:
            if it["kind"] == "sep":
                continue
            widths.append(self._menu_measure_text(it.get("label", "")))
        maxw = max(widths or [0])
        w = gutter + maxw + self._menu_pad_r + (self._menu_arrow if has_sub else 0)
        w = max(w, int(round(108 * s)))
        vpad = int(round(4 * s))
        rects = []
        y = vpad
        for it in items:
            if it["kind"] == "sep":
                hh = self._menu_sep_h
            elif it.get("icon_item"):
                # 图标列表项行高单独压紧，比普通菜单项更紧凑
                hh = self._menu_row_h_icon
            else:
                hh = self._menu_row_h
            rects.append((0, y, w, y + hh))
            y += hh
        return w, y + vpad, rects, vpad, gutter

    def _open_menu_window(self, items, x, y, parent=None, parent_item=-1):
        w, h, rects, _vp, gutter = self._menu_layout(items)
        # 菜单弹在鼠标所在屏（多屏下坐标可能为负或很大），夹到该屏工作区内
        mi = _monitor_info(point=(x, y))
        ml, mt, mr, mb = mi.rcWork.left, mi.rcWork.top, mi.rcWork.right, mi.rcWork.bottom
        if parent is None:
            x = max(ml + 2, min(x, mr - w - 2))
            y = max(mt + 2, min(y, mb - h - 2))
        else:
            if x + w > mr - 2:
                x = max(ml + 2, parent["x"] - w)
            if y + h > mb - 2:
                y = max(mt + 2, mb - h - 2)
            y = max(mt + 2, y)
        hwnd = u.CreateWindowExW(
            WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_TOPMOST,
            "LankeShortcutMenuWin", "", WS_POPUP, x, y, w, h,
            self.hwnd, None, k.GetModuleHandleW(None), None)
        if not hwnd:
            self.log("menu CreateWindowEx failed err=%s" % ctypes.get_last_error())
            return None
        r = max(4, int(round(8 * self._menu_scale)))
        hrgn = g.CreateRoundRectRgn(0, 0, w + 1, h + 1, r, r)
        if hrgn:
            u.SetWindowRgn(hwnd, hrgn, True)
        # 菜单始终不透明：不跟随面板底板透明度，否则面板调淡后菜单文字看不清。
        u.SetLayeredWindowAttributes(hwnd, 0, 255, LWA_ALPHA)
        m = {"hwnd": hwnd, "items": items, "rects": rects, "w": w, "h": h,
             "x": x, "y": y, "hot": -1, "parent": parent, "open_item": parent_item,
             "gutter": gutter}
        self._menus.append(m)
        self._menu_by_hwnd[hwnd] = m
        u.ShowWindow(hwnd, SW_SHOW)
        u.UpdateWindow(hwnd)
        u.SetCapture(hwnd)
        try:
            u.SetForegroundWindow(hwnd)
        except Exception:
            pass
        u.SetFocus(hwnd)
        u.SetTimer(hwnd, 9, 20, None)
        return m

    def _dir_children(self, path):
        """读磁盘目录生成级联菜单项：子文件夹=popup（继续可展开），文件=item（点击用关联程序打开）。
        文件夹排在前面，各自按名称排序；图标用系统真实图标。展开时才加载，避免一次性递归整棵树。"""
        rows = []
        try:
            with os.scandir(path) as it:
                entries = list(it)
        except Exception:
            return rows
        dirs, files = [], []
        for e in entries:
            try:
                (dirs if e.is_dir() else files).append(e)
            except Exception:
                pass
        dirs.sort(key=lambda e: e.name.lower())
        files.sort(key=lambda e: e.name.lower())
        entries = dirs + files
        for e in entries[:200]:
            is_dir = e.is_dir()
            rows.append({
                "kind": "popup" if is_dir else "item",
                "label": e.name, "id": 0, "checked": False, "enabled": True,
                "icon_item": {"iconPath": e.path, "icon": "ph:folder" if is_dir else "ph:file"},
                "run": (None if is_dir else {"kind": "shell", "value": e.path, "name": e.name}),
                "dir_path": (e.path if is_dir else None), "_dir_loaded": False,
                "children": [],
            })
        if not rows:
            rows.append({"kind": "item", "label": "（空文件夹）", "id": 0,
                         "checked": False, "enabled": False})
        return rows

    def _menu_open_sub(self, parent, idx):
        it = parent["items"][idx]
        if it["kind"] != "popup":
            return None
        # 文件夹 popup：展开时懒加载目录内容（子项里的文件夹继续可展开）
        if it.get("dir_path") and not it.get("_dir_loaded"):
            it["children"] = self._dir_children(it["dir_path"])
            it["_dir_loaded"] = True
        if not it.get("children"):
            return None
        vpad = int(round(4 * self._menu_scale))
        rc = parent["rects"][idx]
        return self._open_menu_window(
            it["children"], parent["x"] + parent["w"] - 1,
            parent["y"] + rc[1] - vpad, parent=parent, parent_item=idx)

    def _menu_close_after(self, keep):
        if keep not in self._menus:
            return
        i = self._menus.index(keep)
        for m in self._menus[i + 1:]:
            h = m["hwnd"]
            u.KillTimer(h, 9)
            self._menu_by_hwnd.pop(h, None)
            if u.IsWindow(h):
                u.DestroyWindow(h)
        self._menus = self._menus[:i + 1]
        leaf = keep["hwnd"]
        if u.IsWindow(leaf):
            u.SetCapture(leaf)
            u.SetFocus(leaf)

    def _menu_close_all(self):
        try:
            u.ReleaseCapture()
        except Exception:
            pass
        for m in list(self._menus):
            h = m["hwnd"]
            try:
                u.KillTimer(h, 9)
            except Exception:
                pass
            if u.IsWindow(h):
                try:
                    u.DestroyWindow(h)
                except Exception:
                    pass
        self._menus = []
        self._menu_by_hwnd = {}
        clear_popup_icon_cache()

    def _freeze_ui(self):
        """弹层关闭瞬间冻结面板输入：返回手势后续的 UP / 双击第二击落到面板时
        被整段吞掉，避免用旧的按下状态把收藏夹磁贴又点开一次。"""
        self._ui_freeze_until = time.time() + 0.45

    def _menu_finish(self, cmd):
        if self._menu_done:
            return
        self._menu_result = int(cmd or 0)
        self._menu_done = True

    def _menu_cursor(self):
        p = wintypes.POINT()
        u.GetCursorPos(ctypes.byref(p))
        return p.x, p.y

    def _menu_poll_outside(self):
        """全局鼠标兜底：弹层打开时靠 SetCapture 把鼠标捕获到菜单窗口，这样点弹层外
        也能收到 WM_LBUTTONUP / WM_RBUTTONDOWN，由 _menu_click / 窗口过程判断鼠标不在
        菜单内而关闭。但截图工具启动时会抢走/释放鼠标捕获，之后点弹层外的按键消息
        不再送到菜单窗口，弹层就关不掉。这里用 GetAsyncKeyState 直接读左键 + 右键
        （不依赖窗口消息），当捕获已不在菜单窗口手里、且刚按下键的位置不在任何一级
        弹层内时，补一次关闭。捕获正常时跳过，交给正常窗口消息流程，避免重复处理。"""
        if not self._menus:
            return
        # 左键 VK_LBUTTON / 右键 VK_RBUTTON 都要检测按下沿，避免按住不放反复触发
        edge = False
        for vk, attr in ((0x01, "_menu_lbtn_prev"), (0x02, "_menu_rbtn_prev")):
            down = bool(u.GetAsyncKeyState(vk) & 0x8000)
            prev = getattr(self, attr, down)
            setattr(self, attr, down)
            if down and not prev:
                edge = True
        if not edge:
            return
        # 捕获仍在某个菜单窗口手里：外部点击会正常送达窗口消息，无需兜底
        cap = u.GetCapture()
        if any(cap == m["hwnd"] for m in self._menus):
            return
        sx, sy = self._menu_cursor()
        if self._menu_at(sx, sy) is None:
            self._menu_finish(0)

    def _dbl_secs(self):
        """系统双击时间阈值（秒），额外放宽一点抵消弹层消息派发延迟。"""
        try:
            ms = int(u.GetDoubleClickTime() or 500)
        except Exception:
            ms = 500
        return min(max(ms, 200), 900) / 1000.0 + 0.15

    def _dbl_hit(self, guard, sx, sy, tol=10):
        """guard 与当前点/时间是否构成双击：同位置且间隔在双击时间内。"""
        return bool(guard and time.time() - guard[0] <= self._dbl_secs()
                    and abs(sx - guard[1]) <= tol and abs(sy - guard[2]) <= tol)

    def _in_open_tile(self, sx, sy):
        """当前是否落在刚打开收藏夹弹层的那个磁贴（屏幕矩形，略放宽）内：
        双击进入时第二击仍点在收藏夹磁贴上，应保持弹层而不当作点外部关闭。
        弹层内的返回项在磁贴下方，不在该矩形内，因此不会误吞对弹层的操作。"""
        g = self._folder_open_guard
        if not g:
            return False
        t, l, tp, r, b = g
        return (time.time() - t <= self._dbl_secs()
                and l - 10 <= sx <= r + 10 and tp - 10 <= sy <= b + 10)

    def _menu_at(self, sx, sy):
        for m in reversed(self._menus):
            if m["x"] <= sx < m["x"] + m["w"] and m["y"] <= sy < m["y"] + m["h"]:
                return m
        return None

    def _menu_item_at(self, m, sx, sy):
        lx, ly = sx - m["x"], sy - m["y"]
        for i, rc in enumerate(m["rects"]):
            if rc[0] <= lx < rc[2] and rc[1] <= ly < rc[3]:
                return i
        return -1

    def _menu_hover(self):
        sx, sy = self._menu_cursor()
        target = self._menu_at(sx, sy)
        if target is None:
            for m in self._menus:
                if m["hot"] != -1:
                    m["hot"] = -1
                    u.InvalidateRect(m["hwnd"], None, True)
            return
        idx = self._menu_item_at(target, sx, sy)
        it = target["items"][idx] if 0 <= idx < len(target["items"]) else None
        if it is not None and (it["kind"] == "sep" or not it.get("enabled", True)):
            idx = -1
        # 当前停在子菜单父项上时保留已经展开的子菜单，避免鼠标一晃就重开闪烁
        keep_child = None
        if it is not None and idx >= 0 and it["kind"] == "popup":
            for c in self._menus:
                if c.get("parent") is target and c.get("open_item") == idx:
                    keep_child = c
                    break
        if keep_child is None and self._menus and target is not self._menus[-1]:
            self._menu_close_after(target)
        # 高亮：当前菜单项 + 子菜单路径上的父项
        path = {}
        cur = target
        while cur is not None:
            par = cur.get("parent")
            if par is not None:
                path[par["hwnd"]] = cur.get("open_item")
            cur = par
        for m in self._menus:
            if m is target:
                want = idx
            elif m["hwnd"] in path:
                want = path[m["hwnd"]]
            else:
                want = -1
            if m["hot"] != want:
                m["hot"] = want
                u.InvalidateRect(m["hwnd"], None, True)
        if (keep_child is None and it is not None and idx >= 0
                and it["kind"] == "popup" and it.get("enabled", True)):
            self._menu_open_sub(target, idx)

    def _menu_click(self):
        sx, sy = self._menu_cursor()
        target = self._menu_at(sx, sy)
        if target is None:
            # 双击收藏夹磁贴进入弹层时，第二击仍落在该磁贴上：保持弹层打开，不当作关闭
            if self._in_open_tile(sx, sy):
                self._folder_open_guard = None
                return
            self._menu_finish(0)
            return
        idx = self._menu_item_at(target, sx, sy)
        if not (0 <= idx < len(target["items"])):
            if self._in_open_tile(sx, sy):
                self._folder_open_guard = None
                return
            self._menu_finish(0)
            return
        it = target["items"][idx]
        if it["kind"] == "sep" or not it.get("enabled", True):
            # 收藏夹弹层里点到分隔线/空提示也算返回，避免点了没反应
            if target.get("folder"):
                self._freeze_ui()
                self._menu_finish(0)
            return
        if it["kind"] == "popup":
            self._menu_hover()
            return
        if it.get("run") is not None:
            self._menu_pick = it["run"]
        self._menu_finish(it["id"])

    def _menu_key(self, vk):
        if vk == VK_ESCAPE:
            self._menu_finish(0)
            return
        if not self._menus:
            return
        leaf = self._menus[-1]
        items = leaf["items"]
        if vk in (VK_UP, VK_DOWN):
            n = len(items)
            if not n:
                return
            step = 1 if vk == VK_DOWN else -1
            i = leaf["hot"]
            for _ in range(n):
                i = (i + step) % n
                it = items[i]
                if it["kind"] != "sep" and it.get("enabled", True):
                    break
            self._menu_close_after(leaf)
            for m in self._menus:
                want = i if m is leaf else -1
                if m["hot"] != want:
                    m["hot"] = want
                    u.InvalidateRect(m["hwnd"], None, True)
            return
        if vk == VK_RIGHT:
            if 0 <= leaf["hot"] < len(items):
                it = items[leaf["hot"]]
                if it["kind"] == "popup":
                    if not any(c.get("parent") is leaf and c.get("open_item") == leaf["hot"]
                               for c in self._menus):
                        self._menu_open_sub(leaf, leaf["hot"])
            return
        if vk == VK_LEFT:
            if len(self._menus) > 1:
                self._menu_close_after(self._menus[-2])
            return
        if vk == VK_RETURN:
            if 0 <= leaf["hot"] < len(items):
                it = items[leaf["hot"]]
                if it["kind"] == "popup":
                    self._menu_open_sub(leaf, leaf["hot"])
                elif it["kind"] != "sep" and it.get("enabled", True):
                    if it.get("run") is not None:
                        self._menu_pick = it["run"]
                    self._menu_finish(it["id"])
            return

    def _paint_menu(self, m):
        hwnd = m["hwnd"]
        W, H = m["w"], m["h"]
        s = self._menu_scale
        ps = PAINTSTRUCT()
        hdc = u.BeginPaint(hwnd, ctypes.byref(ps))
        mem = g.CreateCompatibleDC(hdc)
        bm = g.CreateCompatibleBitmap(hdc, W, H)
        old = g.SelectObject(mem, bm)
        g.FillRect(mem, ctypes.byref(_rect(0, 0, W, H)), self._menu_brushes["bg"])
        g.SetBkMode(mem, TRANSPARENT)
        oldf = g.SelectObject(mem, self._menu_font)
        gut = m.get("gutter", self._menu_gutter)
        for i, it in enumerate(m["items"]):
            l, t, r, b = m["rects"][i]
            if it["kind"] == "sep":
                oldp = g.SelectObject(mem, self._menu_pen_sep)
                y = (t + b) // 2
                g.MoveToEx(mem, l + int(round(12 * s)), y, None)
                g.LineTo(mem, r - int(round(12 * s)), y)
                g.SelectObject(mem, oldp)
                continue
            if i == m["hot"]:
                g.FillRect(mem, ctypes.byref(_rect(l + int(round(4 * s)), t + 1,
                                                   r - int(round(4 * s)), b - 1)),
                           self._menu_brushes["hot"])
            disabled = not it.get("enabled", True)
            cy = (t + b) // 2
            # 收藏夹弹出列表：左边画条目图标，优先级与磁贴视图一致——
            # img:/ic: 用户选的图 > 真实图标 iconPath > MDL2 字形兜底
            # ph: 只是自动填充的兜底标记，不代表用户选过，不能挡住文件原本的真实图标
            ii = it.get("icon_item")
            if isinstance(ii, dict):
                isz = self._menu_icon_size
                ix = l + (gut - isz) // 2
                iy = cy - isz // 2
                icon_box = _rect(ix, iy, ix + isz, iy + isz)
                drawn = False
                icon = (ii.get("icon") or "").strip()
                low = icon.lower()
                if low.startswith("img:"):
                    # 自定义图片：GDI+ 按比例缩放居中，透明 PNG 也能正确混合
                    drawn = _draw_picture(mem, icon_box, icon[4:].strip())
                elif low.startswith("ic:"):
                    # 内置常用图标：彩色 emoji（Segoe UI Emoji）
                    # 用整行 grc 绘制避免裁切，中心与图标列重合
                    ch = icon[3:].strip()
                    if ch:
                        of = g.SelectObject(mem, self._menu_emoji_font)
                        g.DrawTextW(mem, ch, -1, ctypes.byref(_rect(l, t, l + gut, b)),
                                    DT_CENTER | DT_VCENTER | DT_SINGLELINE)
                        g.SelectObject(mem, of)
                        drawn = True
                if not drawn:
                    # 用户没选 img:/ic: 时一律用真实图标：有 iconPath 就画文件/文件夹原本的系统图标。
                    # ph: 只是自动填充的兜底字形标记，不代表用户选过图标，不能挡住真实图标。
                    hicon = _shell_icon(ii.get("iconPath") or "", small=True) if ii.get("iconPath") else None
                    if hicon:
                        u.DrawIconEx(mem, ix, iy, hicon, isz, isz, 0, None, DI_NORMAL)
                        drawn = True
                if not drawn:
                    # 默认兜底：彩色 PNG（icons/），与磁贴视图同源
                    fallback_png = default_icon_png(ii, icon)
                    if fallback_png:
                        drawn = _draw_picture(mem, icon_box, fallback_png)
                if not drawn:
                    # PNG 缺失时回退 MDL2 字形（ph: 类按关键字、其余按名称匹配）
                    of = g.SelectObject(mem, self._menu_glyph_font)
                    g.SetTextColor(mem, C_ICON if not disabled else C_MENU_DISABLED)
                    g.DrawTextW(mem, glyph(ii, icon), -1,
                                ctypes.byref(_rect(l, t, l + gut, b)),
                                DT_CENTER | DT_VCENTER | DT_SINGLELINE)
                    g.SelectObject(mem, of)
            g.SetTextColor(mem, C_MENU_DISABLED if disabled else C_MENU_TEXT)
            right = r - (self._menu_arrow if it["kind"] == "popup" else int(round(6 * s)))
            trc = _rect(l + gut, t, max(l + gut + 10, right), b)
            g.DrawTextW(mem, it["label"], -1, ctypes.byref(trc),
                        DT_LEFT | DT_VCENTER | DT_SINGLELINE)
            if it.get("checked"):
                pen = g.CreatePen(0, max(1, int(round(2 * s))), C_MENU_ACCENT)
                oldp = g.SelectObject(mem, pen)
                cx = l + gut // 2
                g.MoveToEx(mem, cx - int(round(5 * s)), cy, None)
                g.LineTo(mem, cx - int(round(1 * s)), cy + int(round(4 * s)))
                g.LineTo(mem, cx + int(round(6 * s)), cy - int(round(5 * s)))
                g.SelectObject(mem, oldp)
                g.DeleteObject(pen)
            if it["kind"] == "popup":
                pen = g.CreatePen(0, max(1, int(round(2 * s))), C_MENU_ARROW)
                oldp = g.SelectObject(mem, pen)
                ax = r - int(round(16 * s))
                d = int(round(4 * s))
                g.MoveToEx(mem, ax - d // 2, cy - d, None)
                g.LineTo(mem, ax + d // 2, cy)
                g.LineTo(mem, ax - d // 2, cy + d)
                g.SelectObject(mem, oldp)
                g.DeleteObject(pen)
        g.SelectObject(mem, oldf)
        g.BitBlt(hdc, 0, 0, W, H, mem, 0, 0, SRCCOPY)
        g.SelectObject(mem, old)
        g.DeleteObject(bm)
        g.DeleteDC(mem)
        u.EndPaint(hwnd, ctypes.byref(ps))

    def _menu_wndproc(self, hwnd, msg, wparam, lparam):
        try:
            m = self._menu_by_hwnd.get(hwnd)
            if m is None:
                return u.DefWindowProcW(hwnd, msg, wparam, lparam)
            if msg == WM_PAINT:
                self._paint_menu(m)
                return 0
            if msg == WM_ERASEBKGND:
                return 1
            if msg == WM_SETCURSOR:
                u.SetCursor(self._menu_hcursor)
                return 1
            if msg == WM_MOUSEMOVE:
                self._menu_hover()
                return 0
            if msg == WM_LBUTTONDOWN:
                self._menu_hover()
                # 收藏夹弹层「← 返回」按下即关闭（不等 UP，避免拖动/双击造成点击丢失）
                try:
                    sx, sy = self._menu_cursor()
                    t = self._menu_at(sx, sy)
                    if t is not None:
                        i = self._menu_item_at(t, sx, sy)
                        if 0 <= i < len(t["items"]) and t["items"][i].get("back"):
                            self._menu_back_down = True
                            self._freeze_ui()
                            self._menu_finish(0)
                except Exception:
                    pass
                return 0
            if msg == WM_LBUTTONDBLCLK:
                # 双击文件夹 = 用系统资源管理器打开该文件夹（Windows 的正常行为）。
                # 单击 / 悬停仍然向右展开级联菜单用于浏览；双击则直接打开文件夹窗口。
                # 只有真实磁盘目录（带 dir_path 且存在）才打开；收藏夹分类这类虚拟
                # popup 没有磁盘路径，保持原样（展开子菜单），双击空白/分隔线才返回。
                sx, sy = self._menu_cursor()
                m = self._menu_at(sx, sy)
                if m is not None:
                    idx = self._menu_item_at(m, sx, sy)
                    if 0 <= idx < len(m["items"]):
                        it = m["items"][idx]
                        if it["kind"] == "popup" and it.get("enabled", True):
                            dpath = it.get("dir_path")
                            if dpath:
                                # 磁盘文件夹项：有效目录双击弹系统资源管理器窗口（交给弹层
                                # 收尾统一 launch，与单击文件同链路）；失效路径不动作。
                                if os.path.isdir(dpath):
                                    self._menu_pick = {"kind": "shell", "value": dpath,
                                                       "name": it.get("label") or ""}
                                    self._menu_finish(0)
                                return 0
                            # 无磁盘路径的分类 popup：保持展开（第一击 hover 可能已展开，查重）
                            if not any(c.get("parent") is m and c.get("open_item") == idx
                                       for c in self._menus):
                                self._menu_open_sub(m, idx)
                            return 0
                        if it["kind"] != "sep" and it.get("enabled", True):
                            # 文件等有效项：单击已经执行，双击不关闭弹层即可
                            return 0
                self._freeze_ui()
                self._menu_finish(0)
                return 0
            if msg == WM_LBUTTONUP:
                self._menu_click()
                return 0
            if msg == WM_RBUTTONDOWN:
                self._menu_finish(0)
                return 0
            if msg == WM_KEYDOWN:
                self._menu_key(int(wparam))
                return 0
            if msg == WM_TIMER:
                if int(wparam) == 9 and (u.GetAsyncKeyState(VK_ESCAPE) & 0x8000):
                    self._menu_finish(0)
                return 0
            if msg == WM_DESTROY:
                u.KillTimer(hwnd, 9)
                return 0
            return u.DefWindowProcW(hwnd, msg, wparam, lparam)
        except Exception as e:
            self.log("menu wndproc error msg=%s: %r" % (msg, e))
            return u.DefWindowProcW(hwnd, msg, wparam, lparam)

    def _open_dir_popup(self, item, tile_idx):
        """单击真实磁盘文件夹磁贴：在磁贴下方弹出该文件夹内的文件列表。
        子文件夹 = 可向右继续展开的 popup，文件 = 点一下用关联程序打开；
        条目一律带系统真实图标。样式与收藏夹弹层完全一致（同一套自绘菜单窗口）。"""
        if self._menu_busy:
            return False
        val = str(item.get("value") or "").strip()
        # 只处理真实磁盘目录；shell: / ::{GUID} 虚拟项仍按原样直接打开
        if not val or not os.path.isdir(val) or val.lower().startswith("shell:") or val.startswith("::{"):
            return False
        self._ensure_menu_res()
        self._menu_register_class()
        rows = self._dir_children(val)
        rc = self._tile_rect(tile_idx)
        p = _point(rc.left, rc.bottom + 2)
        u.ClientToScreen(self.hwnd, ctypes.byref(p))
        # 双击进入时第二击仍落在磁贴上：保持弹层，不当作点外部关闭
        tl = _point(rc.left, rc.top)
        br = _point(rc.right, rc.bottom)
        u.ClientToScreen(self.hwnd, ctypes.byref(tl))
        u.ClientToScreen(self.hwnd, ctypes.byref(br))
        self._folder_open_guard = (time.time(), tl.x, tl.y, br.x, br.y)
        self._menu_busy = True
        self._menu_open = True
        self._menus = []
        self._menu_by_hwnd = {}
        self._menu_result = 0
        self._menu_done = False
        self._menu_pick = None
        self._menu_back_down = False
        try:
            fm = self._open_menu_window(rows, p.x, p.y)
            if fm is not None:
                fm["folder"] = True
            if self._menus:
                msg = MSG()
                while not self._menu_done:
                    if u.PeekMessageW(ctypes.byref(msg), None, 0, 0, PM_REMOVE):
                        if msg.message == WM_QUIT:
                            break
                        u.TranslateMessage(ctypes.byref(msg))
                        u.DispatchMessageW(ctypes.byref(msg))
                    else:
                        time.sleep(0.004)
        finally:
            self._menu_close_all()
            self._menu_open = False
            self._menu_busy = False
        picked = self._menu_pick
        self._menu_pick = None
        if picked is not None:
            def run(ip=picked):
                try:
                    self.hooks["launch"](ip)
                except Exception as e:
                    self.log("launch failed: %r" % (e,))
            threading.Thread(target=run, daemon=True).start()
            if self.mode == "docked":
                self.request_hide()
        return True

    def _open_folder_popup(self, cat_id, tile_idx):
        """单击收藏夹磁贴：直接在磁贴下方弹出收藏夹内的条目列表（图标 + 名称），
        点条目即执行；点外部 / ESC 关闭。复用自绘菜单窗口，配色/透明度与面板一致。"""
        if self._menu_busy:
            return False
        cat = None
        for c in self._cats():
            if c.get("id") == cat_id:
                cat = c
                break
        if cat is None:
            return False
        self._ensure_menu_res()
        self._menu_register_class()
        rows = []
        # 不显示「← 返回」项：关闭弹层靠双击 / 点外部 / ESC / 右键即可
        for it in (cat.get("items") or []):
            # 真实磁盘文件夹：做成带右箭头的 popup，悬停向右级联展开目录内容
            val = str(it.get("value") or "").strip()
            if it.get("kind") == "folder" and val and os.path.isdir(val) and not val.lower().startswith("shell:") and not val.startswith("::{"):
                rows.append({"kind": "popup", "label": it.get("name") or "(未命名)",
                             "id": 0, "checked": False, "enabled": True,
                             "icon_item": dict(it, iconPath=val), "dir_path": val,
                             "_dir_loaded": False, "children": []})
            else:
                rows.append({"kind": "item", "label": it.get("name") or "(未命名)",
                             "id": 0, "checked": False, "enabled": True,
                             "icon_item": it, "run": it})
        if not rows:
            rows.append({"kind": "item", "label": "（收藏夹为空）", "id": 0,
                         "checked": False, "enabled": False})
        rc = self._tile_rect(tile_idx)
        p = _point(rc.left, rc.bottom + 2)
        u.ClientToScreen(self.hwnd, ctypes.byref(p))
        # 记录弹层打开时刻 + 收藏夹磁贴屏幕矩形：双击进入的第二击只要还在该磁贴内就不关闭弹层
        tl = _point(rc.left, rc.top)
        br = _point(rc.right, rc.bottom)
        u.ClientToScreen(self.hwnd, ctypes.byref(tl))
        u.ClientToScreen(self.hwnd, ctypes.byref(br))
        self._folder_open_guard = (time.time(), tl.x, tl.y, br.x, br.y)
        self._menu_busy = True
        self._menu_open = True
        self._menus = []
        self._menu_by_hwnd = {}
        self._menu_result = 0
        self._menu_done = False
        self._menu_pick = None
        self._menu_back_down = False
        # 记录打开瞬间的左键状态：点磁贴打开弹层时鼠标可能仍按住，避免下一轮误判为新的按下沿
        self._menu_lbtn_prev = bool(u.GetAsyncKeyState(0x01) & 0x8000)
        self._menu_rbtn_prev = bool(u.GetAsyncKeyState(0x02) & 0x8000)
        try:
            fm = self._open_menu_window(rows, p.x, p.y)
            if fm is not None:
                fm["folder"] = True
            if self._menus:
                msg = MSG()
                while not self._menu_done:
                    # 截图等工具抢走鼠标捕获后点弹层外收不到窗口消息，用全局鼠标兜底
                    self._menu_poll_outside()
                    # 非阻塞轮询：_menu_finish 置位后下一轮立即退出，不再等下一条消息
                    if u.PeekMessageW(ctypes.byref(msg), None, 0, 0, PM_REMOVE):
                        if msg.message == WM_QUIT:
                            break
                        u.TranslateMessage(ctypes.byref(msg))
                        u.DispatchMessageW(ctypes.byref(msg))
                    else:
                        time.sleep(0.004)
        finally:
            self._menu_close_all()
            self._menu_open = False
            self._menu_busy = False
        picked = self._menu_pick
        self._menu_pick = None
        if picked is not None:
            def run(item=picked):
                try:
                    self.hooks["launch"](item)
                except Exception as e:
                    self.log("launch failed: %r" % (e,))
            threading.Thread(target=run, daemon=True).start()
            # 真正执行了条目才隐藏；返回/取消不隐藏。
            # 贴边态执行后贴边收起；自由态不整窗隐藏（避免像"关闭"且唤不回）。
            if self.mode == "docked":
                self.request_hide()
        else:
            # 返回面板：清掉待隐藏标记，并短时间保活，给鼠标移回面板留时间
            self._pending_hide = False
            self._keep_until = time.time() + 1.5
            self._folder_open_guard = None
            self._menu_back_down = False
            # 统一冻结面板输入：吞掉返回手势落到面板的 UP / 双击第二击余波
            self._freeze_ui()
        return True

    def _popup_menu(self, x, y):
        """右键磁贴：编辑/重命名/删除；右键空白处：添加 ▸ / 设置 ▸ / 刷新 / 关闭。
        自绘深色菜单窗口：底色 = C_BG 配色与面板一致，但固定不透明、
        不跟随面板透明度，保证文字清晰；无系统白线外框。"""
        if self._menu_busy:
            return
        self._ensure_menu_res()
        self._menu_register_class()
        self._menu_busy = True
        self._menu_open = True
        self._menus = []
        self._menu_by_hwnd = {}
        self._menu_result = 0
        self._menu_done = False
        self._menu_pick = None
        try:
            kind, idx = self._hit(x, y)
            self._menu_idx = idx if kind == "tile" else -1
            display = self._items() if self._menu_idx >= 0 else []
            hit_tile = display[self._menu_idx] if 0 <= self._menu_idx < len(display) else None
            is_cat = bool(hit_tile and hit_tile.get("_cat"))

            def item(label, mid, checked=False, enabled=True):
                return {"kind": "item", "label": label, "id": mid,
                        "checked": checked, "enabled": enabled}

            def sep():
                return {"kind": "sep", "label": "", "id": 0}

            def sub(label, children):
                return {"kind": "popup", "label": label, "id": 0, "children": children}

            main = []
            if not self._is_main():
                # 在收藏夹视图里：置顶一个「返回」入口
                main.append(item("返回", 1035))
                main.append(sep())
            if is_cat:
                # 在初始面板里右键收藏夹磁贴：编辑、进入、重命名、删除
                main.append(item("编辑", 1036))
                main.append(item("进入", 1032))
                main.append(item("重命名", 1038))
                main.append(item("删除", 1033))
            elif self._menu_idx >= 0:
                main.append(item("编辑", 1030))
                main.append(item("重命名", 1037))
                main.append(item("删除", 1031))

            # 「添加 / 设置 / 刷新 / 关闭」只在右键面板空白区域显示；
            # 右键磁贴时只保留该磁贴自己的操作，避免菜单冗长。
            if self._menu_idx < 0:
                if main and main[-1]["kind"] != "sep":
                    main.append(sep())
                add_children = [
                    item("添加快捷键", 1014), item("运行程序", 1012),
                    item("执行脚本", 1013),
                    item("添加网址搜索", 1019), item("添加收藏夹", 1011),
                ]
                main.append(sub("添加", add_children))
                setting_children = [
                    item("插件设置", 1020), sep(),
                    item("置顶", 1021, checked=self.topmost),
                    item("贴边隐藏", 1022, checked=self.dock_on),
                ]
                main.append(sub("设置", setting_children))
                main.append(sep())
                main.append(item("刷新", 1002))
                main.append(item("关闭", 1003))

            p = _point(x, y)
            u.ClientToScreen(self.hwnd, ctypes.byref(p))
            self._menu_lbtn_prev = bool(u.GetAsyncKeyState(0x01) & 0x8000)
            self._menu_rbtn_prev = bool(u.GetAsyncKeyState(0x02) & 0x8000)
            self._open_menu_window(main, p.x, p.y)
            if self._menus:
                msg = MSG()
                while not self._menu_done:
                    # 右键菜单同样可能因截图丢捕获，左边兜底照常生效
                    self._menu_poll_outside()
                    # 非阻塞轮询：_menu_finish 置位后下一轮立即退出，不再等下一条消息
                    if u.PeekMessageW(ctypes.byref(msg), None, 0, 0, PM_REMOVE):
                        if msg.message == WM_QUIT:
                            break
                        u.TranslateMessage(ctypes.byref(msg))
                        u.DispatchMessageW(ctypes.byref(msg))
                    else:
                        time.sleep(0.004)
        finally:
            self._menu_close_all()
            self._menu_open = False
            self._menu_busy = False
        cmd = self._menu_result if self._menu_done else 0
        if cmd:
            self._menu_cmd(cmd)

    def _menu_cmd(self, cmd):
        h = self.hooks
        noop = lambda *a: None
        add_hooks = {
            1011: "add_category", 1012: "add_action",
            1013: "add_script", 1019: "add_search", 1014: "add_shortcut",
        }
        if cmd in add_hooks:
            self._menu_busy = True
            try:
                h.get(add_hooks[cmd], noop)()
            finally:
                self._menu_busy = False
        elif cmd in (1030, 1031, 1037):
            # _menu_idx 是「显示索引」：必须同样从 _items() 取，
            # 否则收藏夹混排/拖拽排序后索引错位，删错条目或越界不删
            items = self._items()
            i = self._menu_idx
            if 0 <= i < len(items):
                item = items[i]
                if item.get("_cat"):
                    return  # 收藏夹磁贴走 1032/1033/1038，不按普通条目处理
                if cmd == 1030:
                    h.get("edit_item", noop)(item)
                elif cmd == 1037:
                    # 就地重命名：在磁贴文字上直接编辑（和 Windows 资源管理器一致）
                    self._begin_inline_rename(i, False)
                else:
                    h.get("delete_item", noop)(item)
                    self.hover = -1
                    self._invalidate()
        elif cmd == 1038:
            # 右键收藏夹「重命名」：就地编辑名称
            display = self._items()
            i = self._menu_idx
            if 0 <= i < len(display) and display[i].get("_cat"):
                self._begin_inline_rename(i, True)
        elif cmd == 1036:
            # 右键「编辑」：弹出表单改名称/图标
            display = self._items()
            i = self._menu_idx
            if 0 <= i < len(display) and display[i].get("_cat"):
                h.get("edit_category", noop)(display[i])
        elif cmd == 1032:
            # 右键「进入」：整屏切换到该收藏夹视图
            display = self._items()
            i = self._menu_idx
            if 0 <= i < len(display) and display[i].get("_cat"):
                self._enter_folder(display[i]["_cat"])
        elif cmd == 1035:
            # 收藏夹视图里「返回」
            self._goto_main()
        elif cmd == 1033:
            display = self._items()
            i = self._menu_idx
            if 0 <= i < len(display) and display[i].get("_cat"):
                h.get("delete_category", noop)(display[i])
                self.hover = -1
                self._invalidate()
        elif cmd == 1002:
            # 只重读数据+重绘，不重排尺寸（对齐增删条目的行为）
            h.get("refresh", noop)()
        elif cmd == 1003:
            # 右键「关闭」是明确指令：立即收起（贴边态立刻滑回边缘），不等待鼠标移出
            self.request_hide(immediate=True)
        elif cmd == 1020:
            h.get("open_settings", noop)()
        elif cmd == 1021:
            self.toggle_top_from_ui()
        elif cmd == 1022:
            v = not self.dock_on
            self.set_dock(v)
            if not v and self.mode == "docked":
                self._leave_dock()
            h.get("on_dock_changed", noop)(v)
        # 兼容旧菜单 id（万一有外部调用）
        elif cmd == 1:
            h.get("newitem", noop)()
        elif cmd == 3:
            self.toggle_top_from_ui()
        elif cmd == 4:
            h.get("on_dock_changed", noop)(not self.dock_on)
        elif cmd == 7:
            h.get("open_settings", noop)()
        elif cmd == 5:
            self.request_hide(immediate=True)

    # ---------- wndproc ----------
    def _wndproc(self, hwnd, msg, wparam, lparam):
        try:
            return self._dispatch(hwnd, msg, wparam, lparam)
        except Exception as e:
            self.log("wndproc error msg=%s: %r" % (msg, e))
            return u.DefWindowProcW(hwnd, msg, wparam, lparam)

    def _dispatch(self, hwnd, msg, wparam, lparam):
        if msg == WM_CREATE:
            return 0
        if msg == WM_SHELL_DROP:
            # 原生 Drop 桩已把数据拷贝到本进程块；这里只做普通 Win32 解析。
            mod = self._shell_drop
            if mod is not None:
                self._menu_busy = True
                try:
                    res = mod.consume(wparam, lparam)
                    if res.get("shell"):
                        self.hooks.get("drop_shell", lambda its: None)(res["shell"])
                    if res.get("files"):
                        self.hooks.get("drop_files", lambda ps: None)(res["files"])
                except Exception as e:
                    self.log("shell drop handle failed: %r" % (e,))
                finally:
                    self._menu_busy = False
            return 0
        if msg == WM_DROPFILES:
            # 桌面/资源管理器拖入的文件或文件夹：取出全部路径交给数据层加成磁贴。
            hdrop = wintypes.HANDLE(wparam)
            try:
                count = shell32.DragQueryFileW(hdrop, 0xFFFFFFFF, None, 0)
                paths = []
                for i in range(count):
                    buf = ctypes.create_unicode_buffer(1024)
                    shell32.DragQueryFileW(hdrop, i, buf, len(buf))
                    if buf.value:
                        paths.append(buf.value)
                if paths:
                    self._menu_busy = True
                    try:
                        self.hooks.get("drop_files", lambda ps: None)(paths)
                    finally:
                        self._menu_busy = False
            finally:
                shell32.DragFinish(hdrop)
            return 0
        if msg == WM_DESTROY:
            self._remember_window()
            u.KillTimer(hwnd, TIMER_ID)
            u.PostQuitMessage(0)
            return 0
        if msg == WM_EXITSIZEMOVE:
            # 系统缩放手柄松开 / 移动循环结束：宽高都保持用户拖到的值，
            # 不再自动贴合高度，只记录最终位置尺寸。
            self._remember_window()
            return 0
        if msg == WM_CLOSE:
            self.request_hide(immediate=True)
            return 0
        if msg == APP_SHOW:
            self._sync_topmost()
            self._pending_hide = False
            u.ShowWindow(hwnd, SW_SHOW)
            # 收起态下重新打开：先滑入屏幕，否则显示的是屏幕外窗口，看不见
            if self.mode == "docked" and not self.shown:
                self._slide_in()
            if self.topmost:
                u.SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE)
            return 0
        if msg == APP_HIDE:
            u.ShowWindow(hwnd, SW_HIDE)
            return 0
        if msg == APP_QUIT:
            u.DestroyWindow(hwnd)
            return 0
        if msg == APP_REFRESH:
            # 尺寸完全由用户手动拖动决定，刷新只重绘、不改尺寸。
            rc = wintypes.RECT()
            u.GetWindowRect(hwnd, ctypes.byref(rc))
            self._apply_region(max(rc.right - rc.left, 10), max(rc.bottom - rc.top, 10))
            self._invalidate()
            return 0
        if msg == APP_RELOAD:
            # 增删条目：尺寸保留用户手调值，只重绘
            self._invalidate()
            return 0
        if msg == APP_TOP:
            # 置顶开关严格决定层级：勾=TOPMOST（谁都盖不住），不勾=普通层（浏览器等可盖住）。
            # 先落回普通层再按需升到顶层，避免 NOACTIVATE 下 z-order 切换不生效。
            # 不再因贴边展开就强制置顶——那会让"没勾却浮在最上面"，与菜单勾选相反。
            u.SetWindowPos(hwnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE)
            if wparam:
                u.SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE)
            self._invalidate()
            return 0
        if msg == APP_STYLE:
            # 磁贴/文字大小变化：按当前屏 DPI 换算尺寸、重建字体。
            # 窗口尺寸仍只认用户手动拖拽，不因设置变化而改。
            self._sync_dpi()
            self._make_fonts()
            rc = wintypes.RECT()
            u.GetWindowRect(hwnd, ctypes.byref(rc))
            self._apply_region(max(rc.right - rc.left, 10), max(rc.bottom - rc.top, 10))
            self._invalidate()
            return 0
        if msg == APP_REDRAW:
            self._invalidate()
            return 0
        if msg == APP_DOCK:
            if not wparam and self.mode == "docked":
                self._leave_dock()
            return 0
        if msg == WM_TIMER:
            self._sync_topmost()
            self._on_timer()
            return 0
        if msg == WM_DPICHANGED:
            # 跨到不同缩放的屏：窗口是 Per-Monitor V2 感知，系统不会位图放大，
            # 但物理尺寸跨屏不变会让面板在 100% 屏上视觉放大一倍。
            # 按「新屏 DPI / 主屏 DPI」同比缩放窗口物理尺寸 + 所有绘制尺寸，
            # 使面板在两块屏上视觉大小一致（Quicker 的行为）。左上角保持不动。
            # 拖动中的实时跨屏由 WM_MOUSEMOVE 主动检测处理（系统等这条消息太晚：
            # 窗口锚点没过屏边界就不发，鼠标已进新屏却不变大小）；这里只兜底
            # 非拖动场景的 DPI 变化（如系统设置改动、窗口被外部移动）。
            self._rescale_for_dpi(_window_dpi(hwnd))
            self._remember_window()
            return 0
        if msg == WM_GETMINMAXINFO:
            # 系统自绘缩放手柄拖动时，把最小可拖尺寸限制为「一个完整图标格子 + 边距」，
            # 避免面板被拖成一条细缝、图标被裁成小条。最小尺寸随格子边长动态变化。
            mmi = ctypes.cast(lparam, ctypes.POINTER(MINMAXINFO)).contents
            mw, mh = self._min_size()
            mmi.ptMinTrackSize.x = mw
            mmi.ptMinTrackSize.y = mh
            return 0
        if msg == WM_SIZE:
            # 用真实窗口矩形（含边框）做圆角区域，避免缩放后边缘点击落空
            rc = wintypes.RECT()
            u.GetWindowRect(hwnd, ctypes.byref(rc))
            self._apply_region(max(rc.right - rc.left, 10), max(rc.bottom - rc.top, 10))
            self._invalidate()
            return 0
        if msg == WM_CTLCOLOREDIT:
            # 就地重命名输入框：深色底 + 浅色字，和面板一致
            hdc = wparam
            g.SetBkColor(hdc, C_EDIT_BG)
            g.SetTextColor(hdc, C_TEXT)
            if not getattr(self, "_edit_brush", None):
                self._edit_brush = g.CreateSolidBrush(C_EDIT_BG)
            return self._edit_brush
        if msg == WM_PAINT:
            ps = PAINTSTRUCT()
            hdc = u.BeginPaint(hwnd, ctypes.byref(ps))
            rc = wintypes.RECT()
            u.GetClientRect(hwnd, ctypes.byref(rc))
            self._draw(hdc, rc.right, rc.bottom)
            u.EndPaint(hwnd, ctypes.byref(ps))
            return 0
        if msg == WM_NCHITTEST:
            # 边缘 -> 系统缩放手柄；其余 -> 客户区（拖动自己处理，不触发 Aero Snap）
            rc = wintypes.RECT()
            u.GetWindowRect(hwnd, ctypes.byref(rc))
            x = lparam & 0xFFFF
            y = (lparam >> 16) & 0xFFFF
            if x >= 0x8000:
                x -= 0x10000
            if y >= 0x8000:
                y -= 0x10000
            e = self.sEdge
            left = x <= rc.left + e
            right = x >= rc.right - e
            top = y <= rc.top + e
            bottom = y >= rc.bottom - e
            if top and left:
                return HTTOPLEFT
            if top and right:
                return HTTOPRIGHT
            if bottom and left:
                return HTBOTTOMLEFT
            if bottom and right:
                return HTBOTTOMRIGHT
            if left:
                return HTLEFT
            if right:
                return HTRIGHT
            if top:
                return HTTOP
            if bottom:
                return HTBOTTOM
            return HTCLIENT
        if msg == WM_MOUSEMOVE:
            # lParam holds client coords
            cx = lparam & 0xFFFF
            cy = (lparam >> 16) & 0xFFFF
            if cx >= 0x8000:
                cx -= 0x10000
            if cy >= 0x8000:
                cy -= 0x10000
            # 首次移动超过阈值：判定是「磁贴排序」还是「移动窗口」
            if self._pressed and not self._decided and (
                    abs(cx - self._down_x) >= 5 or abs(cy - self._down_y) >= 5):
                self._decided = True
                if (self._down_kind == "tile" and self._down_idx >= 0
                        and not getattr(self, "_down_ctrl", False)):
                    # 在磁贴上拖动 -> 调换磁贴位置（按住 Ctrl 则改为移动窗口）
                    self._tile_drag = True
                    self._drag_from = self._down_idx
                    self._drag_item = self._items()[self._down_idx]
                    rc0 = self._tile_rect(self._down_idx)
                    self._drag_pt = (rc0.left, rc0.top)
                    self._drag_outside = False
                    self.hover = self._down_idx
                    self._invalidate()
                else:
                    # 空白处 / 收藏夹磁贴上拖动 -> 移动整窗（原行为）
                    self.dragging = True
                    # 统一用物理坐标记录抓点：GetCursorPos 与 GetWindowRect 在 PMv2 下
                    # 都是物理像素，跨屏 DPI 变化时抓点不漂移（ClientToScreen 投影会错）。
                    sp = _point(0, 0)
                    u.GetCursorPos(ctypes.byref(sp))
                    rc = wintypes.RECT()
                    u.GetWindowRect(hwnd, ctypes.byref(rc))
                    self.drag_off = (sp.x - rc.left, sp.y - rc.top)
                    if self._down_docked:
                        self._leave_dock()
            if self._tile_drag:
                W, H = self._client_w(), self._client_h()
                t = self.tile
                # 磁贴跟手：左上角 = 鼠标 - 抓取偏移，再夹在面板内；越界则贴边不动
                gx, gy = self._drag_grab
                self._drag_pt = (max(0, min(cx - gx, W - t)),
                                 max(0, min(cy - gy, H - t)))
                outside = not (0 <= cx <= W and 0 <= cy <= H)
                self._drag_outside = outside
                if not outside:
                    kind, idx = self._hit(cx, cy)
                    if kind == "tile" and idx >= 0 and self._reorder_live(self._drag_from, idx):
                        self._drag_from = idx
                        self._drag_item = self._items()[idx]
                self._invalidate()
                return 0
            if self.dragging:
                # 用鼠标的物理屏幕坐标（PMv2 下 GetCursorPos 返回真实物理像素），
                # 不用 ClientToScreen 从 client 投影——跨屏时窗口 DPI 上下文滞后，
                # 投影坐标会错，导致所在屏误判。窗口坐标也统一用物理像素。
                sp = _point(0, 0)
                u.GetCursorPos(ctypes.byref(sp))
                # 跨屏视觉大小实时校正：系统的 WM_DPICHANGED 要等「窗口锚点」跨过
                # 屏边界才发，鼠标已拖进新屏却常常还没触发（两屏之间有空隙时更明显），
                # 于是出现「拉到一半大小还是旧的」。这里直接用鼠标当前所在屏的 DPI
                # 判断，一进新屏就按新 DPI 同比缩放窗口与绘制尺寸，不等系统消息。
                try:
                    cur_dpi = _monitor_dpi(_monitor_info(point=(sp.x, sp.y)))
                    want = max(0.25, min(4.0, cur_dpi / float(self.base_dpi or 96)))
                    if abs(want - self.dpi_scale) > 1e-6:
                        ratio = self._rescale_for_dpi(cur_dpi)
                        # 窗口尺寸变了 ratio 倍，抓取偏移也要同比缩放，否则抓点跳位、
                        # 鼠标甩回旧屏又触发反向缩放 → 来回震荡、位置对不上。
                        self.drag_off = (int(round(self.drag_off[0] * ratio)),
                                         int(round(self.drag_off[1] * ratio)))
                except Exception:
                    pass
                nx = sp.x - self.drag_off[0]
                ny = sp.y - self.drag_off[1]
                rc = wintypes.RECT()
                u.GetWindowRect(hwnd, ctypes.byref(rc))
                if abs(nx - rc.left) > 2 or abs(ny - rc.top) > 2:
                    self.drag_moved = True
                # 拖动：必须真的移动窗口，不能带 SWP_NOMOVE
                u.SetWindowPos(hwnd, 0, nx, ny, 0, 0,
                               SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE)
                return 0
            kind, idx = self._hit(cx, cy)
            hv = idx if kind == "tile" else -1
            if hv != self.hover:
                self.hover = hv
                self._invalidate()
            return 0
        if msg == WM_LBUTTONDOWN:
            # 就地重命名进行中：这一下点击先当作"确认并收起输入框"，吞掉，
            # 避免误触发磁贴启动/拖动（点输入框本身由子窗口处理，不会走到这里）
            ae = getattr(self, "_active_edit", None)
            if ae:
                self._finish_inline_rename(ae, True)
                return 0
            if time.time() < self._ui_freeze_until:
                return 0  # 弹层刚关闭：吞掉返回手势落到面板的余波
            cx = lparam & 0xFFFF
            cy = (lparam >> 16) & 0xFFFF
            if cx >= 0x8000:
                cx -= 0x10000
            if cy >= 0x8000:
                cy -= 0x10000
            # 新的一次面板按下：之前残留的“吞 UP”标记作废
            self._swallow_next_up = 0.0
            # 收藏夹弹层返回后的双击第二击：吞掉，避免又打开收藏夹/误触下方磁贴
            if self._dbl_guard:
                dblg = self._dbl_guard
                gpt = _point(cx, cy)
                u.ClientToScreen(hwnd, ctypes.byref(gpt))
                if self._dbl_hit(dblg, gpt.x, gpt.y, 24):
                    self._dbl_guard = None
                    self._swallow_next_up = time.time()
                    return 0
                self._dbl_guard = None
            # 收起态点露出的窄边：直接滑出展开，不当成磁贴点击/拖动
            if self.mode == "docked" and not self.shown:
                self._slide_in()
                return 0
            kind, idx = self._hit(cx, cy)
            # 记下按下时的贴边状态：只有真的移动（拖动）才脱离贴边态；
            # 单纯点击磁贴要保持 docked，执行后才能滑回边缘隐藏
            self._down_docked = (self.mode == "docked" and self.shown)
            # 先记按下点，移动超过阈值再判定：真实磁贴=排序，空白/收藏夹=移动窗口
            self._pressed = True
            self._decided = False
            self._tile_drag = False
            self.dragging = False
            self.drag_moved = False
            self._down_x, self._down_y = cx, cy
            self._down_kind, self._down_idx = kind, idx
            self._down_ctrl = bool(wparam & 0x0008)  # Ctrl+拖动 = 移动窗口（不排序）
            if kind == "tile" and 0 <= idx < len(self._items()):
                rc0 = self._tile_rect(idx)
                self._drag_grab = (cx - rc0.left, cy - rc0.top)
            else:
                self._drag_grab = (0, 0)
            u.SetCapture(hwnd)
            return 0
        if msg == WM_LBUTTONUP:
            if time.time() < self._ui_freeze_until:
                self._pressed = False
                self.dragging = False
                try:
                    u.ReleaseCapture()
                except Exception:
                    pass
                return 0  # 弹层刚关闭：吞掉返回手势的 UP，防止误触磁贴
            cx = lparam & 0xFFFF
            cy = (lparam >> 16) & 0xFFFF
            if cx >= 0x8000:
                cx -= 0x10000
            if cy >= 0x8000:
                cy -= 0x10000
            if self._swallow_next_up:
                due = time.time() - self._swallow_next_up <= 1.0
                self._swallow_next_up = 0.0
                if due:
                    # 双击第二击 / 返回按下的 UP：只清理状态，不执行任何点击
                    self._pressed = False
                    self.dragging = False
                    u.ReleaseCapture()
                    return 0
            u.ReleaseCapture()
            self._pressed = False
            if self._tile_drag:
                # 排序完成：落盘保存，只重绘，不动窗口尺寸、不触发隐藏
                self._commit_order()
                self._tile_drag = False
                self._drag_from = -1
                self._drag_item = None
                self._drag_outside = False
                self.hover = -1
                self._invalidate()
                return 0
            was_drag = self.dragging and self.drag_moved
            self.dragging = False
            self._decided = True
            kind, idx = self._down_kind, getattr(self, "_down_idx", -1)
            if not was_drag:
                if kind == "tile" and idx >= 0:
                    items = self._items()
                    if idx < len(items):
                        it = items[idx]
                        cat_id = it.get("_cat")
                        if cat_id:
                            # 左键单击收藏夹磁贴：弹出弹层显示该收藏夹内容（不切换整屏）
                            self._open_folder_popup(cat_id, idx)
                        else:
                            # 左键单击真实磁盘文件夹磁贴：弹出文件夹内的文件列表
                            # （与收藏夹弹层同款，文件带真实图标、子文件夹可继续展开）。
                            # 非真实目录（shell: 虚拟项等）仍按原样直接打开。
                            fval = str(it.get("value") or "").strip()
                            if (it.get("kind") == "folder" and fval and os.path.isdir(fval)
                                    and not fval.lower().startswith("shell:")
                                    and not fval.startswith("::{")):
                                self._open_dir_popup(it, idx)
                            else:
                                def run(item=it):
                                    try:
                                        self.hooks["launch"](item)
                                    except Exception as e:
                                        self.log("launch failed: %r" % (e,))
                                threading.Thread(target=run, daemon=True).start()
                                # 贴边态：执行后贴边收起（鼠标靠近边缘可唤回）。
                                # 自由态：不整窗隐藏——否则面板看起来像"关闭"且无法唤回，
                                # 只有右键「关闭」这种明确指令才隐藏自由态面板。
                                if self.mode == "docked":
                                    self.request_hide()
            else:
                # 松手兜底：按鼠标最终所在屏校准一次 DPI 尺寸，避免拖动中检测
                # 万一漏掉（如快速甩过缝隙）导致停在小尺寸/大尺寸。物理坐标取鼠标。
                if self.mode == "free":
                    try:
                        ep = _point(0, 0)
                        u.GetCursorPos(ctypes.byref(ep))
                        end_dpi = _monitor_dpi(_monitor_info(point=(ep.x, ep.y)))
                        want_e = max(0.25, min(4.0, end_dpi / float(self.base_dpi or 96)))
                        if abs(want_e - self.dpi_scale) > 1e-6:
                            self._rescale_for_dpi(end_dpi)
                    except Exception:
                        pass
                # 拖动结束：自由态下检查是否贴边
                if self.mode == "free" and self.dock_on:
                    rc = wintypes.RECT()
                    u.GetWindowRect(hwnd, ctypes.byref(rc))
                    # 用窗口当前所在屏的边界判定贴边，拖到副屏也能贴副屏边缘
                    wl, wt, wr, wb = _work_area(hwnd)
                    e = nearest_edge(rc.left, rc.top, rc.right - rc.left,
                                     rc.bottom - rc.top, wl, wt, wr, wb, self.snap_zone,
                                     seam_edges(hwnd))
                    if e:
                        self._enter_dock(e)
                        # 不立即收起：等鼠标移出面板矩形后再滑回边缘
                        self.request_hide()
                # 自定义拖动结束也记录位置（不走系统 WM_EXITSIZEMOVE）
                self._remember_window()
            self._invalidate()
            return 0
        if msg == WM_LBUTTONDBLCLK:
            # 收藏夹视图里双击 → 返回。
            # 吞掉紧随的第二击 UP：否则它会在切换后的主界面上误触发磁贴点击。
            if not self._is_main():
                self._goto_main()
                self._swallow_next_up = time.time()
            return 0
        if msg == WM_RBUTTONUP:
            cx = lparam & 0xFFFF
            cy = (lparam >> 16) & 0xFFFF
            if cx >= 0x8000:
                cx -= 0x10000
            if cy >= 0x8000:
                cy -= 0x10000
            self._popup_menu(cx, cy)
            return 0
        return u.DefWindowProcW(hwnd, msg, wparam, lparam)
