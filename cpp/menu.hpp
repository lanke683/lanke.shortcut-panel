// Stage 3: self-drawn context menu + folder / favorites cascading popups.
// Included at the end of launcher.hpp (Launcher is fully defined there).
#pragma once
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <unordered_set>
#include <vector>

namespace sp {

const char* g_menu_stage = "init";

struct MenuItem {
    std::string kind = "item"; // "item" | "sep" | "popup" | "more"
    std::string label;
    int id = 0;
    int src = -1; // 视图项在 MenuWin::all_items 中的下标（滚动视图用）
    bool checked = false;
    bool enabled = true;
    bool back = false;
    bool folder = false;
    bool dir_loaded = false;
    Json icon_item = Json::null();
    Json run = Json::null();
    std::string dir_path;
    std::vector<MenuItem> children;
};

struct MenuWin {
    HWND hwnd = nullptr;
    std::vector<MenuItem> items;     // 当前可见视图
    std::vector<MenuItem> all_items; // 文件夹弹层的完整列表
    std::vector<Rect> rects;
    int w = 0, h = 0, x = 0, y = 0, gutter = 0, hot = -1;
    MenuWin* parent = nullptr;
    int open_item = -1;
    bool folder = false;
    bool scrollable = false;
    int loaded = 0;      // 已分批加载的条目数
    int total = 0;       // all_items.size()
    int view_begin = 0;  // 当前视图首行在 all_items 中的下标
    int view_rows = 0;   // 一屏可显示的文件行数
    int scroll = 0;      // 期望的滚动首行（sync 时夹取）
    // 持久双缓冲：避免每次悬停/图标补载都新建整窗位图并整窗 BitBlt 造成闪烁
    HDC mem_dc = nullptr;
    HBITMAP mem_bm = nullptr;
    int mem_w = 0, mem_h = 0;
};

class MenuEngine {
public:
    explicit MenuEngine(Launcher& L) : L_(L) { g_menu_engine_ = this; }
    ~MenuEngine() { close_all(); drop_menu_res(); if (g_menu_engine_ == this) g_menu_engine_ = nullptr; }

    bool busy() const { return busy_; }

    void drop_menu_res() {
        if (font_) DeleteObject(font_);
        if (glyph_font_) DeleteObject(glyph_font_);
        if (emoji_font_) DeleteObject(emoji_font_);
        font_ = nullptr; glyph_font_ = nullptr; emoji_font_ = nullptr;
    }

    // ---------- resource ----------
    void ensure_res() {
        if (font_) return;
        int dpi = window_dpi(L_.hwnd_.load());
        scale_ = std::max(0.6, dpi / 96.0);
        gutter_ = (int)std::lround(28 * scale_);
        pad_r_ = (int)std::lround(15 * scale_);
        arrow_ = (int)std::lround(20 * scale_);
        font_ = CreateFontW(-(int)std::lround(12.5 * scale_), 0, 0, 0, 400, 0, 0, 0,
                            1, 0, 0, 5, 0, L"Microsoft YaHei UI");
        glyph_font_ = CreateFontW(-(int)std::lround(16 * scale_), 0, 0, 0, 400, 0, 0, 0,
                                  1, 0, 0, 0, 0, L"Segoe MDL2 Assets");
        emoji_font_ = CreateFontW(-(int)std::lround(16 * scale_), 0, 0, 0, 400, 0, 0, 0,
                                  1, 0, 0, 0, 0, L"Segoe UI Emoji");
        HDC dc = CreateCompatibleDC(nullptr);
        HGDIOBJ old = SelectObject(dc, font_);
        SIZE sz = { 0, 0 };
        GetTextExtentPoint32W(dc, L"\u6377\u5f84Ag", 5, &sz);
        SelectObject(dc, old);
        DeleteDC(dc);
        int th = sz.cy ? (int)sz.cy : (int)std::lround(17 * scale_);
        row_h_ = std::max((int)std::lround(28 * scale_), th + (int)std::lround(11 * scale_));
        row_h_icon_ = (int)std::lround(22 * scale_);
        row_h_folder_ = std::max(row_h_icon_, (int)std::lround(26 * scale_));
        icon_size_ = (int)std::lround(16 * scale_);
        sep_h_ = std::max(3, (int)std::lround(9 * scale_));
        if (!br_bg_) br_bg_ = CreateSolidBrush(C_MENU_BG);
        if (!br_hot_) br_hot_ = CreateSolidBrush(C_MENU_HOT);
        if (!pen_sep_) pen_sep_ = CreatePen(PS_SOLID, 1, C_MENU_SEP);
        // 宿主 Look.qml 中性色：track 白 6%，ink3 #8C8C96@60%，ink2 #B6B6BF，ink #F2F2F5
        if (!br_sb_track_)  br_sb_track_  = CreateSolidBrush(sp_rgb(44, 44, 47));
        if (!br_sb_rest_)   br_sb_rest_   = CreateSolidBrush(sp_rgb(96, 96, 104));
        if (!br_sb_active_) br_sb_active_ = CreateSolidBrush(sp_rgb(102, 102, 109));
        if (!br_sb_hover_)  br_sb_hover_  = CreateSolidBrush(sp_rgb(182, 182, 191));
        if (!br_sb_press_)  br_sb_press_  = CreateSolidBrush(sp_rgb(242, 242, 245));
    }

    int measure_text(const std::wstring& text) const {
        HDC dc = CreateCompatibleDC(nullptr);
        HGDIOBJ old = SelectObject(dc, font_);
        SIZE sz = { 0, 0 };
        GetTextExtentPoint32W(dc, text.c_str(), (int)text.size(), &sz);
        SelectObject(dc, old);
        DeleteDC(dc);
        return (int)sz.cx;
    }

    void register_class() {
        if (class_ok_) return;
        WNDCLASSW wc;
        ZeroMemory(&wc, sizeof(wc));
        wc.style = CS_DBLCLKS;
        wc.lpfnWndProc = &MenuEngine::menu_wndproc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, (LPCWSTR)IDC_ARROW);
        wc.hbrBackground = nullptr;
        wc.lpszClassName = L"LankeShortcutMenuWin";
        class_ok_ = RegisterClassW(&wc) != 0 || GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
    }

    // ---------- layout / window ----------
    void layout(const std::vector<MenuItem>& items, int& W, int& H,
                std::vector<Rect>& rects, int& vpad, int& gutter) {
        bool has_sub = false, has_icon = false;
        for (const auto& it : items) {
            if (it.kind == "popup") has_sub = true;
            if (it.icon_item.is_object()) has_icon = true;
        }
        gutter = has_icon ? (int)std::lround(40 * scale_) : gutter_;
        int maxw = 0;
        for (const auto& it : items) {
            if (it.kind == "sep") continue;
            maxw = std::max(maxw, measure_text(utf8_to_wide(it.label)));
        }
        // 与 folder 弹层统一宽度上限：超长文件名用省略号截断，不会把子菜单撑到放不下而被挤到屏幕另一边
        int cap_w = (int)std::lround(320 * scale_);
        maxw = std::min(maxw, cap_w - gutter - pad_r_ - arrow_);
        W = gutter + maxw + pad_r_ + (has_sub ? arrow_ : 0);
        W = std::max(W, (int)std::lround(108 * scale_));
        W = std::min(W, cap_w);
        vpad = (int)std::lround(4 * scale_);
        rects.clear();
        int y = vpad;
        for (const auto& it : items) {
            int hh = it.kind == "sep" ? sep_h_ : (it.icon_item.is_object() ? row_h_icon_ : row_h_);
            rects.push_back({ 0, y, W, y + hh });
            y += hh;
        }
        H = y + vpad;
    }

    // 级联弹层定位：保证子层与父层不重叠（重叠会让鼠标命中错层、旧子层被反复开关重建）。
    // 优先父层右侧，放不下则左侧；两侧都放不下时把整条父链左移腾出右侧空间。
    // prefer_left 用于保持子层原侧，避免 sync_folder_view 时左右来回跳。
    void place_sub_window(MenuWin* parent, int sub_w, int& sub_x, bool prefer_left = false) {
        if (!parent) return;
        Rect mon, work;
        if (!work_area_point(parent->x, parent->y, mon, work)) work_area(nullptr, mon, work);
        int right = parent->x + parent->w - 1;
        int left = parent->x - sub_w + 1;
        if (prefer_left && left >= work.l + 2) { sub_x = left; return; }
        if (right + sub_w <= work.r - 2) { sub_x = right; return; }
        if (left >= work.l + 2) { sub_x = left; return; }
        int need = right + sub_w - (work.r - 2);
        int avail = parent->x - (work.l + 2);
        int shift = std::min(need, avail);
        if (shift > 0) {
            for (auto& mm : menus_) {
                mm->x -= shift;
                if (IsWindow(mm->hwnd))
                    SetWindowPos(mm->hwnd, nullptr, mm->x, mm->y, 0, 0,
                                 SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            }
            sub_x = parent->x + parent->w - 1;
        } else {
            sub_x = std::max(work.l + 2, std::min(right, work.r - sub_w - 2));
        }
    }

    MenuWin* open_menu_window(std::vector<MenuItem> items, int x, int y,
                              MenuWin* parent = nullptr, int parent_item = -1) {
        g_menu_stage = "open_menu_window";
        ensure_res();
        register_class();
        int W = 0, H = 0, vpad = 0, gutter = 0;
        std::vector<Rect> rects;
        layout(items, W, H, rects, vpad, gutter);
        Rect mon, work;
        // 级联层统一按父层所在显示器计算工作区，避免跨屏夹取后叠回父层上
        if (!work_area_point(parent ? parent->x : x, parent ? parent->y : y, mon, work))
            work_area(nullptr, mon, work);
        // 文件夹可能有 200 项，高度接近 9000px：夹到工作区高度，只保留可见行，
        // 避免出现巨型内存位图与全量 200 次图标加载。
        int max_h = std::max(120, work.b - work.t - 4);
        if (H > max_h) {
            std::vector<MenuItem> vis = items;
            int keep = 0, yy = vpad;
            for (size_t i = 0; i < rects.size(); ++i) {
                int hh = rects[i].b - rects[i].t;
                if (yy + hh + vpad > max_h) break;
                yy += hh; ++keep;
            }
            vis.resize(keep);
            rects.resize(keep);
            items = vis;
            H = yy + vpad;
        }
        if (!parent) {
            x = std::max(work.l + 2, std::min(x, work.r - W - 2));
            y = std::max(work.t + 2, std::min(y, work.b - H - 2));
        } else {
            place_sub_window(parent, W, x, x < parent->x);
            if (y + H > work.b - 2) y = std::max(work.t + 2, work.b - H - 2);
            y = std::max(work.t + 2, y);
        }
        HWND h = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_TOPMOST,
                                 L"LankeShortcutMenuWin", L"", WS_POPUP,
                                 x, y, W, H, L_.hwnd_.load(), nullptr,
                                 GetModuleHandleW(nullptr), nullptr);
        if (!h) return nullptr;
        int r = std::max(4, (int)std::lround(8 * scale_));
        HRGN hrgn = CreateRoundRectRgn(0, 0, W + 1, H + 1, r, r);
        if (hrgn) SetWindowRgn(h, hrgn, TRUE);
        SetLayeredWindowAttributes(h, 0, 255, LWA_ALPHA);
        int item_count = (int)items.size();
        std::unique_ptr<MenuWin> m(new MenuWin());
        m->hwnd = h; m->items = std::move(items); m->rects = std::move(rects);
        m->w = W; m->h = H; m->x = x; m->y = y; m->gutter = gutter;
        m->parent = parent; m->open_item = parent_item;
        MenuWin* raw = m.get();
        menus_.push_back(std::move(m));
        ShowWindow(h, SW_SHOW);
        // 不在创建期同步 WM_PAINT：图标预取放到消息循环空闲时做，避免 Shell 扩展卡住窗口
        InvalidateRect(h, nullptr, FALSE);
        SetCapture(h);
        SetForegroundWindow(h);
        SetFocus(h);
        SetTimer(h, 9, 20, nullptr);
        RpcHost::debug("[cpp-menu] open items=" + std::to_string(item_count) +
                       " " + std::to_string(x) + "," + std::to_string(y) +
                       " " + std::to_string(W) + "x" + std::to_string(H) +
                       " parent=" + std::to_string(parent ? 1 : 0) +
                       " t=" + std::to_string(Launcher::now_sec()));
        return raw;
    }

    // ---------- folder popup: 22 rows + host-style scroll locator ----------
    // 与宿主 ListScrollBar 一致：静止 3px 细胶囊，靠近/滚轮时变宽，悬停与拖动变色
    int folder_cap_h() const {
        int vpad = (int)std::lround(4 * scale_);
        return vpad * 2 + 22 * row_h_folder_;
    }
    int sb_rest_w() const { return std::max(3, (int)std::lround(3 * scale_)); }
    int sb_active_w() const { return std::max(8, (int)std::lround(9 * scale_)); }
    int sb_margin() const { return std::max(2, (int)std::lround(2 * scale_)); }
    int sb_reserve_w() const { return sb_active_w() + sb_margin(); }
    int folder_view_rows(int x, int y) const {
        Rect mon, work;
        if (!work_area_point(x, y, mon, work)) work_area(nullptr, mon, work);
        int max_h = std::min(work.b - work.t - 4, folder_cap_h());
        int vpad = (int)std::lround(4 * scale_);
        return std::max(1, (max_h - vpad * 2) / row_h_folder_);
    }
    bool has_scrollbar(const MenuWin* m) const {
        return m && m->scrollable && m->total > m->view_rows;
    }
    Rect sb_track_rect(const MenuWin* m) const {
        int vpad = (int)std::lround(4 * scale_);
        int margin = sb_margin(), sw = sb_active_w();
        return { m->w - sw - margin, vpad, m->w - margin, m->h - vpad };
    }
    Rect sb_bar_rect(const MenuWin* m, bool active) const {
        Rect tr = sb_track_rect(m);
        int w = active ? sb_active_w() : sb_rest_w();
        int cx = (tr.l + tr.r) / 2;
        return { cx - w / 2, tr.t, cx - w / 2 + w, tr.b };
    }
    bool sb_active(const MenuWin* m) const {
        if (!has_scrollbar(m)) return false;
        if (sb_drag_ == m || Launcher::now_sec() < sb_active_until_) return true;
        POINT p; GetCursorPos(&p);
        int zone = sb_reserve_w() + (int)std::lround(24 * scale_);
        int pad = (int)std::lround(8 * scale_);
        return p.x >= m->x + m->w - zone && p.x <= m->x + m->w + pad &&
               p.y >= m->y - pad && p.y <= m->y + m->h + pad;
    }
    bool sb_hovered(const MenuWin* m, bool active) const {
        if (!has_scrollbar(m)) return false;
        POINT p; GetCursorPos(&p);
        Rect th = sb_thumb_rect(m, active);
        int tol = (int)std::lround(4 * scale_);
        int lx = p.x - m->x, ly = p.y - m->y;
        return th.l - tol <= lx && lx <= th.r + tol && th.t <= ly && ly <= th.b;
    }
    Rect sb_thumb_rect(const MenuWin* m, bool active) const {
        Rect tr = sb_track_rect(m);
        int th = std::max(1, tr.b - tr.t);
        int rows = std::max(1, std::min(m->view_rows, m->total));
        int min_extent = std::max(sb_active_w(), (int)std::lround(24 * scale_));
        int thumb_h = std::max(min_extent,
                               (int)(th * rows / (double)std::max(1, m->total)));
        thumb_h = std::min(th, thumb_h);
        int max_pos = std::max(0, th - thumb_h);
        int max_top = std::max(0, m->total - rows);
        int pos = max_top <= 0 ? 0 : (int)(max_pos * m->view_begin / (double)max_top);
        pos = std::max(0, std::min(max_pos, pos));
        Rect bar = sb_bar_rect(m, active);
        return { bar.l, tr.t + pos, bar.r, tr.t + pos + thumb_h };
    }
    void sb_scroll_from_y(MenuWin* m, int screen_y) {
        Rect tr = sb_track_rect(m);
        Rect th = sb_thumb_rect(m, true);
        int max_pos = std::max(0, (tr.b - tr.t) - (th.b - th.t));
        int local_y = screen_y - m->y;
        int pos = std::max(0, std::min(max_pos, local_y - sb_grab_off_ - tr.t));
        int max_top = std::max(0, m->total - m->view_rows);
        m->scroll = max_pos <= 0 ? 0
            : (int)std::lround(max_top * pos / (double)max_pos);
        sync_folder_view(m);
    }

    static std::vector<MenuItem> build_folder_view(const std::vector<MenuItem>& all,
                                                   int loaded, int begin, int rows) {
        std::vector<MenuItem> vis;
        int n = std::min(loaded, (int)all.size());
        begin = std::max(0, std::min(begin, std::max(0, n - rows)));
        for (int i = begin; i < std::min(n, begin + rows); ++i) {
            MenuItem it = all[i];
            it.src = i;
            vis.push_back(it);
        }
        return vis;
    }

    void sync_folder_view(MenuWin* m, int focus_src = -2) {
        if (!m || !m->scrollable) return;
        // 滚动会改变视图索引，先收起该菜单下面的级联子菜单避免错位
        for (const auto& p : menus_)
            if (p.get() == m && menus_.back().get() != m) { close_after(m); break; }
        ensure_res();
        int vpad = (int)std::lround(4 * scale_);
        int rows = folder_view_rows(m->x, m->y);
        m->view_rows = rows;
        int n = std::min(m->loaded, m->total);
        int begin = std::max(0, std::min(m->scroll, std::max(0, n - rows)));
        int old_src = focus_src >= -1 ? focus_src
            : ((m->hot >= 0 && m->hot < (int)m->items.size()) ? m->items[m->hot].src : -1);
        std::vector<MenuItem> vis = build_folder_view(m->all_items, n, begin, rows);

        Rect mon, work;
        if (!work_area_point(m->parent ? m->parent->x : m->x,
                             m->parent ? m->parent->y : m->y, mon, work))
            work_area(nullptr, mon, work);
        int W = std::min((int)std::lround(320 * scale_), std::max(120, work.r - work.l - 4));
        int H = std::min(vpad * 2 + (int)vis.size() * row_h_folder_,
                         std::min(work.b - work.t - 4, folder_cap_h()));
        int nx = m->x, ny = m->y;
        // 初始 layout 可能按较宽尺寸把窗口夹到边上；收窄后按父弹层重新对齐且不重叠
        if (m->parent) {
            bool prefer_left = m->x < m->parent->x;
            place_sub_window(m->parent, W, nx, prefer_left);
        } else if (nx + W > work.r - 2) nx = std::max(work.l + 2, work.r - W - 2);
        if (ny + H > work.b - 2) ny = std::max(work.t + 2, work.b - H - 2);
        if (nx != m->x || ny != m->y || W != m->w || H != m->h)
            SetWindowPos(m->hwnd, nullptr, nx, ny, W, H, SWP_NOZORDER | SWP_NOACTIVATE);
        int r = std::max(4, (int)std::lround(8 * scale_));
        HRGN hrgn = CreateRoundRectRgn(0, 0, W + 1, H + 1, r, r);
        if (hrgn) SetWindowRgn(m->hwnd, hrgn, TRUE);

        bool sb = has_scrollbar(m);
        int right = sb ? sb_track_rect(m).l - (int)std::lround(2 * scale_) : W;
        std::vector<Rect> rects;
        int y = vpad;
        for (size_t i = 0; i < vis.size(); ++i) {
            rects.push_back({ 0, y, right, y + row_h_folder_ });
            y += row_h_folder_;
        }
        m->items = std::move(vis);
        m->rects = std::move(rects);
        m->w = W; m->h = H; m->x = nx; m->y = ny;
        m->gutter = (int)std::lround(28 * scale_);
        m->view_begin = begin;
        m->scroll = begin;
        m->hot = -1;
        if (old_src >= begin && old_src < begin + (int)m->items.size()) {
            int nh = old_src - begin;
            if (m->items[nh].kind != "sep" && m->items[nh].enabled) m->hot = nh;
        }
        InvalidateRect(m->hwnd, nullptr, FALSE);
    }

    MenuWin* open_folder_window(std::vector<MenuItem> all, int x, int y,
                                MenuWin* parent = nullptr, int parent_item = -1) {
        g_menu_stage = "open_folder_window";
        ensure_res();
        register_class();
        int rows = folder_view_rows(x, y);
        int load = (int)all.size();
        std::vector<MenuItem> vis = build_folder_view(all, load, 0, rows);
        MenuWin* raw = open_menu_window(std::move(vis), x, y, parent, parent_item);
        if (!raw) return nullptr;
        raw->scrollable = true;
        raw->folder = true;
        raw->all_items = std::move(all);
        raw->total = (int)raw->all_items.size();
        raw->loaded = load;
        raw->view_rows = rows;
        raw->view_begin = 0;
        raw->scroll = 0;
        sync_folder_view(raw);
        return raw;
    }

    // ---------- directory enumeration (lazy cascade) ----------
    static bool ci_less(const std::wstring& a, const std::wstring& b) {
        return _wcsicmp(a.c_str(), b.c_str()) < 0;
    }

    std::vector<MenuItem> dir_children(const std::wstring& path) {
        g_menu_stage = "dir_children";
        std::vector<MenuItem> rows;
        std::vector<std::pair<std::wstring, bool>> dirs, files;
        WIN32_FIND_DATAW fd;
        std::wstring pattern = path;
        if (!pattern.empty() && pattern.back() != L'\\' && pattern.back() != L'/') pattern += L"\\";
        pattern += L"*";
        HANDLE hf = FindFirstFileW(pattern.c_str(), &fd);
        if (hf == INVALID_HANDLE_VALUE) return rows;
        do {
            std::wstring name = fd.cFileName;
            if (name == L"." || name == L"..") continue;
            bool is_dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            (is_dir ? dirs : files).push_back({ name, is_dir });
        } while (FindNextFileW(hf, &fd));
        FindClose(hf);
        std::sort(dirs.begin(), dirs.end(), [](const auto& a, const auto& b) { return ci_less(a.first, b.first); });
        std::sort(files.begin(), files.end(), [](const auto& a, const auto& b) { return ci_less(a.first, b.first); });
        std::vector<std::pair<std::wstring, bool>> entries = dirs;
        entries.insert(entries.end(), files.begin(), files.end());
        for (size_t i = 0; i < entries.size() && i < 5000; ++i) {
            bool is_dir = entries[i].second;
            std::wstring full = join_path(path, entries[i].first);
            MenuItem it;
            it.kind = is_dir ? "popup" : "item";
            it.label = wide_to_utf8(entries[i].first);
            it.enabled = true;
            Json ii = Json::object();
            ii["iconPath"] = Json::string(wide_to_utf8(full));
            ii["icon"] = Json::string(is_dir ? "ph:folder" : "ph:file");
            it.icon_item = ii;
            if (!is_dir) {
                Json run = Json::object();
                run["kind"] = Json::string("shell");
                run["value"] = Json::string(wide_to_utf8(full));
                run["name"] = Json::string(it.label);
                it.run = run;
            } else {
                it.dir_path = wide_to_utf8(full);
            }
            rows.push_back(it);
        }
        if (rows.empty()) {
            MenuItem it;
            it.kind = "item"; it.label = "\uff08\u7a7a\u6587\u4ef6\u5939\uff09"; it.enabled = false;
            rows.push_back(it);
        }
        return rows;
    }

    // 复用已有子层窗口原地换内容：鼠标在父层文件夹行之间移动时，
    // 不再 DestroyWindow + CreateWindowEx（窗口从无到有是闪烁的直接来源）。
    void update_sub(MenuWin* m, MenuWin* parent, int idx) {
        if (!m || !parent || !IsWindow(m->hwnd) || idx < 0 || idx >= (int)parent->items.size()) return;
        MenuItem& it = parent->items[idx];
        if (it.kind != "popup") return;
        if (!it.dir_path.empty() && !it.dir_loaded) {
            MenuItem* src = &it;
            if (parent->scrollable) {
                int si = parent->view_begin + idx;
                if (si >= 0 && si < (int)parent->all_items.size()) src = &parent->all_items[si];
            }
            src->children = dir_children(utf8_to_wide(src->dir_path));
            src->dir_loaded = true;
            it.children = src->children;
            it.dir_loaded = true;
        }
        if (it.children.empty()) return;
        close_after(m); // 只关掉该子层下的孙层，保留该子层窗口本身
        m->parent = parent;
        m->open_item = idx;
        m->hot = -1;
        m->scrollable = false;
        m->folder = false;
        m->all_items.clear();
        m->total = m->loaded = 0;
        m->view_begin = 0; m->scroll = 0;
        int vpad = (int)std::lround(4 * scale_);
        Rect rc = parent->rects[idx];
        if (!it.dir_path.empty()) {
            m->all_items = it.children;
            m->total = m->loaded = (int)it.children.size();
            m->folder = true;
            m->scrollable = true;
            // 复用窗口不重建，须把顶边对齐到当前悬停行，再由 sync_folder_view 夹取工作区
            Rect mon, work;
            if (!work_area_point(parent->x, parent->y, mon, work)) work_area(nullptr, mon, work);
            m->y = std::max(work.t + 2, parent->y + rc.t - vpad);
            m->view_rows = folder_view_rows(m->x, m->y);
            m->items = build_folder_view(m->all_items, m->loaded, 0, m->view_rows);
            m->rects.clear();
            sync_folder_view(m);
        } else {
            int W = 0, H = 0, gutter = 0;
            std::vector<Rect> rects;
            layout(it.children, W, H, rects, vpad, gutter);
            Rect mon, work;
            if (!work_area_point(parent->x, parent->y, mon, work)) work_area(nullptr, mon, work);
            int max_h = std::max(120, work.b - work.t - 4);
            if (H > max_h) {
                std::vector<MenuItem> vis = it.children;
                int keep = 0, yy = vpad;
                for (size_t i = 0; i < rects.size(); ++i) {
                    int hh = rects[i].b - rects[i].t;
                    if (yy + hh + vpad > max_h) break;
                    yy += hh; ++keep;
                }
                vis.resize(keep);
                rects.resize(keep);
                m->items = std::move(vis);
                H = yy + vpad;
            } else m->items = it.children;
            int nx = parent->x + parent->w - 1;
            place_sub_window(parent, W, nx);
            int ny = parent->y + rc.t - vpad;
            if (ny + H > work.b - 2) ny = std::max(work.t + 2, work.b - H - 2);
            ny = std::max(work.t + 2, ny);
            SetWindowPos(m->hwnd, nullptr, nx, ny, W, H, SWP_NOZORDER | SWP_NOACTIVATE);
            int r = std::max(4, (int)std::lround(8 * scale_));
            HRGN hrgn = CreateRoundRectRgn(0, 0, W + 1, H + 1, r, r);
            if (hrgn) SetWindowRgn(m->hwnd, hrgn, TRUE);
            m->rects = std::move(rects);
            m->w = W; m->h = H; m->x = nx; m->y = ny; m->gutter = gutter;
            InvalidateRect(m->hwnd, nullptr, FALSE);
        }
        RpcHost::debug("[cpp-menu] reuse items=" + std::to_string((int)m->items.size()) +
                       " " + std::to_string(m->x) + "," + std::to_string(m->y));
    }

    MenuWin* open_sub(MenuWin* parent, int idx) {
        if (!parent || idx < 0 || idx >= (int)parent->items.size()) return nullptr;
        // 同一父层已有子层时直接复用，避免悬停切换反复销毁重建窗口
        for (auto& c : menus_)
            if (c->parent == parent) { update_sub(c.get(), parent, idx); return c.get(); }
        MenuItem& it = parent->items[idx];
        if (it.kind != "popup") return nullptr;
        if (!it.dir_path.empty() && !it.dir_loaded) {
            MenuItem* src = &it;
            if (parent->scrollable) {
                int si = parent->view_begin + idx;
                if (si >= 0 && si < (int)parent->all_items.size()) src = &parent->all_items[si];
            }
            src->children = dir_children(utf8_to_wide(src->dir_path));
            src->dir_loaded = true;
            it.children = src->children;
            it.dir_loaded = true;
        }
        if (it.children.empty()) return nullptr;
        int vpad = (int)std::lround(4 * scale_);
        Rect rc = parent->rects[idx];
        int sub_x = parent->x + parent->w - 1;
        place_sub_window(parent, (int)std::lround(320 * scale_), sub_x);
        if (!it.dir_path.empty())
            return open_folder_window(it.children, sub_x,
                                      parent->y + rc.t - vpad, parent, idx);
        return open_menu_window(it.children, sub_x,
                                parent->y + rc.t - vpad, parent, idx);
    }

    // ---------- close / state ----------
    void close_after(MenuWin* keep) {
        cancel_hover_timer();
        auto it = std::find_if(menus_.begin(), menus_.end(),
                               [keep](const std::unique_ptr<MenuWin>& m) { return m.get() == keep; });
        if (it == menus_.end()) return;
        for (size_t i = it - menus_.begin() + 1; i < menus_.size(); ++i) {
            HWND h = menus_[i]->hwnd;
            KillTimer(h, 9);
            if (IsWindow(h)) DestroyWindow(h);
        }
        menus_.resize(it - menus_.begin() + 1);
        HWND leaf = keep->hwnd;
        if (IsWindow(leaf)) { SetCapture(leaf); SetFocus(leaf); }
    }

    void close_all() {
        RpcHost::debug("[cpp-menu] close_all menus=" + std::to_string((int)menus_.size()) +
                       " t=" + std::to_string(Launcher::now_sec()));
        cancel_hover_timer();
        ReleaseCapture();
        sb_drag_ = nullptr;
        for (auto& m : menus_) {
            HWND h = m->hwnd;
            KillTimer(h, 9);
            KillTimer(h, 10);
            if (IsWindow(h)) {
                ShowWindow(h, SW_HIDE);
                DestroyWindow(h);
                if (IsWindow(h)) PostMessageW(h, WM_CLOSE, 0, 0);
            }
            if (m->mem_bm) DeleteObject(m->mem_bm);
            if (m->mem_dc) DeleteDC(m->mem_dc);
            m->mem_bm = nullptr; m->mem_dc = nullptr; m->mem_w = m->mem_h = 0;
        }
        menus_.clear();
        // 不在关闭弹层时销毁 popup 图标：重绘与关闭可能并发，
        // 缓存统一由 IconStore 的 LRU 与进程退出清理。
    }

    void freeze_ui() { L_.ui_freeze_until_ = Launcher::now_sec() + 0.45; }
    void finish(int cmd) {
        if (!done_) {
            result_ = cmd; done_ = true;
            RpcHost::debug("[cpp-menu] finish cmd=" + std::to_string(cmd) +
                           " t=" + std::to_string(Launcher::now_sec()));
        }
        // 任何关闭路径都当场销毁全部弹层，不依赖模态循环下一轮，避免残留白块/旧弹层
        close_all();
    }

    static double dbl_secs() {
        UINT ms = GetDoubleClickTime();
        if (!ms) ms = 500;
        ms = std::min(std::max(ms, 200u), 900u);
        return ms / 1000.0 + 0.15;
    }

    static void cursor(int& sx, int& sy) {
        POINT p; GetCursorPos(&p); sx = p.x; sy = p.y;
    }

    bool in_open_tile(int sx, int sy) const {
        if (guard_[0] <= 0.0) return false;
        return (Launcher::now_sec() - guard_[0] <= dbl_secs() &&
                guard_[1] - 10 <= sx && sx <= guard_[3] + 10 &&
                guard_[2] - 10 <= sy && sy <= guard_[4] + 10);
    }

    MenuWin* menu_at(int sx, int sy) const {
        for (auto it = menus_.rbegin(); it != menus_.rend(); ++it) {
            MenuWin* m = it->get();
            if (m->x <= sx && sx < m->x + m->w && m->y <= sy && sy < m->y + m->h) return m;
        }
        return nullptr;
    }

    static int item_at(const MenuWin* m, int sx, int sy) {
        int lx = sx - m->x, ly = sy - m->y;
        for (int i = 0; i < (int)m->rects.size(); ++i) {
            Rect rc = m->rects[i];
            if (rc.l <= lx && lx < rc.r && rc.t <= ly && ly < rc.b) return i;
        }
        return -1;
    }

    void poll_outside() {
        if (menus_.empty()) return;
        bool edge = false;
        for (int k = 0; k < 2; ++k) {
            int vk = k == 0 ? VK_LBUTTON : VK_RBUTTON;
            bool down = (GetAsyncKeyState(vk) & 0x8000) != 0;
            bool& prev = k == 0 ? lbtn_prev_ : rbtn_prev_;
            if (down && !prev) edge = true;
            prev = down;
        }
        if (!edge) return;
        HWND cap = GetCapture();
        for (const auto& m : menus_) if (cap == m->hwnd) return;
        int sx, sy; cursor(sx, sy);
        if (!menu_at(sx, sy)) finish(0);
    }

    // 只失效指定行，避免鼠标移动时整窗重绘引起闪烁
    void invalidate_row(MenuWin* m, int idx) {
        if (!m || !IsWindow(m->hwnd) || idx < 0 || idx >= (int)m->rects.size()) return;
        Rect rc = m->rects[idx];
        RECT r = { rc.l, rc.t, rc.r, rc.b };
        InvalidateRect(m->hwnd, &r, FALSE);
    }

    // 只失效滚动条定位器所在窄条，避免 150ms 定时收回时整窗闪一下
    void invalidate_scrollbar(MenuWin* m) {
        if (!m || !IsWindow(m->hwnd) || !has_scrollbar(m)) return;
        Rect tr = sb_track_rect(m);
        int pad = std::max(2, (int)std::lround(2 * scale_));
        RECT r = { tr.l - pad, tr.t - pad, tr.r + pad, tr.b + pad };
        InvalidateRect(m->hwnd, &r, FALSE);
    }

    // 悬停切换子层延时 90ms：鼠标掠过文件夹行时不立刻销毁重建子层，停稳后再切
    void cancel_hover_timer() {
        HWND h = hover_timer_hwnd_;
        hover_timer_hwnd_ = nullptr; hover_timer_idx_ = -1;
        if (h && IsWindow(h)) KillTimer(h, 11);
    }
    void schedule_hover_switch(HWND h, int idx) {
        if (hover_timer_hwnd_ == h && hover_timer_idx_ == idx) return;
        cancel_hover_timer();
        hover_timer_hwnd_ = h; hover_timer_idx_ = idx;
        if (h && IsWindow(h)) SetTimer(h, 11, 90, nullptr);
    }
    void apply_hover_switch(HWND h) {
        cancel_hover_timer();
        MenuWin* target = find_menu(h);
        if (!target) return;
        int sx, sy; cursor(sx, sy);
        if (menu_at(sx, sy) != target) return;
        int idx = item_at(target, sx, sy);
        const MenuItem* it = (idx >= 0 && idx < (int)target->items.size()) ? &target->items[idx] : nullptr;
        if (it && (it->kind == "sep" || !it->enabled)) idx = -1;
        MenuWin* existing_child = nullptr;
        if (it && idx >= 0 && it->kind == "popup")
            for (auto& c : menus_)
                if (c->parent == target && c->open_item == idx) { existing_child = c.get(); break; }
        if (existing_child) return;
        if (it && idx >= 0 && it->kind == "popup" && it->enabled)
            open_sub(target, idx); // 有子层时复用同一 HWND 换内容，无子层才新建
        else if (target != menus_.back().get()) close_after(target);
    }

    void hover() {
        g_menu_stage = "hover";
        int sx, sy; cursor(sx, sy);
        MenuWin* target = menu_at(sx, sy);
        if (!target) {
            cancel_hover_timer();
            for (auto& m : menus_) if (m->hot != -1) {
                int old = m->hot; m->hot = -1; invalidate_row(m.get(), old);
            }
            return;
        }
        int idx = item_at(target, sx, sy);
        const MenuItem* it = (idx >= 0 && idx < (int)target->items.size()) ? &target->items[idx] : nullptr;
        if (it && (it->kind == "sep" || !it->enabled)) idx = -1;
        MenuWin* keep_child = nullptr;
        if (it && idx >= 0 && it->kind == "popup") {
            for (auto& c : menus_)
                if (c->parent == target && c->open_item == idx) { keep_child = c.get(); break; }
        }
        // Highlight current item + parent path
        std::vector<std::pair<MenuWin*, int>> path;
        for (MenuWin* cur = target->parent; cur; cur = cur->parent) {
            bool found = false;
            for (auto& m : menus_) if (m.get() == cur) { path.push_back({ cur, cur->open_item }); found = true; break; }
            if (!found) break;
        }
        for (auto& m : menus_) {
            int want = -1;
            if (m.get() == target) want = idx;
            else for (const auto& pv : path) if (pv.first == m.get()) { want = pv.second; break; }
            if (m->hot != want) {
                int old = m->hot;
                m->hot = want;
                invalidate_row(m.get(), old);
                invalidate_row(m.get(), want);
            }
        }
        if (keep_child) cancel_hover_timer();
        else if (it && idx >= 0 && it->kind == "popup" && it->enabled)
            schedule_hover_switch(target->hwnd, idx);
        else if (!menus_.empty() && target != menus_.back().get())
            schedule_hover_switch(target->hwnd, -1);
    }

    void click() {
        int sx, sy; cursor(sx, sy);
        MenuWin* target = menu_at(sx, sy);
        if (!target) {
            if (in_open_tile(sx, sy)) { guard_[0] = 0.0; return; }
            finish(0); return;
        }
        int idx = item_at(target, sx, sy);
        if (idx < 0 || idx >= (int)target->items.size()) {
            if (in_open_tile(sx, sy)) { guard_[0] = 0.0; return; }
            finish(0); return;
        }
        const MenuItem& it = target->items[idx];
        if (it.kind == "sep" || !it.enabled) {
            if (target->folder) { freeze_ui(); finish(0); }
            return;
        }
        if (it.kind == "popup") { hover(); return; }
        if (it.run.is_object()) pick_ = it.run;
        finish(it.id);
    }

    void key(int vk) {
        if (vk == VK_ESCAPE) { finish(0); return; }
        if (menus_.empty()) return;
        MenuWin* leaf = menus_.back().get();
        const auto& items = leaf->items;
        if (vk == VK_UP || vk == VK_DOWN) {
            int n = (int)items.size();
            if (!n) return;
            int step = vk == VK_DOWN ? 1 : -1;
            int i = leaf->hot;
            for (int k = 0; k < n; ++k) {
                i = (i + step + n) % n;
                if (items[i].kind != "sep" && items[i].enabled) break;
            }
            int target_src = items[i].src;
            close_after(leaf);
            if (leaf->scrollable) {
                if (i < leaf->view_begin) leaf->scroll = i;
                else if (i >= leaf->view_begin + leaf->view_rows) leaf->scroll = i - leaf->view_rows + 1;
                sb_active_until_ = Launcher::now_sec() + 1.0;
                SetTimer(leaf->hwnd, 10, 150, nullptr);
                sync_folder_view(leaf, target_src);
            } else {
                for (auto& m : menus_) {
                    int want = m.get() == leaf ? i : -1;
                    if (m->hot != want) {
                        int old = m->hot;
                        m->hot = want;
                        invalidate_row(m.get(), old);
                        invalidate_row(m.get(), want);
                    }
                }
            }
            return;
        }
        if (vk == VK_RIGHT) {
            if (0 <= leaf->hot && leaf->hot < (int)items.size() && items[leaf->hot].kind == "popup") {
                bool has = false;
                for (auto& c : menus_) if (c->parent == leaf && c->open_item == leaf->hot) { has = true; break; }
                if (!has) open_sub(leaf, leaf->hot);
            }
            return;
        }
        if (vk == VK_LEFT) {
            if (menus_.size() > 1) close_after(menus_[menus_.size() - 2].get());
            return;
        }
        if (vk == VK_RETURN) {
            if (0 <= leaf->hot && leaf->hot < (int)items.size()) {
                const MenuItem& it = items[leaf->hot];
                if (it.kind == "popup") open_sub(leaf, leaf->hot);
                else if (it.kind != "sep" && it.enabled) {
                    if (it.run.is_object()) pick_ = it.run;
                    finish(it.id);
                }
            }
        }
    }

    // ---------- painting ----------
    void paint_menu(MenuWin* m) {
        g_menu_stage = "paint_menu";
        HWND hwnd = m->hwnd;
        int W = m->w, H = m->h;
        // RAII 保证任何异常路径都 EndPaint，避免更新区不失效导致持续重绘/白屏
        struct PaintGuard {
            HWND h; PAINTSTRUCT ps;
            explicit PaintGuard(HWND hwnd_) : h(hwnd_) { BeginPaint(h, &ps); }
            ~PaintGuard() { if (IsWindow(h)) EndPaint(h, &ps); }
        } pg(hwnd);
        HDC hdc = pg.ps.hdc;
        // 持久双缓冲：尺寸变化时重建，其余时间复用同一张位图
        if (m->mem_w != W || m->mem_h != H || !m->mem_dc || !m->mem_bm) {
            if (m->mem_bm) DeleteObject(m->mem_bm);
            if (m->mem_dc) DeleteDC(m->mem_dc);
            m->mem_dc = CreateCompatibleDC(hdc);
            m->mem_bm = m->mem_dc ? CreateCompatibleBitmap(hdc, W, H) : nullptr;
            m->mem_w = W; m->mem_h = H;
            if (!m->mem_dc || !m->mem_bm) {
                if (m->mem_bm) DeleteObject(m->mem_bm);
                if (m->mem_dc) DeleteDC(m->mem_dc);
                m->mem_bm = nullptr; m->mem_dc = nullptr;
                return;
            }
            SelectObject(m->mem_dc, m->mem_bm);
            RECT all = { 0, 0, W, H };
            FillRect(m->mem_dc, &all, br_bg_);
        }
        HDC mem = m->mem_dc;
        RECT clip = pg.ps.rcPaint;
        clip.left = std::max<LONG>(0, clip.left); clip.top = std::max<LONG>(0, clip.top);
        clip.right = std::min<LONG>(W, clip.right); clip.bottom = std::min<LONG>(H, clip.bottom);
        if (clip.right <= clip.left || clip.bottom <= clip.top) return;
        FillRect(mem, &clip, br_bg_);
        SetBkMode(mem, TRANSPARENT);
        int old_stretch = begin_halftone(mem);   // 弹层图标缩放抗锯齿
        HGDIOBJ oldf = SelectObject(mem, font_);
        for (int i = 0; i < (int)m->items.size() && i < (int)m->rects.size(); ++i) {
            const MenuItem& it = m->items[i];
            Rect rc = m->rects[i];
            if (rc.b < clip.top || rc.t > clip.bottom) continue;
            if (it.kind == "sep") {
                HGDIOBJ op = SelectObject(mem, pen_sep_);
                int y = (rc.t + rc.b) / 2;
                MoveToEx(mem, rc.l + (int)std::lround(12 * scale_), y, nullptr);
                LineTo(mem, rc.r - (int)std::lround(12 * scale_), y);
                SelectObject(mem, op);
                continue;
            }
            if (i == m->hot) {
                RECT hr = { rc.l + (int)std::lround(4 * scale_), rc.t + 1,
                            rc.r - (int)std::lround(4 * scale_), rc.b - 1 };
                FillRect(mem, &hr, br_hot_);
            }
            bool disabled = !it.enabled;
            int cy = (rc.t + rc.b) / 2;
            if (it.icon_item.is_object()) {
                const Json& ii = it.icon_item;
                int isz = icon_size_;
                int ix = rc.l + (m->gutter - isz) / 2;
                int iy = cy - isz / 2;
                Rect icon_box = { ix, iy, ix + isz, iy + isz };
                bool drawn = false;
                std::wstring icon = utf8_to_wide(ii.find("icon") ? ii["icon"].as_string() : "");
                std::wstring low = icon;
                std::transform(low.begin(), low.end(), low.begin(), ::towlower);
                if (low.size() > 4 && low.substr(0, 4) == L"img:") {
                    g_menu_stage = "paint_icon:img";
                    drawn = L_.draw_picture(mem, icon_box, L_.resolve_img_path(icon.substr(4)));
                } else if (low.size() > 3 && low.substr(0, 3) == L"ic:") {
                    std::wstring ch = icon.substr(3);
                    if (!ch.empty()) {
                        g_menu_stage = "paint_icon:emoji";
                        HGDIOBJ of = SelectObject(mem, emoji_font_);
                        RECT tr = { rc.l, rc.t, rc.l + m->gutter, rc.b };
                        DrawTextW(mem, ch.c_str(), -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
                        SelectObject(mem, of);
                        drawn = true;
                    }
                }
                if (!drawn) {
                    g_menu_stage = "paint_icon";
                    std::wstring ip = utf8_to_wide(ii.find("iconPath") ? ii["iconPath"].as_string() : "");
                    if (!ip.empty() && L_.icons_) {
                        g_menu_stage = "paint_icon:store";
                        HICON h = L_.icons_->cached(ip, true);
                        if (h) {
                            g_menu_stage = "paint_icon:DrawIconEx";
                            DrawIconEx(mem, ix, iy, h, isz, isz, 0, nullptr, DI_NORMAL); drawn = true;
                        }
                    }
                }
                if (!drawn) {
                    g_menu_stage = "paint_icon:fallback_png";
                    std::wstring fb = default_icon_png(L_.plugin_dir_, ii, icon);
                    if (!fb.empty()) drawn = L_.draw_picture(mem, icon_box, fb);
                }
                if (!drawn) {
                    g_menu_stage = "paint_icon:glyph";
                    HGDIOBJ of = SelectObject(mem, glyph_font_);
                    SetTextColor(mem, disabled ? C_MENU_DISABLED : C_ICON);
                    RECT tr = { rc.l, rc.t, rc.l + m->gutter, rc.b };
                    DrawTextW(mem, fallback_glyph(ii, icon).c_str(), -1, &tr,
                              DT_CENTER | DT_VCENTER | DT_SINGLELINE);
                    SelectObject(mem, of);
                }
            }
            SetTextColor(mem, disabled ? C_MENU_DISABLED : C_MENU_TEXT);
            int right = rc.r - (it.kind == "popup" ? arrow_ : (int)std::lround(6 * scale_));
            int left = rc.l + m->gutter;
            RECT tr = { left, rc.t, std::max(left + 10, right), rc.b };
            DrawTextW(mem, utf8_to_wide(it.label).c_str(), -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            if (it.checked) {
                HPEN pen = CreatePen(PS_SOLID, std::max(1, (int)std::lround(2 * scale_)), C_MENU_ACCENT);
                HGDIOBJ op = SelectObject(mem, pen);
                int cx = rc.l + m->gutter / 2;
                MoveToEx(mem, cx - (int)std::lround(5 * scale_), cy, nullptr);
                LineTo(mem, cx - (int)std::lround(1 * scale_), cy + (int)std::lround(4 * scale_));
                LineTo(mem, cx + (int)std::lround(6 * scale_), cy - (int)std::lround(5 * scale_));
                SelectObject(mem, op);
                DeleteObject(pen);
            }
            if (it.kind == "popup") {
                HPEN pen = CreatePen(PS_SOLID, std::max(1, (int)std::lround(2 * scale_)), C_MENU_ARROW);
                HGDIOBJ op = SelectObject(mem, pen);
                int ax = rc.r - (int)std::lround(16 * scale_);
                int d = (int)std::lround(4 * scale_);
                MoveToEx(mem, ax - d / 2, cy - d, nullptr);
                LineTo(mem, ax + d / 2, cy);
                LineTo(mem, ax - d / 2, cy + d);
                SelectObject(mem, op);
                DeleteObject(pen);
            }
        }
        if (has_scrollbar(m)) {
            bool act = sb_active(m), hov = sb_hovered(m, act), press = sb_drag_ == m;
            HGDIOBJ op = SelectObject(mem, GetStockObject(NULL_PEN));
            if (act || press) {
                Rect tr = sb_track_rect(m);
                HGDIOBJ ob = SelectObject(mem, br_sb_track_);
                RoundRect(mem, tr.l, tr.t, tr.r, tr.b, sb_active_w(), sb_active_w());
                SelectObject(mem, ob);
            }
            Rect th = sb_thumb_rect(m, act);
            HBRUSH tb = press ? br_sb_press_ : hov ? br_sb_hover_
                       : act ? br_sb_active_ : br_sb_rest_;
            HGDIOBJ ob = SelectObject(mem, tb);
            int pill = std::max(2, th.r - th.l);
            RoundRect(mem, th.l, th.t, th.r, th.b, pill, pill);
            SelectObject(mem, ob);
            SelectObject(mem, op);
        }
        SelectObject(mem, oldf);
        end_halftone(mem, old_stretch);
        BitBlt(hdc, clip.left, clip.top,
               clip.right - clip.left, clip.bottom - clip.top,
               mem, clip.left, clip.top, SRCCOPY);
    }

    MenuWin* find_menu(HWND h) const {
        for (const auto& m : menus_) if (m->hwnd == h) return m.get();
        return nullptr;
    }

    static LRESULT CALLBACK menu_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        MenuEngine* self = g_menu_engine_;
        if (!self) return DefWindowProcW(hwnd, msg, wp, lp);
        MenuWin* m = self->find_menu(hwnd);
        if (!m) return DefWindowProcW(hwnd, msg, wp, lp);
        try {
        switch (msg) {
        case WM_PAINT: self->paint_menu(m); return 0;
        case WM_ERASEBKGND: return 1;
        case WM_SETCURSOR: SetCursor(LoadCursorW(nullptr, (LPCWSTR)IDC_ARROW)); return 1;
        case WM_MOUSEMOVE:
            if (self->sb_drag_) {
                if (!self->find_menu(self->sb_drag_->hwnd)) { self->sb_drag_ = nullptr; return 0; }
                int sx, sy; self->cursor(sx, sy);
                self->sb_scroll_from_y(self->sb_drag_, sy);
                return 0;
            }
            if (m->scrollable) {
                bool was = self->sb_active(m);
                self->hover();
                // hover 可能级联关闭窗口，必须重新查找，禁止再访问旧 m
                MenuWin* cur = self->find_menu(hwnd);
                if (cur && was != self->sb_active(cur)) self->invalidate_scrollbar(cur);
            } else self->hover();
            return 0;
        case WM_LBUTTONDOWN: {
            int sx, sy; self->cursor(sx, sy);
            MenuWin* t = self->menu_at(sx, sy);
            if (t && self->has_scrollbar(t)) {
                Rect tr = self->sb_track_rect(t);
                Rect th = self->sb_thumb_rect(t, true);
                int lx = sx - t->x, ly = sy - t->y;
                int tol = (int)std::lround(4 * self->scale_);
                if (tr.l - tol <= lx && lx < tr.r + tol && tr.t <= ly && ly < tr.b) {
                    self->freeze_ui();
                    self->sb_active_until_ = Launcher::now_sec() + 1.0;
                    if (th.l - tol <= lx && lx < th.r + tol && th.t <= ly && ly < th.b) {
                        self->sb_drag_ = t;
                        self->sb_grab_off_ = ly - th.t;
                        SetCapture(hwnd);
                    } else {
                        int step = std::max(1, t->view_rows - 1);
                        t->scroll = std::max(0, std::min(t->total - t->view_rows,
                            t->scroll + (ly < th.t ? -step : step)));
                        self->sync_folder_view(t);
                        self->hover();
                    }
                    self->invalidate_scrollbar(t);
                    return 0;
                }
            }
            self->hover();
            t = self->menu_at(sx, sy);
            if (t) {
                int i = item_at(t, sx, sy);
                if (i >= 0 && i < (int)t->items.size() && t->items[i].back) {
                    self->back_down_ = true;
                    self->freeze_ui();
                    self->finish(0);
                }
            }
            return 0;
        }
        case WM_LBUTTONDBLCLK: {
            int sx, sy; self->cursor(sx, sy);
            RpcHost::debug("[cpp-menu] WM_LBUTTONDBLCLK " + std::to_string(sx) + "," + std::to_string(sy));
            MenuWin* t = self->menu_at(sx, sy);
            if (t) {
                int idx = item_at(t, sx, sy);
                if (idx >= 0 && idx < (int)t->items.size()) {
                    const MenuItem& it = t->items[idx];
                    if (it.kind == "popup" && it.enabled) {
                        std::wstring dpath = utf8_to_wide(it.dir_path);
                        if (!dpath.empty()) {
                            if (real_directory(dpath)) {
                                Json run = Json::object();
                                run["kind"] = Json::string("shell");
                                run["value"] = Json::string(it.dir_path);
                                run["name"] = Json::string(it.label);
                                self->pick_ = run;
                                self->finish(0);
                            }
                            return 0;
                        }
                        bool has = false;
                        for (const auto& c : self->menus_)
                            if (c->parent == t && c->open_item == idx) { has = true; break; }
                        if (!has) self->open_sub(t, idx);
                        return 0;
                    }
                    if (it.kind != "sep" && it.enabled) return 0;
                }
            }
            self->freeze_ui();
            self->finish(0);
            return 0;
        }
        case WM_LBUTTONUP:
            if (self->sb_drag_) {
                ReleaseCapture();
                self->sb_drag_ = nullptr;
                return 0;
            }
            self->click();
            return 0;
        case WM_MOUSEWHEEL: {
            if (!m->scrollable) return 0;
            int delta = GET_WHEEL_DELTA_WPARAM(wp);
            if (delta == 0) return 0;
            int units = std::max(1, std::abs(delta) / WHEEL_DELTA);
            int step = std::max(1, (int)std::lround(3 * self->scale_)) * units;
            int dir = delta > 0 ? -1 : 1;
            int max_scroll = std::max(0, m->total - m->view_rows);
            m->scroll = std::max(0, std::min(max_scroll, m->scroll + dir * step));
            self->sb_active_until_ = Launcher::now_sec() + 1.0;
            SetTimer(hwnd, 10, 150, nullptr);
            self->sync_folder_view(m);
            self->hover();
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        case WM_RBUTTONDOWN: self->finish(0); return 0;
        case WM_KEYDOWN: self->key((int)wp); return 0;
        case WM_TIMER:
            if (wp == 9 && (GetAsyncKeyState(VK_ESCAPE) & 0x8000)) self->finish(0);
            else if (wp == 10) {
                if (Launcher::now_sec() >= self->sb_active_until_) KillTimer(hwnd, 10);
                MenuWin* cur = self->find_menu(hwnd);
                if (cur) self->invalidate_scrollbar(cur);
            }
            else if (wp == 11) self->apply_hover_switch(hwnd);
            return 0;
        case WM_DESTROY: KillTimer(hwnd, 9); KillTimer(hwnd, 10); KillTimer(hwnd, 11); return 0;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
        } catch (const std::exception& e) {
            RpcHost::debug("[cpp-menu] exception msg=" + std::to_string(msg) +
                           " what=" + std::string(e.what()));
            self->finish(0);
            return 0;
        } catch (...) {
            RpcHost::debug("[cpp-menu] unknown exception msg=" + std::to_string(msg));
            self->finish(0);
            return 0;
        }
    }

    // 消息循环空闲时逐帧补图标：绘制路径不再同步调 Shell，最多同时卡住图标补齐，
    // 不会让弹层白屏或失去响应；加载失败的路径记一次，避免反复触发坏 Shell 扩展。
    void prefetch_icons() {
        if (menus_.empty() || prefetch_failed_.size() > 512) return;
        int budget = 2;
        // Shell 图标加载可能重入消息循环并关闭弹层，先快照 HWND，每步后重新校验
        std::vector<HWND> hwnds;
        for (const auto& up : menus_) hwnds.push_back(up->hwnd);
        for (HWND h : hwnds) {
            MenuWin* m = find_menu(h);
            if (!m || !IsWindow(h)) continue;
            for (size_t i = 0; i < m->items.size() && budget > 0; ++i) {
                const Json& ii = m->items[i].icon_item;
                if (!ii.is_object()) continue;
                std::wstring ip = utf8_to_wide(ii.find("iconPath") ? ii["iconPath"].as_string() : "");
                if (ip.empty() || L_.icons_->cached(ip, true) || prefetch_failed_.count(ip)) continue;
                g_menu_stage = "prefetch_icon";
                HICON icon = L_.icons_->icon(ip, true);
                if (!icon) prefetch_failed_.insert(ip);
                MenuWin* cur = find_menu(h);
                if (cur && IsWindow(h)) {
                    if (i < (int)cur->rects.size()) invalidate_row(cur, (int)i);
                    else InvalidateRect(h, nullptr, FALSE);
                }
                --budget;
                if (!find_menu(h)) break;
            }
            if (budget <= 0 || !find_menu(h)) break;
        }
    }

    void run_modal(bool poll_out) {
        MSG msg;
        while (!done_) {
            if (poll_out) poll_outside();
            if (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                if (msg.message == WM_QUIT) break;
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            } else { prefetch_icons(); Sleep(4); }
        }
    }

    void begin_session(bool poll_outside) {
        ensure_res();
        register_class();
        busy_ = true; done_ = false; back_down_ = false;
        result_ = 0; pick_ = Json::null();
        menus_.clear();
        lbtn_prev_ = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
        rbtn_prev_ = (GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0;
        run_modal(poll_outside);
        close_all();
        busy_ = false;
    }

    // ---------- public entry points ----------
    bool open_dir_popup(const Json& item, int tile_idx) {
        if (busy_) return false;
        std::wstring val = utf8_to_wide(item.find("value") ? item["value"].as_string() : "");
        std::wstring low = val;
        std::transform(low.begin(), low.end(), low.begin(), ::towlower);
        if (val.empty() || !real_directory(val) ||
            low.substr(0, 6) == L"shell:" || (val.size() > 2 && val.substr(0, 2) == L"::{"))
            return false;
        auto rows = dir_children(val);
        Rect rc = L_.tile_rect(tile_idx);
        POINT p = { rc.l, rc.b + 2 };
        ClientToScreen(L_.hwnd_.load(), &p);
        POINT tl = { rc.l, rc.t }, br = { rc.r, rc.b };
        ClientToScreen(L_.hwnd_.load(), &tl);
        ClientToScreen(L_.hwnd_.load(), &br);
        guard_[0] = Launcher::now_sec();
        guard_[1] = tl.x; guard_[2] = tl.y; guard_[3] = br.x; guard_[4] = br.y;
        busy_ = true; done_ = false; result_ = 0; pick_ = Json::null();
        menus_.clear();
        MenuWin* fm = open_folder_window(std::move(rows), p.x, p.y);
        if (!menus_.empty()) run_modal(false);
        close_all();
        busy_ = false;
        if (pick_.is_object()) {
            guard_[0] = 0.0;
            back_down_ = false;
            if (L_.mode_ == "docked") L_.request_hide(false);
            L_.pending_hide_ = false;
            L_.keep_until_ = Launcher::now_sec() + 1.5;
            freeze_ui();
            if (L_.cbs_.launch) L_.cbs_.launch(pick_);
        }
        return true;
    }

    std::vector<MenuItem> folder_rows(const std::string& cat_id) const {
        auto rows = std::vector<MenuItem>();
        const Json* cat = L_.cat_by_id(cat_id);
        if (!cat) return rows;
        const Json* items = cat->find("items");
        if (items && items->is_array()) {
            for (const auto& it : items->arr) {
                if (!it.is_object()) continue;
                std::string val = it.find("value") ? it["value"].as_string() : "";
                std::wstring wval = utf8_to_wide(val);
                std::wstring low = wval;
                std::transform(low.begin(), low.end(), low.begin(), ::towlower);
                bool real_dir = it.find("kind") && it["kind"].as_string() == "folder" &&
                                !val.empty() && real_directory(wval) &&
                                low.substr(0, 6) != L"shell:" &&
                                !(val.size() > 2 && val.substr(0, 2) == "::{");
                MenuItem row;
                row.label = it.find("name") && !it["name"].as_string().empty() ? it["name"].as_string() : "\uff08\u672a\u547d\u540d\uff09";
                row.icon_item = it;
                if (real_dir) {
                    row.kind = "popup";
                    row.dir_path = val;
                    row.icon_item["iconPath"] = Json::string(val);
                } else {
                    row.kind = "item";
                    row.run = it;
                }
                rows.push_back(row);
            }
        }
        if (rows.empty()) {
            MenuItem it;
            it.kind = "item"; it.label = "\uff08\u6536\u85cf\u5939\u4e3a\u7a7a\uff09"; it.enabled = false;
            rows.push_back(it);
        }
        return rows;
    }

    bool open_folder_popup(const std::string& cat_id, int tile_idx) {
        if (busy_) return false;
        if (!L_.cat_by_id(cat_id)) return false;
        auto rows = folder_rows(cat_id);
        Rect rc = L_.tile_rect(tile_idx);
        POINT p = { rc.l, rc.b + 2 };
        ClientToScreen(L_.hwnd_.load(), &p);
        POINT tl = { rc.l, rc.t }, br = { rc.r, rc.b };
        ClientToScreen(L_.hwnd_.load(), &tl);
        ClientToScreen(L_.hwnd_.load(), &br);
        guard_[0] = Launcher::now_sec();
        guard_[1] = tl.x; guard_[2] = tl.y; guard_[3] = br.x; guard_[4] = br.y;
        busy_ = true; done_ = false; result_ = 0; pick_ = Json::null();
        menus_.clear();
        lbtn_prev_ = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
        rbtn_prev_ = (GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0;
        MenuWin* fm = open_menu_window(rows, p.x, p.y);
        if (fm) fm->folder = true;
        if (!menus_.empty()) run_modal(true);
        close_all();
        busy_ = false;
        if (pick_.is_object()) {
            guard_[0] = 0.0;
            back_down_ = false;
            if (L_.mode_ == "docked") L_.request_hide(false);
            L_.pending_hide_ = false;
            L_.keep_until_ = Launcher::now_sec() + 1.5;
            freeze_ui();
            if (L_.cbs_.launch) L_.cbs_.launch(pick_);
        } else {
            L_.pending_hide_ = false;
            L_.keep_until_ = Launcher::now_sec() + 1.5;
            guard_[0] = 0.0;
            back_down_ = false;
            freeze_ui();
        }
        return true;
    }

    static MenuItem make_item(const std::string& label, int id,
                              bool checked = false, bool enabled = true) {
        MenuItem it;
        it.kind = "item"; it.label = label; it.id = id;
        it.checked = checked; it.enabled = enabled;
        return it;
    }
    static MenuItem make_sep() { MenuItem it; it.kind = "sep"; return it; }
    static MenuItem make_sub(const std::string& label, std::vector<MenuItem> children) {
        MenuItem it;
        it.kind = "popup"; it.label = label; it.children = std::move(children);
        return it;
    }

    void popup_menu(int cx, int cy) {
        if (busy_) return;
        ensure_res();
        register_class();
        busy_ = true; done_ = false; result_ = 0; pick_ = Json::null();
        menus_.clear();
        auto ht = L_.hit(cx, cy);
        menu_idx_ = ht.first == "tile" ? ht.second : -1;
        auto display = L_.display_items();
        Json hit_tile = (menu_idx_ >= 0 && menu_idx_ < (int)display.size()) ? display[menu_idx_] : Json::null();
        bool is_cat = hit_tile.is_object() && hit_tile.find("_cat") != nullptr;

        std::vector<MenuItem> main;
        if (!L_.is_main()) {
            main.push_back(make_item("\u8fd4\u56de", 1035));
            main.push_back(make_sep());
        }
        if (is_cat) {
            main.push_back(make_item("\u7f16\u8f91", 1036));
            main.push_back(make_item("\u8fdb\u5165", 1032));
            main.push_back(make_item("\u91cd\u547d\u540d", 1038));
            main.push_back(make_item("\u5220\u9664", 1033));
        } else if (menu_idx_ >= 0) {
            main.push_back(make_item("\u7f16\u8f91", 1030));
            main.push_back(make_item("\u91cd\u547d\u540d", 1037));
            main.push_back(make_item("\u5220\u9664", 1031));
        }
        if (menu_idx_ < 0) {
            if (!main.empty() && main.back().kind != "sep") main.push_back(make_sep());
            std::vector<MenuItem> add_children = {
                make_item("\u6dfb\u52a0\u5feb\u6377\u952e", 1014),
                make_item("\u8fd0\u884c\u7a0b\u5e8f", 1012),
                make_item("\u6267\u884c\u811a\u672c", 1013),
                make_item("\u6dfb\u52a0\u7f51\u5740\u641c\u7d22", 1019),
                make_item("\u6dfb\u52a0\u6536\u85cf\u5939", 1011),
            };
            main.push_back(make_sub("\u6dfb\u52a0", add_children));
            std::vector<MenuItem> setting_children = {
                make_item("\u63d2\u4ef6\u8bbe\u7f6e", 1020),
                make_sep(),
                make_item("\u7f6e\u9876", 1021, L_.topmost_),
            };
            main.push_back(make_sub("\u8bbe\u7f6e", setting_children));
            main.push_back(make_sep());
            main.push_back(make_item("\u5237\u65b0", 1002));
            main.push_back(make_item("\u5173\u95ed", 1003));
        }
        POINT p = { cx, cy };
        ClientToScreen(L_.hwnd_.load(), &p);
        lbtn_prev_ = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
        rbtn_prev_ = (GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0;
        open_menu_window(main, p.x, p.y);
        if (!menus_.empty()) run_modal(true);
        close_all();
        busy_ = false;
        if (done_ && result_) menu_cmd(result_);
    }

    void menu_cmd(int cmd) {
        auto& h = L_.cbs_;
        static const char* add_map[] = {
            "add_category", "add_action", "add_script", "add_search", "add_shortcut"
        };
        if (cmd == 1011 || cmd == 1012 || cmd == 1013 || cmd == 1019 || cmd == 1014) {
            const char* name = cmd == 1011 ? add_map[0] : cmd == 1012 ? add_map[1] :
                               cmd == 1013 ? add_map[2] : cmd == 1019 ? add_map[3] : add_map[4];
            busy_ = true;
            if (h.ui_command) h.ui_command(name);
            busy_ = false;
            return;
        }
        auto display = L_.display_items();
        auto dispatch_item = [&](int id, bool is_cat, const char* cmd_name) {
            if (id < 0 || id >= (int)display.size()) return false;
            const Json& it = display[id];
            bool cat = it.find("_cat") != nullptr;
            if (cat != is_cat) return false;
            if (h.item_command) h.item_command(cmd_name, it);
            return true;
        };
        if (cmd == 1030 || cmd == 1031 || cmd == 1037) {
            if (menu_idx_ >= 0 && menu_idx_ < (int)display.size()) {
                if (display[menu_idx_].find("_cat")) return;
                if (cmd == 1037) L_.begin_inline_rename(menu_idx_, false);
                else if (cmd == 1030 || cmd == 1031)
                    dispatch_item(menu_idx_, false, cmd == 1030 ? "edit_item" : "delete_item");
                if (cmd == 1031) { L_.hover_ = -1; L_.invalidate(); }
            }
        } else if (cmd == 1038) {
            L_.begin_inline_rename(menu_idx_, true);
        } else if (cmd == 1036) {
            dispatch_item(menu_idx_, true, "edit_category");
        } else if (cmd == 1032) {
            if (menu_idx_ >= 0 && menu_idx_ < (int)display.size()) {
                const Json& it = display[menu_idx_];
                if (it.find("_cat")) L_.enter_folder(it["_cat"].as_string());
            }
        } else if (cmd == 1035) {
            L_.goto_main();
        } else if (cmd == 1033) {
            if (dispatch_item(menu_idx_, true, "delete_category")) {
                L_.hover_ = -1; L_.invalidate();
            }
        } else if (cmd == 1002) {
            if (h.ui_command) h.ui_command("refresh");
        } else if (cmd == 1003) {
            L_.request_hide(true);
        } else if (cmd == 1020) {
            if (h.ui_command) h.ui_command("open_settings");
        } else if (cmd == 1021) {
            L_.toggle_top_from_ui();
        } else if (cmd == 1) {
            if (h.ui_command) h.ui_command("newitem");
        } else if (cmd == 3) {
            L_.toggle_top_from_ui();
        } else if (cmd == 7) {
            if (h.ui_command) h.ui_command("open_settings");
        } else if (cmd == 5) {
            L_.request_hide(true);
        }
    }

    // Read-only summary for headless self-tests (no window created).
    Json debug_menu(const std::string& which) {
        Json r = Json::object();
        std::vector<MenuItem> items;
        if (which == "blank") {
            items.push_back(make_sub("\u6dfb\u52a0", {
                make_item("\u6dfb\u52a0\u5feb\u6377\u952e", 1014),
                make_item("\u8fd0\u884c\u7a0b\u5e8f", 1012),
                make_item("\u6267\u884c\u811a\u672c", 1013),
                make_item("\u6dfb\u52a0\u7f51\u5740\u641c\u7d22", 1019),
                make_item("\u6dfb\u52a0\u6536\u85cf\u5939", 1011),
            }));
            std::vector<MenuItem> sc = {
                make_item("\u63d2\u4ef6\u8bbe\u7f6e", 1020), make_sep(),
                make_item("\u7f6e\u9876", 1021, L_.topmost_),
            };
            items.push_back(make_sub("\u8bbe\u7f6e", sc));
            items.push_back(make_sep());
            items.push_back(make_item("\u5237\u65b0", 1002));
            items.push_back(make_item("\u5173\u95ed", 1003));
        } else if (which == "tile") {
            items.push_back(make_item("\u7f16\u8f91", 1030));
            items.push_back(make_item("\u91cd\u547d\u540d", 1037));
            items.push_back(make_item("\u5220\u9664", 1031));
        } else if (which.size() > 4 && which.substr(0, 4) == "dir:") {
            items = dir_children(utf8_to_wide(which.substr(4)));
        } else if (which.size() > 7 && which.substr(0, 7) == "folder:") {
            items = folder_rows(which.substr(7));
        }
        int W = 0, H = 0, vpad = 0, gutter = 0;
        std::vector<Rect> rects;
        ensure_res();
        layout(items, W, H, rects, vpad, gutter);
        r["count"] = Json::number((int)items.size());
        r["w"] = Json::number(W); r["h"] = Json::number(H);
        r["gutter"] = Json::number(gutter);
        Json labels = Json::array();
        for (const auto& it : items) labels.push(Json::string(it.label));
        r["labels"] = labels;
        return r;
    }

private:
    Launcher& L_;
    bool class_ok_ = false;
    bool busy_ = false, done_ = false, back_down_ = false;
    int result_ = 0, menu_idx_ = -1;
    bool lbtn_prev_ = false, rbtn_prev_ = false;
    Json pick_ = Json::null();
    double guard_[5] = { 0, 0, 0, 0, 0 };
    std::vector<std::unique_ptr<MenuWin>> menus_;
    std::unordered_set<std::wstring> prefetch_failed_;
    HFONT font_ = nullptr, glyph_font_ = nullptr, emoji_font_ = nullptr;
    HBRUSH br_bg_ = nullptr, br_hot_ = nullptr;
    HBRUSH br_sb_track_ = nullptr, br_sb_rest_ = nullptr, br_sb_active_ = nullptr;
    HBRUSH br_sb_hover_ = nullptr, br_sb_press_ = nullptr;
    HPEN pen_sep_ = nullptr;
    MenuWin* sb_drag_ = nullptr;
    HWND hover_timer_hwnd_ = nullptr;
    int hover_timer_idx_ = -1;
    int sb_grab_off_ = 0;
    double sb_active_until_ = 0;
    double scale_ = 1.0;
    int gutter_ = 28, pad_r_ = 15, arrow_ = 20, row_h_ = 30, row_h_icon_ = 22, row_h_folder_ = 26, icon_size_ = 16, sep_h_ = 9;
    static MenuEngine* g_menu_engine_;
};

MenuEngine* MenuEngine::g_menu_engine_ = nullptr;

// ---------- Launcher methods implemented here (need MenuEngine / Edit control) ----------
inline Launcher::~Launcher() { quit(); }

inline void Launcher::create_menu() {
    if (!menu_) menu_.reset(new MenuEngine(*this));
}
inline void Launcher::drop_menu_fonts() {
    if (menu_) menu_->drop_menu_res();
}
inline Json Launcher::debug_menu(const std::string& which) {
    create_menu();
    return menu_->debug_menu(which);
}
inline bool Launcher::menu_is_busy() {
    return menu_ && menu_->busy();
}
inline void Launcher::dispatch_menu_rbutton(int x, int y) {
    if (menu_) menu_->popup_menu(x, y);
}
inline bool Launcher::handle_tile_click(const Json& it, int idx) {
    if (!menu_) return false;
    const Json* cat = it.find("_cat");
    if (cat) return menu_->open_folder_popup(cat->as_string(), idx);
    std::string val = it.find("value") ? it["value"].as_string() : "";
    if (it.find("kind") && it["kind"].as_string() == "folder" && real_directory(utf8_to_wide(val)))
        return menu_->open_dir_popup(it, idx);
    return false;
}

static Launcher* g_inline_edit_launcher = nullptr;

inline LRESULT CALLBACK Launcher::inline_edit_thunk(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    return g_inline_edit_launcher
        ? g_inline_edit_launcher->inline_edit_wndproc(hwnd, msg, wp, lp)
        : DefWindowProcW(hwnd, msg, wp, lp);
}

inline LRESULT Launcher::inline_edit_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_KEYDOWN && wp == VK_RETURN) { finish_inline_rename(hwnd, true); return 0; }
    if (msg == WM_KEYDOWN && wp == VK_ESCAPE) { finish_inline_rename(hwnd, false); return 0; }
    if (msg == WM_KILLFOCUS) { finish_inline_rename(hwnd, true); return 0; }
    for (size_t i = 0; i < edit_hwnds_.size(); ++i) {
        if (edit_hwnds_[i] == hwnd && edit_states_[i].orig)
            return CallWindowProcW(edit_states_[i].orig, hwnd, msg, wp, lp);
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

inline void Launcher::begin_inline_rename(int idx, bool is_cat) {
    auto items = display_items();
    if (idx < 0 || idx >= (int)items.size() || !hwnd_.load()) return;
    const Json& item = items[idx];
    Rect rc = tile_rect(idx);
    int name_h = std::max(16, base_name_size_ + 11);
    int ex = rc.l + 1, ey = rc.b - name_h;
    int ew = (rc.r - 1) - ex, eh = (rc.b - 2) - ey;
    std::wstring name = utf8_to_wide(item.find("name") ? item["name"].as_string() : "");
    POINT pt = { ex, ey };
    ClientToScreen(hwnd_.load(), &pt);
    HWND h = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, L"Edit", name.c_str(),
                             WS_POPUP | WS_VISIBLE | WS_BORDER | ES_AUTOHSCROLL | ES_CENTER,
                             pt.x, pt.y, ew, eh, hwnd_.load(), nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!h) return;
    SendMessageW(h, WM_SETFONT, (WPARAM)font_small_, 0);
    g_inline_edit_launcher = this;
    WNDPROC orig = (WNDPROC)SetWindowLongPtrW(h, GWLP_WNDPROC, (LONG_PTR)&Launcher::inline_edit_thunk);
    EditState st; st.orig = orig; st.is_cat = is_cat; st.finishing = false; st.item = item;
    edit_hwnds_.push_back(h);
    edit_states_.push_back(st);
    active_edit_ = h;
    SetForegroundWindow(h);
    SetFocus(h);
    SendMessageW(h, EM_SETSEL, 0, -1);
    pending_hide_ = false;
    keep_until_ = now_sec() + 3600;
}

inline void Launcher::finish_inline_rename(HWND hwnd, bool commit) {
    size_t slot = edit_hwnds_.size();
    for (size_t i = 0; i < edit_hwnds_.size(); ++i)
        if (edit_hwnds_[i] == hwnd) { slot = i; break; }
    if (slot == edit_hwnds_.size()) return;
    EditState st = edit_states_[slot];
    edit_hwnds_.erase(edit_hwnds_.begin() + slot);
    edit_states_.erase(edit_states_.begin() + slot);
    st.finishing = true;
    if (st.orig) SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)st.orig);
    std::wstring new_name;
    if (commit) {
        int n = (int)SendMessageW(hwnd, WM_GETTEXTLENGTH, 0, 0);
        std::vector<wchar_t> buf(n + 1, 0);
        SendMessageW(hwnd, WM_GETTEXT, (WPARAM)buf.size(), (LPARAM)buf.data());
        std::wstring raw(buf.data());
        size_t a = raw.find_first_not_of(L" \t\r\n");
        size_t b = raw.find_last_not_of(L" \t\r\n");
        if (a != std::wstring::npos) new_name = raw.substr(a, b - a + 1);
    }
    if (IsWindow(hwnd)) DestroyWindow(hwnd);
    if (active_edit_ == hwnd) active_edit_ = nullptr;
    keep_until_ = 0.0;
    invalidate();
    if (commit && !new_name.empty() && cbs_.rename_apply)
        cbs_.rename_apply(st.item, wide_to_utf8(new_name), st.is_cat);
}

} // namespace sp
