# -*- coding: utf-8 -*-
"""图标选择器：自绘分层窗口，浅色 Windows 风格对话框，网格排列所有预设图标。

由 hostUi 表单在主线程模态调用（与原生文件对话框同构），不依赖 launcher 线程。
复用 launcher_win 已绑定的 user32/gdi32/gdiplus 与图片绘制函数，避免重复造轮子。

交互：
  * 单击图标 = 高亮选中；双击图标 或 点「选择(S)」= 确认返回；
  * 「取消」/ 右上角 ✕ / ESC = 取消；
  * 搜索框实时按名称过滤；「选择本地图标...」打开系统文件对话框；
  * 右侧滚动条 / 鼠标滚轮翻页；「加载更多...」清空搜索显示全部。
"""
import ctypes
import math
import os
import sys
import threading
import time
from ctypes import wintypes

import launcher_win as L

u, g, k = L.u, L.g, L.k

# 窗口类和 WNDPROC 都只创建一次、全程保活。
# 关键：窗口类注册时存的是 WNDPROC 的 C 函数指针；若每次弹窗都新建闭包并覆盖
# _WNDPROC_REF，旧对象被 GC 后指针失效，第二次弹窗就会崩（0xC000041D）。
_CLASS = "LankeIconGridWin"
_CLASS_OK = False
_STATE = None                # 当前打开的 picker（一次只开一个）
_PICK_LOCK = threading.Lock()  # 防重入：一次只允许一个图标选择器窗，避免连点开多个

# 本模块用到的额外消息 / 虚拟键（launcher_win 里没有定义）
WM_CHAR = 0x0102
WM_IME_CHAR = 0x0104
WM_MOUSEWHEEL = 0x020A
WM_SIZE = 0x0005
VK_BACK = 0x08
DT_END_ELLIPSIS = 0x8000   # 名称过长时省略号

# 删除确认框
MB_YESNO = 0x0004
MB_ICONWARNING = 0x0030
MB_TOPMOST = 0x00040000
IDYES = 6

# 系统原生窗口样式：让 Win顺/系统画标题栏和边框（─ □ ✕），不再自绘。
WM_SETICON = 0x0080
ICON_SMALL = 0
ICON_BIG = 1

# 标题栏图标：直接用 Win顺 主程序 exe 里的应用图标，保证与表单标题栏那颗彩色方块一致。
_WS_ICON = None   # 缓存 HICON（进程内复用，窗口销毁时不要 DestroyIcon 共享句柄）
WS_OVERLAPPED = 0x00000000
WS_CAPTION = 0x00C00000
WS_SYSMENU = 0x00080000
WS_THICKFRAME = 0x00040000
WS_MINIMIZEBOX = 0x00020000
WS_MAXIMIZEBOX = 0x00010000
WS_OVERLAPPEDWINDOW = (WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU |
                       WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX)


def _proc(hwnd, msg, wparam, lparam):
    st = _STATE
    # 全局销毁监听：无论哪条路径关窗，WM_CLOSE/WM_DESTROY/WM_NCDESTROY 都会到这里。
    # 记录在案，才能抓到那些不经过 _confirm/_cancel 的关窗来源（反复查不出就靠它）。
    if st is not None and st.hwnd == hwnd and msg in (
            L.WM_CLOSE, L.WM_DESTROY, 0x0082):   # 0x0082 = WM_NCDESTROY
        _dbg("WINDOW msg=0x%04X lock=%s done=%s msg_ctx=%s toplevel=%s" %
             (msg, st.close_lock, st._done, st.cur_msg, st._top_window()))
    try:
        if st is not None:
            return st.wndproc(hwnd, msg, wparam, lparam)
    except Exception:
        # ctypes 回调里抛出的异常会触发 0xC000041D 直接崩掉进程，这里一律吞掉
        import traceback
        _dbg("WNDPROC EXCEPTION msg=0x%04X\n%s" % (msg, traceback.format_exc()))
        pass
    return u.DefWindowProcW(hwnd, msg, wparam, lparam)


_WNDPROC_REF = L.WNDPROC(_proc)   # 模块级唯一实例，进程期间绝不重建

# 关窗后刷新鼠标所在窗口的光标（让它走自己的 WM_SETCURSOR 恢复箭头）
try:
    u.WindowFromPoint.argtypes = [wintypes.POINT]
    u.WindowFromPoint.restype = wintypes.HWND
except Exception:
    pass


def _reset_cursor_under_mouse():
    """给鼠标当前所在的窗口发 WM_MOUSEMOVE，触发它的线程重设光标。"""
    try:
        pt = wintypes.POINT()
        if not u.GetCursorPos(ctypes.byref(pt)):
            return
        hwnd = u.WindowFromPoint(pt)
        if hwnd:
            u.PostMessageW(hwnd, L.WM_MOUSEMOVE, 0,
                           (pt.y << 16) | (pt.x & 0xFFFF))
    except Exception:
        pass


def _rgba(r, gg, b):
    return (b << 16) | (gg << 8) | r


# ---- 诊断日志：默认关闭，仅在 WS_PICKER_DEBUG=1 时写入，且只写 data_dir ----
# 正式版本不留调试日志，避免无限追加、记录其他应用窗口标题，也避免写插件目录触发宿主重载。
_PICK_DEBUG = os.environ.get("WS_PICKER_DEBUG", "") == "1"
_data_dir = os.environ.get("WS_DATA_DIR") or ""
_PICK_LOG = os.path.join(_data_dir, "picker_debug.log") if _data_dir else ""
_PICK_LOG_MAX = 256 * 1024  # 256 KB 上限

def _dbg(msg):
    if not _PICK_DEBUG or not _PICK_LOG:
        return
    try:
        if os.path.exists(_PICK_LOG) and os.path.getsize(_PICK_LOG) > _PICK_LOG_MAX:
            # 超过上限就截断保留后半，避免无限增长
            with open(_PICK_LOG, "r", encoding="utf-8", errors="replace") as f:
                tail = f.readlines()[-500:]
            with open(_PICK_LOG, "w", encoding="utf-8") as f:
                f.writelines(tail)
        with open(_PICK_LOG, "a", encoding="utf-8") as f:
            f.write("%s %s\n" % (time.strftime("%H:%M:%S"), msg))
    except Exception:
        pass


# 删除操作锁总开关。
# 历史：删除图标后会误关选择器，曾以为是被"余波消息"关掉，于是加了一整套
# close_lock 操作锁（上锁后要求干净点击才解锁、吞掉双击/回车/取消等）。
# 真正原因已查明：删除图标时删掉了插件目录里的物理 PNG 并写了 deleted_icons.json，
# Win顺 的开发者模式监控到插件目录变化，直接杀掉插件进程并重启——选择器是插件
# 进程里的窗口，进程一死窗口自然消失，根本没走任何关窗消息，锁当然拦不住。
# 修复放在 main.py：改成逻辑删除（清单写入 data 目录、不删插件目录文件），
# 宿主不再重载，选择器就不会关。因此这里把整套锁机制关掉，让删除后一切操作
# 恢复正常。保留代码结构、只把开关置 False，避免逐处删改引入新风险。
_DELETE_LOCK_ENABLED = False


# ---- 深色主题配色（与 Win顺 面板/表单同源：见 launcher_win.py 的 C_*）----
C_BG = _rgba(30, 30, 34)             # 客户区底色 = 面板 C_BG
C_INPUT_BG = _rgba(52, 52, 58)       # 输入框底 = C_EDIT_BG（比客户区略亮）
C_TEXT = _rgba(238, 238, 242)        # 主文字 = C_TEXT
C_DIM = _rgba(150, 150, 160)         # 次要文字 = C_SUB
C_BORDER = _rgba(58, 58, 66)         # 边框/分隔线 = C_MENU_SEP
C_CELL_BG = _rgba(46, 46, 52)        # 图标格底 = C_TILE
C_CELL_HOVER = _rgba(62, 62, 70)     # 悬停 = C_TILE_HOVER
C_CELL_SEL = _rgba(56, 110, 116)      # 选中 = 暗青绿（与 Win顺 主色同源）
# 主按钮色取自 Win顺 表单「保存」按钮的实际像素 RGB(64,121,126)，
# 这里略提饱和还原未抗锯齿前的主题色；hover 提亮。
C_ACCENT = _rgba(64, 121, 126)
C_ACCENT_HOVER = _rgba(76, 142, 148)
C_BTN_BG = _rgba(52, 52, 58)         # 按钮底 = C_EDIT_BG
C_BTN_HOVER = _rgba(62, 62, 70)
C_BTN_CLOSE_HOVER = _rgba(232, 17, 35)
C_SCR_BG = _rgba(38, 38, 43)         # 滚动条槽 = C_TAB
C_SCR_THUMB = _rgba(90, 90, 100)
C_ICON = _rgba(120, 190, 255)        # MDL2 字形 = C_ICON

# ---- 布局（系统原生标题栏 + 纯白客户区；图标够大，字体清晰）----
BASE_W, BASE_H = 700, 820   # 客户区尺寸
TITLE_H = 0                 # 客户区内不再自绘标题栏，交给系统原生窗口画
SEARCH_H = 88
FOOTER_H = 76
PAD = 24
SCROLL_W = 18
SCR_ARROW = 24       # 滚动条上下箭头高度
COLS = 5
CELL_H = 128
CELL_GAP = 8          # 格子之间的留白
ICON_SIDE = 76        # 图标方框边长（图片/emoji 视觉统一）
NAME_H = 30           # 图标下方名称文字区高度（名称字号 19px）
GRID_PAD_BOTTOM = 16  # 网格底部与按钮栏分隔线的留白，避免最后一行图标贴边被切
GRID_X = PAD
GRID_Y = SEARCH_H     # 客户区顶部直接是搜索框


class _Picker:
    def __init__(self, entries, current, alpha, local_saver=None, deleter=None):
        self.entries = list(entries)    # [(value, title), ...]
        self.current = current or ""
        self.alpha = alpha
        # 选「选择本地图标...」后的归档回调：由 main 传入，把本地图片复制进用户图标库，
        # 返回副本绝对路径。None 表示不归档（调用方没提供时退回原路径）。
        self.local_saver = local_saver
        # 删除图标回调：由 main 传入，删除选中的图标（含清单持久化 + 本地文件），返回是否成功。
        self.deleter = deleter
        self.hwnd = None
        self.w, self.h = BASE_W, BASE_H
        self.query = ""
        self.filtered = list(self.entries)
        self.selected = self.current if self.current else None
        self.scroll = 0                 # 首个可见行（行单位）
        self.hover = None               # ('cell', idx)|('btn', name)|('title', name)|('scr', part)
        self.pressed = None
        # 删除确认框：不用系统模态 MessageBox（它自带消息循环、禁用再恢复 owner，
        # 关闭时点「是」的鼠标消息会回灌到选择器把它误关）。改为在本窗口内自绘一个
        # 确认框覆盖层——外观和普通弹框一样（标题+文案+取消/删除按钮），但没有系统
        # 模态循环、没有消息回灌，选择器不会被误关。
        # self.confirm = None 或 {'kind':'delete'|'failed','val':...,'title':...}
        self.confirm = None
        # 删除确认后上「操作锁」。这是根治「删除后选择器莫名关闭」的核心：
        # 关窗可能从多条路径发生（footer 的「选择/取消」、双击图标格、回车、ESC、
        # WM_CLOSE，甚至消息循环层的 WM_QUIT），只堵 wndproc 的某几个分支永远堵不全。
        # 因此采用两层：
        #   1) 消息循环层的终极守卫：只要本锁为 True，任何 done=True 都被撤销，
        #      任何 WM_QUIT 都被吞掉——这是之前完全缺失的一层，也是反复改不好的根因。
        #   2) 这里记录解锁手势：删除结束后，必须有一次「干净的 down+up 落在同一位置」
        #      才解锁；这次手势本身不产生任何按钮动作。
        # 不依赖任何时间窗口（时间窗会随点击快慢/布局变化而失效）。
        self.close_lock = False
        self.pending_down = None       # 锁定期间记录的按下位置 _hit 结果
        # 解锁后紧跟的双击第二下：删完一次后用户常常还按着鼠标，紧接的 DBLCLK 会
        # 落到图标格触发确认关窗。用这个标志吞掉「解锁后紧邻的那一次双击」。
        self.swallow_next_dblclk = False
        # 当前消息签名，供诊断日志记录是哪条消息把 done 置 True
        self.cur_msg = ""
        self.drag_thumb = False
        self.drag_start_scroll = 0
        self.drag_start_y = 0
        self.result = None
        self._done = False
        self.rows = 0
        self.cell_w = 0
        self.max_scroll = 0
        self.font_name = None
        self.font_mdl2 = None
        self.font_emoji = None
        self.pump = None
        self._layout()

    # ---------- 关窗总闸 ----------
    @property
    def done(self):
        return self._done

    @done.setter
    def done(self, value):
        # 唯一允许关窗的入口，统一在这里把关。任何路径想关（_confirm/_cancel/
        # 双击/回车/ESC/WM_CLOSE/甚至别处直接赋值），都逃不过这个 setter。
        if value and not self._done:
            if self.close_lock:
                # 删除操作锁未解除：拒绝关闭，并记录是谁想关（诊断用）
                import traceback
                _dbg("DENY done=True while delete-locked msg=%s\n%s" %
                     (self.cur_msg, "".join(traceback.format_stack(limit=5))))
                return
            _dbg("ACCEPT done=True msg=%s toplevel=%s" %
                 (self.cur_msg, self._top_window()))
        self._done = bool(value)

    # ---------- 布局 ----------
    def _layout(self):
        self.cell_w = max(40, (self.w - PAD * 2 - SCROLL_W) // COLS)
        grid_h = max(0, self.h - FOOTER_H - GRID_Y - GRID_PAD_BOTTOM)
        self.rows = max(1, grid_h // CELL_H)
        total_rows = int(math.ceil(len(self.filtered) / float(COLS)))
        self.max_scroll = max(0, total_rows - self.rows)
        if self.scroll > self.max_scroll:
            self.scroll = self.max_scroll

    def _cell_rects(self):
        """返回 [(entry_index, (x0,y0,x1,y1)), ...]，只含当前可见行。"""
        out = []
        n = len(self.filtered)
        first = self.scroll * COLS
        for r in range(self.rows):
            for c in range(COLS):
                idx = first + r * COLS + c
                if idx >= n:
                    break
                x0 = GRID_X + c * self.cell_w
                y0 = GRID_Y + r * CELL_H
                out.append((idx, (x0, y0, x0 + self.cell_w, y0 + CELL_H)))
        return out

    def _scr_rect(self):
        return (self.w - PAD - SCROLL_W, GRID_Y,
                self.w - PAD, GRID_Y + self.rows * CELL_H)

    def _thumb_rect(self):
        x0, y0, x1, y1 = self._scr_rect()
        arrow = SCR_ARROW
        track_top, track_bot = y0 + arrow, y1 - arrow
        track_h = max(1, track_bot - track_top)
        thumb_h = max(24, int(track_h * self.rows / float(self.rows + self.max_scroll)))
        if self.max_scroll <= 0:
            pos = 0
        else:
            pos = int((track_h - thumb_h) * self.scroll / float(self.max_scroll))
        return (x0 + 2, track_top + pos, x1 - 2, track_top + pos + thumb_h)

    # ---------- 控件矩形 ----------
    def _search_rect(self):
        return (PAD, 18, PAD + 320, 70)

    def _search_btn_rect(self):
        return (PAD + 330, 18, PAD + 430, 70)

    def _local_btn_rect(self):
        return (self.w - PAD - 210, 18, self.w - PAD, 70)

    def _footer_rects(self):
        y0 = self.h - FOOTER_H + 15
        return {
            "more": (PAD, y0, PAD + 140, y0 + 46),
            # 「删除」按钮：删除选中的图标。只在有 deleter 回调且选中非「（不选择）」时可用。
            "delete": (PAD + 140 + 12, y0, PAD + 140 + 12 + 110, y0 + 46),
            "cancel": (self.w - PAD - 120, y0, self.w - PAD, y0 + 46),
            "ok": (self.w - PAD - 120 - 12 - 140, y0, self.w - PAD - 120 - 12, y0 + 46),
        }

    def _confirm_rects(self):
        """自绘确认框的矩形：遮罩铺满客户区，对话框居中，底部两个按钮。"""
        dw, dh = 380, 176
        x0 = (self.w - dw) // 2
        y0 = (self.h - dh) // 2
        x1, y1 = x0 + dw, y0 + dh
        bw, bh = 110, 42
        gap = 16
        cancel = (x1 - PAD - bw - gap - bw, y1 - 22 - bh, x1 - PAD - bw - gap, y1 - 22)
        ok = (x1 - PAD - bw, y1 - 22 - bh, x1 - PAD, y1 - 22)
        return (x0, y0, x1, y1), cancel, ok

    # ---------- 名称文字 ----------
    @staticmethod
    def _label(title):
        """从展示标题里去掉开头的 emoji/符号，得到纯名称。

        标题统一是「符号 名称」格式（中间半角空格）：
        "🌐 网页/浏览器" -> "网页/浏览器"；"◆ 必应 Bing" -> "必应 Bing"；
        "（不选择）" 这类无空格的保持原样。
        """
        t = (title or "").strip()
        if " " in t:
            head, rest = t.split(" ", 1)
            rest = rest.strip()
            if rest:
                return rest
        return t

    # ---------- 字体 ----------
    def _make_fonts(self):
        self.font_mdl2 = g.CreateFontW(-ICON_SIDE, 0, 0, 0, 400, 0, 0, 0, 1, 0, 0, 0, 0,
                                       "Segoe MDL2 Assets")
        self.font_emoji = g.CreateFontW(-ICON_SIDE, 0, 0, 0, 400, 0, 0, 0, 1, 0, 0, 0, 0,
                                        "Segoe UI Emoji")
        # 外围文字字号：图标下方名称改回上一版 19px（搜索框/按钮沿用同档）
        self.font_name = g.CreateFontW(-19, 0, 0, 0, 400, 0, 0, 0, 1, 0, 0, 0, 0,
                                       "Microsoft YaHei UI")

    # ---------- 绘制 ----------
    def _rect(self, l, t, r, b):
        return L._rect(l, t, r, b)

    def _fill(self, mem, rc, color):
        g.FillRect(mem, ctypes.byref(rc), g.CreateSolidBrush(color))

    def _top_window(self):
        """诊断：只区分前台是不是选择器自己，不记录其他应用的窗口标题（隐私）。"""
        try:
            h = u.GetForegroundWindow()
            if not h:
                return "none"
            return "SELF" if h == self.hwnd else "other"
        except Exception:
            return "?"


    def _can_delete(self):
        """当前是否有可删除的选中图标：需提供 deleter 回调、有选中项、且不是「（不选择）」空值。"""
        return bool(self.deleter and self.selected)

    def _button(self, mem, rc, text, name, primary=False, link=False, enabled=True):
        x0, y0, x1, y1 = rc
        hover = enabled and self.hover and self.hover[0] == "btn" and self.hover[1] == name
        pressed = enabled and self.pressed and self.pressed[0] == "btn" and self.pressed[1] == name
        if not enabled:
            hover = pressed = False
        if link:
            # 文字链接（如「加载更多...」）：无边框透明底，亮蓝字，hover 变白
            fg = C_TEXT if (hover or pressed) else _rgba(96, 176, 182)
            g.SetTextColor(mem, fg)
            g.SelectObject(mem, self.font_name)
            g.DrawTextW(mem, text, -1, ctypes.byref(self._rect(x0, y0, x1, y1)),
                        L.DT_LEFT | L.DT_VCENTER | L.DT_SINGLELINE)
            return
        if primary:
            bg = C_ACCENT_HOVER if (hover or pressed) else C_ACCENT
            fg = _rgba(255, 255, 255)
            pen_color = bg
        else:
            bg = C_BTN_HOVER if (hover or pressed) else C_BTN_BG
            fg, pen_color = C_TEXT, C_BORDER
            if not enabled:
                fg = C_DIM   # 禁用态（如未选中图标时的删除按钮）文字变灰
        # 圆角边框 + 填充一次画完：RoundRect 会用当前 pen 描边、当前 brush 填充。
        # 之前额外用 LineTo 画了一个方角矩形，pen 会在圆角缺口处露出四条直角边，
        # 看起来像按钮外面套了个方框，与 Win顺 的干净圆角按钮不一致，故去掉。
        br = g.CreateSolidBrush(bg)
        g.SelectObject(mem, br)
        pen = g.CreatePen(0, 1, pen_color)
        oldpen = g.SelectObject(mem, pen)
        g.RoundRect(mem, x0, y0, x1, y1, 10, 10)
        g.SelectObject(mem, oldpen)
        g.DeleteObject(pen)
        g.DeleteObject(br)
        g.SetTextColor(mem, fg)
        g.SelectObject(mem, self.font_name)
        g.DrawTextW(mem, text, -1, ctypes.byref(self._rect(x0, y0, x1, y1)),
                    L.DT_CENTER | L.DT_VCENTER | L.DT_SINGLELINE)

    def _draw_icon(self, mem, box, draw_rc, value):
        """在格子图标区绘制一个 icon 值；返回是否画出。

        box: 正方形图标框（图片用，保证视觉统一）；
        draw_rc: 比 box 更大的绘制矩形，中心与 box 重合。
        emoji / MDL2 字形的实际高度超过字号，必须用 draw_rc 画，
        否则用 box 画会被 DrawTextW 裁掉上下边缘（与启动器同一坑）。
        """
        icon = (value or "").strip()
        low = icon.lower()
        if low.startswith("img:"):
            return L._draw_picture(mem, box, icon[4:].strip())
        if low.startswith("ic:"):
            ch = icon[3:].strip()
            if ch:
                g.SelectObject(mem, self.font_emoji)
                g.SetTextColor(mem, C_TEXT)
                g.DrawTextW(mem, ch, -1, ctypes.byref(draw_rc),
                            L.DT_CENTER | L.DT_VCENTER | L.DT_SINGLELINE)
                return True
        if low.startswith("ph:"):
            ch = L.glyph({}, icon)
            g.SelectObject(mem, self.font_mdl2)
            g.SetTextColor(mem, C_ICON)
            g.DrawTextW(mem, ch, -1, ctypes.byref(draw_rc),
                        L.DT_CENTER | L.DT_VCENTER | L.DT_SINGLELINE)
            return True
        # 空值：画一个浅灰空框，表示「不选择」
        pen = g.CreatePen(0, 1, C_SCR_THUMB)
        oldpen = g.SelectObject(mem, pen)
        empty_br = g.CreateSolidBrush(C_SCR_BG)
        oldbr = g.SelectObject(mem, empty_br)
        x0, y0, x1, y1 = box.left, box.top, box.right, box.bottom
        cx, cy = (x0 + x1) // 2, (y0 + y1) // 2
        side = min(x1 - x0, y1 - y0) * 2 // 3
        g.RoundRect(mem, cx - side // 2, cy - side // 2,
                    cx + side // 2, cy + side // 2, 3, 3)
        g.SelectObject(mem, oldpen)
        g.SelectObject(mem, oldbr)
        g.DeleteObject(pen)
        g.DeleteObject(empty_br)
        return True

    def _paint(self):
        ps = L.PAINTSTRUCT()
        hdc = u.BeginPaint(self.hwnd, ctypes.byref(ps))
        if not hdc:
            return
        mem = g.CreateCompatibleDC(hdc)
        bmp = g.CreateCompatibleBitmap(hdc, self.w, self.h)
        oldbmp = g.SelectObject(mem, bmp)
        try:
            g.SetBkMode(mem, L.TRANSPARENT)
            # 客户区深色（标题栏与边框由系统原生窗口绘制）
            self._fill(mem, self._rect(0, 0, self.w, self.h), C_BG)

            # 搜索行：圆角输入框（聚焦亮蓝边）+ 搜索 + 选择本地图标...
            sr = self._search_rect()
            # 关键：RoundRect 会用「当前选中的画刷」填充。必须先选中深色画刷，
            # 否则用 DC 默认白刷把 FillRect 的深色盖掉，变成刺眼的白底。
            ibr = g.CreateSolidBrush(C_INPUT_BG)
            oldbr = g.SelectObject(mem, ibr)
            g.RoundRect(mem, sr[0], sr[1], sr[2], sr[3], 10, 10)
            g.SelectObject(mem, oldbr)
            g.DeleteObject(ibr)
            pen = g.CreatePen(0, 1, C_ACCENT)
            oldpen = g.SelectObject(mem, pen)
            g.RoundRect(mem, sr[0], sr[1], sr[2], sr[3], 10, 10)
            g.SelectObject(mem, oldpen)
            g.DeleteObject(pen)
            g.SelectObject(mem, self.font_name)
            if self.query:
                g.SetTextColor(mem, C_TEXT)
                txt = self.query
            else:
                g.SetTextColor(mem, C_DIM)
                txt = "搜索图标"
            g.DrawTextW(mem, txt, -1,
                        ctypes.byref(self._rect(sr[0] + 10, sr[1], sr[2] - 6, sr[3])),
                        L.DT_LEFT | L.DT_VCENTER | L.DT_SINGLELINE)
            self._button(mem, self._search_btn_rect(), "搜索", "search")
            self._button(mem, self._local_btn_rect(), "选择本地图标...", "local")

            # 图标网格：深色底直接摆图标，图标在上、名称在下；hover 略亮、选中蓝色底
            for idx, (x0, y0, x1, y1) in self._cell_rects():
                value, title = self.filtered[idx]
                is_sel = (value == self.selected)
                is_hov = self.hover and self.hover[0] == "cell" and self.hover[1] == idx
                gx0, gy0, gx1, gy1 = x0 + CELL_GAP, y0 + CELL_GAP, x1 - CELL_GAP, y1 - CELL_GAP
                if is_sel or is_hov:
                    fill = C_CELL_SEL if is_sel else C_CELL_HOVER
                    br = g.CreateSolidBrush(fill)
                    g.SelectObject(mem, br)
                    g.RoundRect(mem, gx0, gy0, gx1, gy1, 8, 8)
                    g.DeleteObject(br)
                # 图标区在格子上方（下方 NAME_H 留给名称），正方形框居中
                iy1 = gy1 - NAME_H
                side = min(ICON_SIDE, gx1 - gx0 - 6, iy1 - gy0 - 4)
                bx = gx0 + (gx1 - gx0 - side) // 2
                by = gy0 + (iy1 - gy0 - side) // 2
                box = self._rect(bx, by, bx + side, by + side)
                # emoji / 字形画在更大的矩形里（中心与 box 重合），避免边缘被裁
                pad = max(8, side // 4)
                draw_rc = self._rect(bx - pad, by - pad,
                                     bx + side + pad, by + side + pad)
                self._draw_icon(mem, box, draw_rc, value)
                # 名称文字：title 去掉开头 emoji/符号，单行居中、过长省略
                label = self._label(title)
                g.SelectObject(mem, self.font_name)
                g.SetTextColor(mem, C_TEXT if is_sel else C_DIM)
                g.DrawTextW(mem, label, -1,
                            ctypes.byref(self._rect(gx0, iy1, gx1, gy1)),
                            L.DT_CENTER | L.DT_VCENTER | L.DT_SINGLELINE | DT_END_ELLIPSIS)

            # 滚动条
            sx0, sy0, sx1, sy1 = self._scr_rect()
            g.FillRect(mem, ctypes.byref(self._rect(sx0, sy0, sx1, sy1)),
                       g.CreateSolidBrush(C_SCR_BG))
            g.SelectObject(mem, self.font_mdl2)
            g.SetTextColor(mem, C_DIM)
            g.DrawTextW(mem, "\uE70E", -1,
                        ctypes.byref(self._rect(sx0, sy0, sx1, sy0 + SCR_ARROW)),
                        L.DT_CENTER | L.DT_VCENTER | L.DT_SINGLELINE)
            g.DrawTextW(mem, "\uE70D", -1,
                        ctypes.byref(self._rect(sx0, sy1 - SCR_ARROW, sx1, sy1)),
                        L.DT_CENTER | L.DT_VCENTER | L.DT_SINGLELINE)
            tx0, ty0, tx1, ty1 = self._thumb_rect()
            br = g.CreateSolidBrush(C_SCR_THUMB)
            g.SelectObject(mem, br)
            g.RoundRect(mem, tx0, ty0, tx1, ty1, 4, 4)
            g.DeleteObject(br)

            # 底部按钮栏（细分隔线 + 左文字链接 + 右主按钮/取消）
            pen = g.CreatePen(0, 1, C_BORDER)
            oldpen = g.SelectObject(mem, pen)
            g.MoveToEx(mem, 0, self.h - FOOTER_H, None)
            g.LineTo(mem, self.w, self.h - FOOTER_H)
            g.SelectObject(mem, oldpen)
            g.DeleteObject(pen)
            fr = self._footer_rects()
            self._button(mem, fr["more"], "加载更多...", "more", link=True)
            self._button(mem, fr["delete"], "删除", "delete", enabled=self._can_delete())
            self._button(mem, fr["cancel"], "取消", "cancel")
            self._button(mem, fr["ok"], "选择(S)", "ok", primary=True)

            # 自绘确认框覆盖层：半透明遮罩 + 居中对话框 + 文案 + 取消/删除按钮。
            # 完全在本窗内绘制，无系统模态循环，关窗点击不会回灌误触。
            if self.confirm:
                self._paint_confirm(mem)

            g.BitBlt(hdc, 0, 0, self.w, self.h, mem, 0, 0, L.SRCCOPY)
        finally:
            g.SelectObject(mem, oldbmp)
            g.DeleteObject(bmp)
            g.DeleteDC(mem)
            u.EndPaint(self.hwnd, ctypes.byref(ps))

    def _paint_confirm(self, mem):
        """画窗口内确认框：遮罩 + 圆角面板 + 标题 + 文案 + 两个按钮。"""
        dlg, cancel, ok = self._confirm_rects()
        x0, y0, x1, y1 = dlg
        failed = self.confirm.get("kind") == "failed"
        # 半透明遮罩：整窗压暗（用已声明的 FillRect，避免未声明 GDI 调用的句柄截断）
        g.FillRect(mem, ctypes.byref(self._rect(0, 0, self.w, self.h)),
                   g.CreateSolidBrush(_rgba(0, 0, 0)))
        # 对话框面板
        panel = g.CreateSolidBrush(C_BG)
        g.SelectObject(mem, panel)
        g.RoundRect(mem, x0, y0, x1, y1, 12, 12)
        g.DeleteObject(panel)
        pen = g.CreatePen(0, 1, C_BORDER)
        oldpen = g.SelectObject(mem, pen)
        g.RoundRect(mem, x0, y0, x1, y1, 12, 12)
        g.SelectObject(mem, oldpen)
        g.DeleteObject(pen)
        # 标题
        g.SelectObject(mem, self.font_name)
        g.SetTextColor(mem, C_TEXT)
        title = "删除图标" if not failed else "删除失败"
        g.DrawTextW(mem, title, -1,
                    ctypes.byref(self._rect(x0 + 22, y0 + 16, x1 - 22, y0 + 48)),
                    L.DT_LEFT | L.DT_VCENTER | L.DT_SINGLELINE)
        # 文案
        msg = ("确定从图标库删除「%s」吗？" % self.confirm.get("title", "该图标")) \
            if not failed else self.confirm.get("title", "删除失败")
        g.SetTextColor(mem, C_DIM)
        g.DrawTextW(mem, msg, -1,
                    ctypes.byref(self._rect(x0 + 22, y0 + 50, x1 - 22, y0 + 100)),
                    L.DT_LEFT | L.DT_VCENTER | L.DT_SINGLELINE)
        # 两个按钮：失败框只有「确定」，删除框有「取消」「删除」
        if failed:
            self._button(mem, ok, "确定", "dlg_ok", primary=True)
        else:
            self._button(mem, cancel, "取消", "dlg_cancel")
            self._button(mem, ok, "删除", "dlg_ok", primary=True)

    # ---------- 命中测试 ----------
    def _in_rect(self, x, y, rc):
        return rc[0] <= x <= rc[2] and rc[1] <= y <= rc[3]

    def _hit(self, x, y):
        # 确认框显示时：只命中它的按钮，其余一律吞掉（点遮罩不放行到底层控件）
        if self.confirm:
            _, cancel, ok = self._confirm_rects()
            failed = self.confirm.get("kind") == "failed"
            if self._in_rect(x, y, ok):
                return ("btn", "dlg_ok")
            if not failed and self._in_rect(x, y, cancel):
                return ("btn", "dlg_cancel")
            return ("dlgmask", None)
        # 搜索框 / 按钮
        if self._in_rect(x, y, self._search_rect()):
            return ("search", None)
        if self._in_rect(x, y, self._search_btn_rect()):
            return ("btn", "search")
        if self._in_rect(x, y, self._local_btn_rect()):
            return ("btn", "local")
        # 底部按钮
        for nm, rc in self._footer_rects().items():
            if self._in_rect(x, y, rc):
                return ("btn", nm)
        # 滚动条
        sx0, sy0, sx1, sy1 = self._scr_rect()
        if self._in_rect(x, y, (sx0, sy0, sx1, sy1)):
            if self._in_rect(x, y, self._thumb_rect()):
                return ("scr", "thumb")
            if y < sy0 + SCR_ARROW:
                return ("scr", "up")
            if y > sy1 - SCR_ARROW:
                return ("scr", "down")
            return ("scr", "page")
        # 图标格
        for idx, rc in self._cell_rects():
            if self._in_rect(x, y, rc):
                return ("cell", idx)
        return None

    # ---------- 行为 ----------
    def _apply_filter(self):
        q = self.query.strip().lower()
        if q:
            self.filtered = [(v, t) for v, t in self.entries
                             if q in t.lower() or q in v.lower()]
        else:
            self.filtered = list(self.entries)
        # 选中项若被过滤掉则清空
        if self.selected is not None and self.selected not in [v for v, _ in self.filtered]:
            self.selected = None
        self.scroll = 0
        self._layout()
        u.InvalidateRect(self.hwnd, None, False)

    def _confirm(self):
        _dbg(">>> DONE=_confirm selected=%r msg=%s toplevel=%s" %
             (self.selected, self.cur_msg, self._top_window()))
        self.result = self.selected
        self.done = True

    def _cancel(self):
        _dbg(">>> DONE=_cancel msg=%s toplevel=%s" %
             (self.cur_msg, self._top_window()))
        self.result = None
        self.done = True

    def _scroll_by(self, rows):
        self.scroll = max(0, min(self.max_scroll, self.scroll + rows))
        u.InvalidateRect(self.hwnd, None, False)

    def _local_icon(self):
        print("[icon_grid] local icon clicked", file=sys.stderr, flush=True)
        flt = "图片文件\0*.png;*.jpg;*.jpeg;*.gif;*.bmp;*.ico\0所有文件\0*.*\0\0"
        # 本窗口是 WS_EX_TOPMOST，会把非置顶的文件对话框盖在后面，看起来像"点了没反应"。
        # 弹出前临时降级为普通窗口，关闭后恢复置顶；owner 传 None（与编辑表单一致）。
        try:
            u.SetWindowPos(self.hwnd, L.HWND_NOTOPMOST, 0, 0, 0, 0,
                           L.SWP_NOMOVE | L.SWP_NOSIZE | L.SWP_NOACTIVATE)
        except Exception:
            pass
        try:
            path = L.pick_file(title="选择图片", flt=flt)
        finally:
            try:
                u.SetWindowPos(self.hwnd, L.HWND_TOPMOST, 0, 0, 0, 0,
                               L.SWP_NOMOVE | L.SWP_NOSIZE | L.SWP_NOACTIVATE)
            except Exception:
                pass
            self.hover = None
            self.pressed = None
        print("[icon_grid] local icon result=%r" % (path,), file=sys.stderr, flush=True)
        if path:
            path = str(path).strip().strip('"')
            # 归档进用户图标库：以后打开图标选择器能直接再选，原图删了也不影响。
            # 归档失败时退回原路径，保证基本功能不受影响。
            if self.local_saver:
                try:
                    saved = self.local_saver(path)
                    if saved:
                        path = saved
                except Exception as e:
                    print("[icon_grid] archive local icon failed: %r" % (e,), file=sys.stderr, flush=True)
            _dbg(">>> DONE=local_icon msg=%s toplevel=%s" %
                 (self.cur_msg, self._top_window()))
            self.result = "img:" + path
            self.done = True

    def _delete_clicked(self):
        """点「删除」：弹出窗口内自绘确认框（无系统模态循环、无消息回灌）。"""
        if not self._can_delete():
            return
        val = self.selected
        title = ""
        for v, t in self.entries:
            if v == val:
                title = self._label(t)
                break
        self.confirm = {"kind": "delete", "val": val, "title": title or "该图标"}
        u.InvalidateRect(self.hwnd, None, False)

    def _arm_lock(self, why):
        """上删除操作锁：清空一切按压/悬停残留，进入「必须干净点击才解锁」状态。
        总开关关闭时（真凶已由 main.py 的逻辑删除修复）不再上锁，选择器保持正常响应。"""
        if not _DELETE_LOCK_ENABLED:
            return
        self.close_lock = True
        self.pending_down = None
        self.swallow_next_dblclk = False
        self.pressed = None
        self.hover = None
        _dbg("LOCK ON (%s) msg=%s toplevel=%s" %
             (why, self.cur_msg, self._top_window()))

    def _confirm_action(self, yes):
        """确认框按钮回调：yes=确定删除；no=取消。删除失败就地显示失败确认框。"""
        c = self.confirm
        if not c:
            return
        if not yes or c.get("kind") != "delete":
            # 取消 / 失败框的「确定」：一律关闭确认框
            self.confirm = None
            self._arm_lock("cancel/failed-ok")   # 上锁：吞掉关闭确认框那一下的重复输入/余波
            u.InvalidateRect(self.hwnd, None, False)
            return
        val = c.get("val")
        self.confirm = None
        try:
            ok = self.deleter(val)
        except Exception as e:
            print("[icon_grid] delete icon failed: %r" % (e,), file=sys.stderr, flush=True)
            ok = False
        if not ok:
            self.confirm = {"kind": "failed", "val": val, "title": "删除失败，请检查文件是否被占用"}
            u.InvalidateRect(self.hwnd, None, False)
            return
        # 删除成功：更新本地 entries / filtered（deleter 已刷新共享的 ICON_PRESETS，
        # 但本窗口持有的是打开时的副本，这里同步移除，做到即时消失）。
        self.entries = [e for e in self.entries if e[0] != val]
        self.filtered = [e for e in self.filtered if e[0] != val]
        if self.selected == val:
            self.selected = None
        # 上锁：后续必须有一次干净的 down+up 才解锁；期间所有关闭动作都被吞。
        self._arm_lock("delete OK val=%r" % (val,))
        self._apply_filter()

    def wndproc(self, hwnd, msg, wparam, lparam):
        # 诊断：记录当前消息签名，关闭时写进日志（只在关键消息上拼字符串，避免开销）
        if msg in (WM_CHAR, L.WM_LBUTTONUP, L.WM_LBUTTONDOWN, L.WM_LBUTTONDBLCLK,
                   L.WM_KEYDOWN, L.WM_CLOSE):
            self.cur_msg = "msg=0x%04X wp=%d lp=%d" % (msg, wparam, lparam)
        if msg == WM_SIZE:
            # 原生窗口可拖动缩放：客户区尺寸变化后重排布局
            cw = lparam & 0xFFFF
            ch = (lparam >> 16) & 0xFFFF
            if cw > 0 and ch > 0 and (cw != self.w or ch != self.h):
                self.w, self.h = cw, ch
                self._layout()
                u.InvalidateRect(hwnd, None, False)
            return 0
        if msg == L.WM_PAINT:
            self._paint()
            return 0
        if msg == L.WM_ERASEBKGND:
            return 1
        if msg == L.WM_MOUSEMOVE:
            x = lparam & 0xFFFF
            y = (lparam >> 16) & 0xFFFF
            if self.drag_thumb:
                _, sy0, _, sy1 = self._scr_rect()
                _, ty0, _, ty1 = self._thumb_rect()
                track_h = max(1, (sy1 - SCR_ARROW) - (sy0 + SCR_ARROW) - (ty1 - ty0))
                delta = y - self.drag_start_y
                step = int(round(delta * self.max_scroll / float(track_h))) if self.max_scroll else 0
                self.scroll = max(0, min(self.max_scroll, self.drag_start_scroll + step))
                u.InvalidateRect(hwnd, None, False)
                return 0
            h = self._hit(x, y)
            if h != self.hover:
                self.hover = h
                u.InvalidateRect(hwnd, None, False)
            return 0
        if msg == L.WM_LBUTTONDOWN:
            x = lparam & 0xFFFF
            y = (lparam >> 16) & 0xFFFF
            h = self._hit(x, y)
            if self.close_lock:
                # 锁定期间：不执行任何按钮动作，只记下这次 down 的落点作为「待解锁手势」。
                # 必须是「down 和随后的 up 落在同一处」才算一次干净点击并解锁——这样
                # 删除那一下的余波（孤立的 up / 双击第二下）无法凑成配对，不会误解锁。
                self.pending_down = h
                return 0
            self.pressed = h
            if not h:
                return 0
            kind, val = h
            if kind == "cell":
                self.selected = self.filtered[val][0]
                u.InvalidateRect(hwnd, None, False)
            elif kind == "scr":
                if val == "up":
                    self._scroll_by(-1)
                elif val == "down":
                    self._scroll_by(1)
                elif val == "page":
                    cy = (y - GRID_Y) // CELL_H
                    self.scroll = max(0, min(self.max_scroll, cy - self.rows // 2))
                    u.InvalidateRect(hwnd, None, False)
                elif val == "thumb":
                    self.drag_thumb = True
                    self.drag_start_y = y
                    self.drag_start_scroll = self.scroll
            return 0
        if msg == L.WM_LBUTTONUP:
            # 操作锁生效期间：吞掉一切 up。删除成功后，触发删除的那次点击的 up
            # 可能还在派发余波，松手抖动/双击第二下都会再次产生 up——这些一旦落到
            # footer「选择」就直接关窗。
            # 唯一解锁条件：之前有一次锁定态下的 down，且本次 up 落在同一处（配成一次
            # 干净点击）。这次 up 仍吞掉——只解锁，不选中、不确认、不触发任何按钮。
            if self.close_lock:
                x = lparam & 0xFFFF
                y = (lparam >> 16) & 0xFFFF
                h2 = self._hit(x, y)
                if self.pending_down is not None and h2 == self.pending_down:
                    self.close_lock = False
                    self.swallow_next_dblclk = True
                    _dbg("UNLOCK via clean click hit=%s (up swallowed)" % (h2,))
                self.pending_down = None
                self.pressed = None
                return 0
            x = lparam & 0xFFFF
            y = (lparam >> 16) & 0xFFFF
            h = self._hit(x, y)
            if self.drag_thumb:
                self.drag_thumb = False
                self.pressed = None
                return 0
            # 用「按下时的命中项」判定点击，而不是 hover：hover 只由 WM_MOUSEMOVE
            # 更新，模态框（文件对话框/确认框）返回后可能滞后，用它会把点击错判到
            # 别的按钮上——尤其是右下角的「取消」，表现为点删除后选择器直接关闭。
            was = self.pressed
            self.pressed = None
            if h and was == h:
                kind, val = h
                if kind == "btn":
                    if val == "dlg_ok":
                        self._confirm_action(True)
                    elif val == "dlg_cancel":
                        self._confirm_action(False)
                    elif val == "search":
                        self._apply_filter()
                    elif val == "local":
                        self._local_icon()
                    elif val == "delete":
                        self._delete_clicked()
                    elif val == "ok":
                        self._confirm()
                    elif val == "cancel":
                        self._cancel()
                    elif val == "more":
                        self.query = ""
                        self._apply_filter()
            u.InvalidateRect(hwnd, None, False)
            return 0
        if msg == L.WM_LBUTTONDBLCLK:
            if self.close_lock:
                return 0   # 删除确认余波：双击第二下不落到图标格触发确认
            if self.swallow_next_dblclk:
                # 解锁手势那一下常是双击的第一下，紧跟的 DBLCLK 是同一串点击的余波；
                # 吞掉它，避免「解锁点击」被系统当成双击而误确认关窗。只吞这一次。
                self.swallow_next_dblclk = False
                _dbg("SWALLOW dblclk (right after unlock)")
                return 0
            x = lparam & 0xFFFF
            y = (lparam >> 16) & 0xFFFF
            h = self._hit(x, y)
            if h and h[0] == "cell":
                self.selected = self.filtered[h[1]][0]
                self._confirm()
            return 0
        if msg == WM_MOUSEWHEEL:
            delta = ctypes.c_short(wparam >> 16).value
            self._scroll_by(-1 if delta > 0 else 1)
            return 0
        if msg == WM_CHAR:
            ch = wparam & 0xFFFF
            if self.confirm:
                # 确认框显示时：回车=确定，ESC=取消（下面单独处理），其它键吞掉
                if ch == L.VK_RETURN:
                    self._confirm_action(True)
                return 0
            if ch == VK_BACK:
                if self.query:
                    self.query = self.query[:-1]
                    self._apply_filter()
            elif ch == L.VK_RETURN:
                # 删除确认刚结束时，回车的重复消息（按住连发/多敲一下）会落到这里，
                # 把整个选择器确认退出。操作锁生效期间吞掉，搜索框输入其它字符不受影响。
                if self.close_lock:
                    _dbg("SWALLOW return (locked) msg=%s" % self.cur_msg)
                    return 0
                self._confirm()
            elif ch == 0:  # IME 合成的 WM_CHAR 高位是 Unicode，低位为 0
                self.query += chr((wparam >> 8) & 0xFFFF)
                self._apply_filter()
            elif ch >= 32:
                self.query += chr(ch)
                self._apply_filter()
            return 0
        if msg == WM_IME_CHAR:
            # 确认框显示时吞掉输入法字符
            if self.confirm:
                return 0
            # 中文输入法逐字上屏：wparam 低字节可能拆成两个 DBCS 字节，
            # 但现代 IME 一般直接给 Unicode；统一按 (wparam & 0xFFFF) 处理。
            ch = wparam & 0xFFFF
            if ch >= 32:
                self.query += chr(ch)
                self._apply_filter()
            return 0
        if msg == L.WM_KEYDOWN and wparam == L.VK_ESCAPE:
            if self.confirm:
                self._confirm_action(False)   # ESC 只关确认框，不关选择器
            elif self.close_lock:
                _dbg("SWALLOW esc (locked) msg=%s" % self.cur_msg)
                return 0                      # 删除余波里的 ESC 不关选择器
            else:
                _dbg("CANCEL by ESC msg=%s toplevel=%s" % (self.cur_msg, self._top_window()))
                self._cancel()
            return 0
        if msg == L.WM_SETCURSOR:
            # 客户区（HTCLIENT=1）统一箭头；标题栏/边框交给系统画调整大小光标
            if (lparam & 0xFFFF) == 1:
                u.SetCursor(u.LoadCursorW(None, ctypes.cast(L.IDC_ARROW, wintypes.LPCWSTR)))
                return 1
            return u.DefWindowProcW(hwnd, msg, wparam, lparam)
        if msg == L.WM_CLOSE:
            if self.close_lock:
                _dbg("SWALLOW WM_CLOSE (locked) msg=%s" % self.cur_msg)
                return 0   # 删除余波期间不响应关闭
            self._cancel()
            return 0
        return u.DefWindowProcW(hwnd, msg, wparam, lparam)


def _winshun_icon():
    """提取 Win顺 主程序的应用图标（彩色方块 logo），进程内缓存复用。

    优先从 PATH 里的 <安装目录>\\bin 反推 WinShun.exe；找不到就返回 None，
    此时窗口保留系统默认图标，不影响功能。
    """
    global _WS_ICON
    if _WS_ICON is not None:
        return _WS_ICON
    exe = None
    for part in os.environ.get("PATH", "").split(os.pathsep):
        if not part:
            continue
        norm = part.replace("/", "\\").rstrip("\\")
        if norm.lower().endswith("\\bin") and "winshun" in norm.lower():
            cand = os.path.join(os.path.dirname(norm), "WinShun.exe")
            if os.path.isfile(cand):
                exe = cand
                break
    if not exe:
        _WS_ICON = 0   # 0 表示找不到，缓存避免每次都扫 PATH
        return None
    try:
        sh = ctypes.windll.shell32
        sh.ExtractIconW.argtypes = [wintypes.HINSTANCE, wintypes.LPCWSTR, wintypes.UINT]
        sh.ExtractIconW.restype = wintypes.HICON
        hicon = sh.ExtractIconW(None, exe, 0)
        _WS_ICON = int(hicon) if hicon else 0
    except Exception:
        _WS_ICON = 0
    return _WS_ICON or None


def pick_icon(entries, current="", alpha=92, local_saver=None, deleter=None):
    """模态弹出图标选择器。

    entries: [(icon_value, display_title), ...]
    local_saver: 可选回调，选「选择本地图标...」时把图片路径归档进用户图标库，
                 返回副本绝对路径（失败返回空串）。
    deleter: 可选回调，点「删除」时删除选中的图标，返回是否成功。
    返回选中的 icon 值（如 ic:🌐 / img:C:\\... / ph:folder）；取消返回 None。
    """
    if not entries:
        return None
    if not _PICK_LOCK.acquire(blocking=False):
        return None   # 已有一个图标选择器窗在显示，忽略重复点击
    try:
        # 本选择器跑在独立后台线程，DPI 感知只作用于当前线程。
        # 面板线程已设 PMv2，但那不影响这里；若本线程不设，在高缩放屏上
        # 宿主进程默认感知会让整窗被系统位图放大（界面变大、发虚）。
        # 建模前先声明 PMv2，与面板、菜单的感知保持一致。
        try:
            ctx = getattr(L, "DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2", None)
            if ctx is not None and hasattr(u, "SetThreadDpiAwarenessContext"):
                u.SetThreadDpiAwarenessContext(ctx)
        except Exception:
            pass
        return _pick_icon(entries, current, alpha, local_saver, deleter)
    finally:
        _PICK_LOCK.release()


def _pick_icon(entries, current="", alpha=92, local_saver=None, deleter=None):
    """实际弹窗逻辑（调用方已持有 _PICK_LOCK）。alpha 为 0-100 百分比，内部换算成 Win32 的 0-255。"""
    global _CLASS_OK, _STATE
    L._init_gdiplus()
    p = _Picker(entries, current, L._alpha255(alpha), local_saver, deleter)

    # 复用模块级 _WNDPROC_REF（窗口类只注册一次，函数指针必须全程稳定）
    if not _CLASS_OK:
        wc = L.WNDCLASSW()
        wc.style = L.CS_HREDRAW | L.CS_VREDRAW
        wc.lpfnWndProc = _WNDPROC_REF
        wc.hInstance = k.GetModuleHandleW(None)
        wc.hCursor = u.LoadCursorW(None, ctypes.cast(L.IDC_ARROW, wintypes.LPCWSTR))
        wc.hbrBackground = None
        wc.lpszClassName = _CLASS
        atom = u.RegisterClassW(ctypes.byref(wc))
        _CLASS_OK = bool(atom) or ctypes.get_last_error() == 1410  # ERROR_CLASS_ALREADY_EXISTS

    # 系统原生窗口：标题栏/边框（─ □ ✕）由 Win顺/系统绘制，与客户区风格一致。
    # 用 AdjustWindowRectEx 由客户区尺寸反推外框尺寸，保证客户区正好是 p.w x p.h。
    try:
        u.AdjustWindowRectEx.argtypes = [ctypes.c_void_p, wintypes.DWORD,
                                         wintypes.BOOL, wintypes.DWORD]
        u.AdjustWindowRectEx.restype = wintypes.BOOL
    except Exception:
        pass
    rc = L._rect(0, 0, p.w, p.h)
    u.AdjustWindowRectEx(ctypes.byref(rc), WS_OVERLAPPEDWINDOW, False, 0)
    ww, wh = rc.right - rc.left, rc.bottom - rc.top
    sw, sh = L.screen_size()
    x = max(0, (sw - ww) // 2)
    y = max(0, (sh - wh) // 2)
    p._make_fonts()
    _STATE = p
    # 隐藏的 owner 窗口：Windows 规则是「有 owner 的顶层窗口不进任务栏、也不进 Alt+Tab」，
    # 但窗口自身仍是 WS_OVERLAPPEDWINDOW，原生标题栏和图标原样保留。
    # 用系统 Static 类 + WS_EX_TOOLWINDOW，不 ShowWindow（保持隐藏、不参与消息分发）。
    # 不能用 picker 自己的 _CLASS 当 owner——那会让 owner 的消息误入 picker 的 wndproc。
    owner = u.CreateWindowExW(
        L.WS_EX_TOOLWINDOW, "Static", "", L.WS_POPUP,
        0, 0, 0, 0, None, None, k.GetModuleHandleW(None), None)
    hwnd = u.CreateWindowExW(
        L.WS_EX_TOPMOST,
        _CLASS, "选择已上传的图标", WS_OVERLAPPEDWINDOW, x, y, ww, wh,
        owner, None, k.GetModuleHandleW(None), None)   # owner 传隐藏窗，避开任务栏
    if not hwnd:
        _STATE = None
        if owner:
            u.DestroyWindow(owner)
        return None
    p.hwnd = hwnd
    # 标题栏图标用 Win顺 主程序的应用图标（与脚本表单标题栏那颗彩色方块一致）。
    # 小图标给标题栏，大图标给 Alt+Tab；句柄进程内缓存，不随窗口销毁。
    hi = _winshun_icon()
    if hi:
        try:
            u.SendMessageW(hwnd, WM_SETICON, ICON_SMALL, hi)
            u.SendMessageW(hwnd, WM_SETICON, ICON_BIG, hi)
        except Exception:
            pass
    # 标题栏跟随 Win顺 深色主题（与脚本表单一致），而不是系统浅色标题栏。
    try:
        dark = ctypes.c_int(1)
        L.dwmapi.DwmSetWindowAttribute(
            hwnd, L.DWMWA_USE_IMMERSIVE_DARK_MODE,
            ctypes.byref(dark), ctypes.sizeof(dark))
    except Exception:
        pass
    u.ShowWindow(hwnd, L.SW_SHOW)
    u.UpdateWindow(hwnd)
    # 不在后台线程抢前台：Windows 前台锁会让后台线程的 SetForegroundWindow 抢不到前台，
    # 焦点在picker与宿主之间反复得失，标题栏就一格一格明暗跳（闪烁）。
    # 窗口靠 WS_EX_TOPMOST 置顶显示，用户点一下窗口即可拿到焦点、搜索框正常输入。
    try:
        u.SetFocus(hwnd)
    except Exception:
        pass
    # 不用 SetCapture：选择器窗在后台线程，跨线程捕获会让鼠标光标卡在 busy（转圈）。
    # 窗口是 WS_EX_TOPMOST，点击/移动本就能收到；关闭时再显式恢复箭头光标。

    msg = L.MSG()
    try:
        while not p.done:
            if u.PeekMessageW(ctypes.byref(msg), None, 0, 0, L.PM_REMOVE):
                if msg.message == L.WM_QUIT:
                    # 终极守卫①：删除操作锁未解除时，WM_QUIT 也不许结束模态循环。
                    # 这是之前完全缺失的一层：关窗若从这条路径发生，wndproc 里补多少个
                    # close_lock 分支都拦不到，正是「反复改、反复自动关」的根因。
                    if p.close_lock:
                        _dbg("SWALLOW WM_QUIT at loop level (delete lock on)")
                        continue
                    break
                u.TranslateMessage(ctypes.byref(msg))
                u.DispatchMessageW(ctypes.byref(msg))
                # 终极守卫②：任何路径（_confirm/_cancel/双击/回车/甚至直接置 done）
                # 只要在删除锁未解除时把 done 置 True，一律撤销并清空结果。
                # 这样无论关窗消息从哪里来，删除后的余波期都不可能关掉选择器。
                if p.done and p.close_lock:
                    _dbg("REVOKE done at loop level (delete lock on) msg=%s" % p.cur_msg)
                    p.done = False
                    p.result = None
            else:
                time.sleep(0.004)
    finally:
        # 恢复默认箭头光标：进程退出模态循环后，宿主可能仍处于 busy 光标状态，
        # 不主动恢复就会一直转圈（SetCursor 是每线程状态，必须在当前后台线程设）。
        try:
            u.SetCursor(u.LoadCursorW(None, ctypes.cast(L.IDC_ARROW, wintypes.LPCWSTR)))
        except Exception:
            pass
        if u.IsWindow(hwnd):
            u.DestroyWindow(hwnd)
        # 隐藏 owner 随 picker 一起销毁（owner 先于 picker 创建、后于 picker 销毁）
        if owner and u.IsWindow(owner):
            u.DestroyWindow(owner)
        # 让鼠标下方的宿主窗口重新走一遍 WM_SETCURSOR，清掉残留的 busy 光标
        _reset_cursor_under_mouse()
        for f in (p.font_name, p.font_mdl2, p.font_emoji):
            if f:
                try:
                    g.DeleteObject(f)
                except Exception:
                    pass
        _STATE = None
    return p.result
