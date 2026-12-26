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
#include <vector>

namespace sp {

const char* g_menu_stage = "init";

struct MenuItem {
    std::string kind = "item"; // "item" | "sep" | "popup"
    std::string label;
    int id = 0;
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
    std::vector<MenuItem> items;
    std::vector<Rect> rects;
    int w = 0, h = 0, x = 0, y = 0, gutter = 0, hot = -1;
    MenuWin* parent = nullptr;
    int open_item = -1;
    bool folder = false;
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
        icon_size_ = (int)std::lround(16 * scale_);
        sep_h_ = std::max(3, (int)std::lround(9 * scale_));
        if (!br_bg_) br_bg_ = CreateSolidBrush(C_MENU_BG);
        if (!br_hot_) br_hot_ = CreateSolidBrush(C_MENU_HOT);
        if (!pen_sep_) pen_sep_ = CreatePen(PS_SOLID, 1, C_MENU_SEP);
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
        // 防止超长文件名把弹层撑成全屏白块：限制最大宽度，文字用省略号截断
        int cap_w = (int)std::lround(560 * scale_);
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

    MenuWin* open_menu_window(std::vector<MenuItem> items, int x, int y,
                              MenuWin* parent = nullptr, int parent_item = -1) {
        g_menu_stage = "open_menu_window";
        ensure_res();
        register_class();
        int W = 0, H = 0, vpad = 0, gutter = 0;
        std::vector<Rect> rects;
        layout(items, W, H, rects, vpad, gutter);
        Rect mon, work;
        if (!work_area_point(x, y, mon, work)) work_area(nullptr, mon, work);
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
            if (x + W > work.r - 2) x = std::max(work.l + 2, parent->x - W);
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
        UpdateWindow(h);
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
        for (size_t i = 0; i < entries.size() && i < 200; ++i) {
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

    MenuWin* open_sub(MenuWin* parent, int idx) {
        if (!parent || idx < 0 || idx >= (int)parent->items.size()) return nullptr;
        MenuItem& it = parent->items[idx];
        if (it.kind != "popup") return nullptr;
        if (!it.dir_path.empty() && !it.dir_loaded) {
            it.children = dir_children(utf8_to_wide(it.dir_path));
            it.dir_loaded = true;
        }
        if (it.children.empty()) return nullptr;
        int vpad = (int)std::lround(4 * scale_);
        Rect rc = parent->rects[idx];
        return open_menu_window(it.children, parent->x + parent->w - 1,
                                parent->y + rc.t - vpad, parent, idx);
    }

    // ---------- close / state ----------
    void close_after(MenuWin* keep) {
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
        ReleaseCapture();
        for (auto& m : menus_) {
            HWND h = m->hwnd;
            KillTimer(h, 9);
            if (IsWindow(h)) DestroyWindow(h);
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

    void hover() {
        g_menu_stage = "hover";
        int sx, sy; cursor(sx, sy);
        MenuWin* target = menu_at(sx, sy);
        if (!target) {
            for (auto& m : menus_) if (m->hot != -1) { m->hot = -1; InvalidateRect(m->hwnd, nullptr, TRUE); }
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
        if (!keep_child && !menus_.empty() && target != menus_.back().get()) close_after(target);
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
            if (m->hot != want) { m->hot = want; InvalidateRect(m->hwnd, nullptr, TRUE); }
        }
        if (!keep_child && it && idx >= 0 && it->kind == "popup" && it->enabled)
            open_sub(target, idx);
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
            close_after(leaf);
            for (auto& m : menus_) {
                int want = m.get() == leaf ? i : -1;
                if (m->hot != want) { m->hot = want; InvalidateRect(m->hwnd, nullptr, TRUE); }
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
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        HDC mem = CreateCompatibleDC(hdc);
        HBITMAP bm = CreateCompatibleBitmap(hdc, W, H);
        if (!mem || !bm) {
            if (bm) DeleteObject(bm);
            if (mem) DeleteDC(mem);
            EndPaint(hwnd, &ps);
            return;
        }
        HGDIOBJ old = SelectObject(mem, bm);
        RECT full = { 0, 0, W, H };
        FillRect(mem, &full, br_bg_);
        SetBkMode(mem, TRANSPARENT);
        HGDIOBJ oldf = SelectObject(mem, font_);
        for (int i = 0; i < (int)m->items.size() && i < (int)m->rects.size(); ++i) {
            const MenuItem& it = m->items[i];
            Rect rc = m->rects[i];
            if (rc.b < ps.rcPaint.top || rc.t > ps.rcPaint.bottom) continue;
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
                        HICON h = L_.icons_->icon(ip, true);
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
            RECT tr = { rc.l + m->gutter, rc.t, std::max(rc.l + m->gutter + 10, right), rc.b };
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
        SelectObject(mem, oldf);
        BitBlt(hdc, 0, 0, W, H, mem, 0, 0, SRCCOPY);
        SelectObject(mem, old);
        DeleteObject(bm);
        DeleteDC(mem);
        EndPaint(hwnd, &ps);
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
        case WM_MOUSEMOVE: self->hover(); return 0;
        case WM_LBUTTONDOWN: {
            self->hover();
            int sx, sy; self->cursor(sx, sy);
            MenuWin* t = self->menu_at(sx, sy);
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
        case WM_LBUTTONUP: self->click(); return 0;
        case WM_RBUTTONDOWN: self->finish(0); return 0;
        case WM_KEYDOWN: self->key((int)wp); return 0;
        case WM_TIMER:
            if (wp == 9 && (GetAsyncKeyState(VK_ESCAPE) & 0x8000)) self->finish(0);
            return 0;
        case WM_DESTROY: KillTimer(hwnd, 9); return 0;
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

    void run_modal(bool poll_out) {
        MSG msg;
        while (!done_) {
            if (poll_out) poll_outside();
            if (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                if (msg.message == WM_QUIT) break;
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            } else Sleep(4);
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
        MenuWin* fm = open_menu_window(rows, p.x, p.y);
        if (fm) fm->folder = true;
        if (!menus_.empty()) run_modal(false);
        close_all();
        busy_ = false;
        if (pick_.is_object()) {
            if (L_.cbs_.launch) L_.cbs_.launch(pick_);
            if (L_.mode_ == "docked") L_.request_hide(false);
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
            if (L_.cbs_.launch) L_.cbs_.launch(pick_);
            if (L_.mode_ == "docked") L_.request_hide(false);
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
                make_item("\u8d34\u8fb9\u9690\u85cf", 1022, L_.dock_on_),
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
        } else if (cmd == 1022) {
            bool v = !L_.dock_on_;
            L_.set_dock(v);
            if (!v && L_.mode_ == "docked") L_.leave_dock();
            if (h.on_dock_changed) h.on_dock_changed(v);
        } else if (cmd == 1) {
            if (h.ui_command) h.ui_command("newitem");
        } else if (cmd == 3) {
            L_.toggle_top_from_ui();
        } else if (cmd == 4) {
            bool v = !L_.dock_on_;
            L_.set_dock(v);
            if (!v && L_.mode_ == "docked") L_.leave_dock();
            if (h.on_dock_changed) h.on_dock_changed(v);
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
                make_item("\u8d34\u8fb9\u9690\u85cf", 1022, L_.dock_on_),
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
    HFONT font_ = nullptr, glyph_font_ = nullptr, emoji_font_ = nullptr;
    HBRUSH br_bg_ = nullptr, br_hot_ = nullptr;
    HPEN pen_sep_ = nullptr;
    double scale_ = 1.0;
    int gutter_ = 28, pad_r_ = 15, arrow_ = 20, row_h_ = 30, row_h_icon_ = 22, icon_size_ = 16, sep_h_ = 9;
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
