#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "store.hpp"
#include <windows.h>
#include <shellapi.h>
#include <algorithm>
#include <cmath>
#include <set>
#include <string>
#include <vector>

namespace sp {

// Layout constants (physical pixels at primary DPI, aligned with launcher_win.py)
static const int SP_GAP = 8;
static const int SP_VGAP = 24;
static const int SP_PAD = 14;
static const int SP_TOP_PAD = 30;
static const int SP_PEEK = 0;
static const int SP_EDGE = 8;
static const int SP_CORNER = 40;
static const int SP_SNAP_ZONE = 40;
static const int SP_BAND = 8;
static const int SP_HIDE_MARGIN = 24;

// 半透明分层窗口上图标/文字抗锯齿边缘的精确合成：
// UpdateLayeredWindow 使用 AC_SRC_ALPHA，要求 RGB 已预乘 alpha。
// 绘制缓冲区里图标/文字边缘像素 p = fg*t + base*(1-t)（不透明底板上的抗锯齿结果）；
// 先按各通道归一化估算前景覆盖度 t，再输出预乘 RGB 与 alpha：
//   a = base_a + (255 - base_a) * t
//   rgb = p - base * (1 - t) * (1 - base_a / 255)
// 这样 t=0 时等于半透明底板、t=1 时等于不透明前景，中间连续无硬边/毛边。
// 底板由像素所在位置（普通区 / 悬停高亮块）传入，避免凭颜色猜底板导致误判。
inline double edge_cover_channel(int p, int base) {
    double up = (255 - base) > 0 ? (double)(p - base) / (255 - base) : 0.0;
    double dn = base > 0 ? (double)(base - p) / base : 0.0;
    return std::max(0.0, std::max(up, dn));
}
inline void edge_composite(unsigned char& pb, unsigned char& pg, unsigned char& pr,
                           unsigned char& pa, int base_a,
                           int base_r, int base_g, int base_b) {
    double t = std::min(1.0, std::max(0.0,
        std::max(edge_cover_channel(pr, base_r),
                 std::max(edge_cover_channel(pg, base_g), edge_cover_channel(pb, base_b)))));
    double k = (1.0 - t) * (1.0 - base_a / 255.0);
    int nb = (int)std::lround(pb - base_b * k);
    int ng = (int)std::lround(pg - base_g * k);
    int nr = (int)std::lround(pr - base_r * k);
    auto clamp255 = [](int v) -> unsigned char {
        return (unsigned char)(v < 0 ? 0 : (v > 255 ? 255 : v));
    };
    pb = clamp255(nb); pg = clamp255(ng); pr = clamp255(nr);
    pa = (unsigned char)std::lround(base_a + (255 - base_a) * t);
}

// 图标缩放抗锯齿：GDI 默认 STRETCH_BLACKONWHITE 对 HICON 做点采样，
// 缩小到磁贴尺寸时边缘锯齿明显；HALFTONE 启用高质量重采样，且必须重置 brush origin。
inline int begin_halftone(HDC dc) {
    int old = SetStretchBltMode(dc, HALFTONE);
    SetBrushOrgEx(dc, 0, 0, nullptr);
    return old;
}
inline void end_halftone(HDC dc, int old) {
    if (old > 0) SetStretchBltMode(dc, old);
}

// COLORREF helpers
inline COLORREF sp_rgb(int r, int g, int b) { return (COLORREF)((b << 16) | (g << 8) | r); }
static const COLORREF C_BG = sp_rgb(30, 30, 34);
static const COLORREF C_TILE_SELECT = sp_rgb(78, 78, 88);
static const COLORREF C_TEXT = sp_rgb(238, 238, 242);
static const COLORREF C_ICON = sp_rgb(120, 190, 255);
static const COLORREF C_DRAG = sp_rgb(120, 190, 255);
static const COLORREF C_STOP = sp_rgb(240, 70, 70);
static const COLORREF C_EDIT_BG = sp_rgb(52, 52, 58);
static const COLORREF C_SUB = sp_rgb(150, 150, 160);
static const COLORREF C_MENU_BG = C_BG;
static const COLORREF C_MENU_HOT = sp_rgb(62, 62, 70);
static const COLORREF C_MENU_TEXT = C_TEXT;
static const COLORREF C_MENU_DISABLED = C_SUB;
static const COLORREF C_MENU_SEP = sp_rgb(58, 58, 66);
static const COLORREF C_MENU_ACCENT = C_ICON;
static const COLORREF C_MENU_ARROW = C_SUB;

inline bool real_directory(const std::wstring& p) {
    if (p.empty()) return false;
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

inline int alpha255(double v) {
    double x = 92;
    if (v > 100.0) x = v / 255.0 * 100.0;
    else x = v;
    return std::max(0, std::min(255, (int)std::lround(x / 100.0 * 255.0)));
}

struct Rect { int l, t, r, b; };

inline int monitor_dpi_from_handle(HMONITOR h, int fallback = 96) {
    if (!h) return fallback;
    typedef HRESULT(WINAPI *PFN_GetDpiForMonitor)(HMONITOR, int, UINT*, UINT*);
    static PFN_GetDpiForMonitor fn = nullptr;
    static bool looked = false;
    if (!looked) {
        looked = true;
        HMODULE sh = LoadLibraryW(L"shcore.dll");
        if (sh) fn = (PFN_GetDpiForMonitor)GetProcAddress(sh, "GetDpiForMonitor");
    }
    if (fn) {
        UINT x = 0, y = 0;
        if (SUCCEEDED(fn(h, 0, &x, &y)) && x) return (int)x;
    }
    return fallback;
}

inline int primary_dpi() {
    HMONITOR h = MonitorFromWindow(nullptr, MONITOR_DEFAULTTOPRIMARY);
    return monitor_dpi_from_handle(h, 96);
}

inline bool monitor_info_for(HMONITOR h, Rect& mon, Rect& work) {
    if (!h) return false;
    MONITORINFO mi;
    ZeroMemory(&mi, sizeof(mi));
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(h, &mi)) return false;
    mon = { mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right, mi.rcMonitor.bottom };
    work = { mi.rcWork.left, mi.rcWork.top, mi.rcWork.right, mi.rcWork.bottom };
    return true;
}

inline HMONITOR monitor_for_point(int x, int y) {
    POINT p = { x, y };
    return MonitorFromPoint(p, MONITOR_DEFAULTTONEAREST);
}

inline int monitor_dpi_for_point(int x, int y) {
    return monitor_dpi_from_handle(monitor_for_point(x, y), primary_dpi());
}

inline int window_dpi(HWND hwnd) {
    if (hwnd && IsWindow(hwnd)) {
        typedef UINT(WINAPI *PFN_GetDpiForWindow)(HWND);
        static PFN_GetDpiForWindow fn = nullptr;
        static bool looked = false;
        if (!looked) {
            looked = true;
            fn = (PFN_GetDpiForWindow)GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow");
        }
        if (fn) {
            UINT d = fn(hwnd);
            if (d) return (int)d;
        }
    }
    POINT p = { 0, 0 };
    GetCursorPos(&p);
    return monitor_dpi_for_point(p.x, p.y);
}

// Monitor that owns the window, falling back to primary.
inline HMONITOR monitor_for_window(HWND hwnd) {
    HMONITOR h = hwnd && IsWindow(hwnd) ? MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST) : nullptr;
    return h ? h : MonitorFromWindow(nullptr, MONITOR_DEFAULTTOPRIMARY);
}

inline bool work_area(HWND hwnd, Rect& mon, Rect& work) {
    return monitor_info_for(monitor_for_window(hwnd), mon, work);
}

inline bool work_area_point(int x, int y, Rect& mon, Rect& work) {
    return monitor_info_for(monitor_for_point(x, y), mon, work);
}

// Seam edges: edges facing another monitor (must not dock/slide there).
inline std::set<std::string> seam_edges(HWND hwnd) {
    std::set<std::string> seams;
    HMONITOR hmon = monitor_for_window(hwnd);
    Rect r, wr;
    if (!monitor_info_for(hmon, r, wr)) return seams;
    struct Ctx { HMONITOR self; Rect r; std::set<std::string>* seams; } ctx = { hmon, r, &seams };
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR h, HDC, LPRECT, LPARAM lp) -> BOOL {
        Ctx* c = (Ctx*)lp;
        if (h == c->self) return TRUE;
        Rect om, ow;
        if (!monitor_info_for(h, om, ow)) return TRUE;
        bool v_overlap = om.t < c->r.b && om.b > c->r.t;
        bool h_overlap = om.l < c->r.r && om.r > c->r.l;
        if (v_overlap) {
            if (om.r <= c->r.l) c->seams->insert("left");
            if (om.l >= c->r.r) c->seams->insert("right");
        }
        if (h_overlap) {
            if (om.b <= c->r.t) c->seams->insert("top");
            if (om.t >= c->r.b) c->seams->insert("bottom");
        }
        return TRUE;
    }, (LPARAM)&ctx);
    return seams;
}

// Returns (shown position, hidden position) for the top-left corner.
inline void dock_targets(const std::string& edge, const Rect& work, int screen_bottom_y,
                         int ww, int wh, int peek, int margin, int along,
                         int& show_x, int& show_y, int& hide_x, int& hide_y) {
    int cx = work.l + ((work.r - work.l) - ww) / 2;
    int cy = work.t + ((work.b - work.t) - wh) / 2;
    if (along != INT_MIN) {
        if (edge == "top" || edge == "bottom")
            cx = std::max(work.l, std::min(along, work.r - ww));
        else
            cy = std::max(work.t, std::min(along, work.b - wh));
    }
    if (edge == "top") {
        show_x = cx; show_y = work.t + margin;
        hide_x = cx; hide_y = work.t - wh + peek;
    } else if (edge == "bottom") {
        show_x = cx; show_y = work.b - wh - margin;
        hide_x = cx; hide_y = screen_bottom_y - peek;
    } else if (edge == "left") {
        show_x = work.l + margin; show_y = cy;
        hide_x = work.l - ww + peek; hide_y = cy;
    } else {
        show_x = work.r - ww - margin; show_y = cy;
        hide_x = work.r - peek; hide_y = cy;
    }
}

inline std::string nearest_edge(int l, int t, int ww, int wh, const Rect& work,
                                int zone, const std::set<std::string>& seams) {
    int dtop = t - work.t;
    int dbottom = work.b - (t + wh);
    int dleft = l - work.l;
    int dright = work.r - (l + ww);
    std::string best;
    int best_d = INT_MAX;
    auto consider = [&](const char* name, int d) {
        if (seams.count(name)) return;
        if (d < best_d) { best_d = d; best = name; }
    };
    consider("top", dtop);
    consider("bottom", dbottom);
    consider("left", dleft);
    consider("right", dright);
    return best_d <= zone ? best : std::string();
}

inline bool in_trigger(const std::string& edge, int mx, int my, const Rect& work,
                       int ex, int ey, int ww, int wh, int band) {
    if (edge == "top")
        return work.t <= my && my <= work.t + band && ex - 30 <= mx && mx <= ex + ww + 30;
    if (edge == "bottom")
        return work.b - band <= my && my <= work.b && ex - 30 <= mx && mx <= ex + ww + 30;
    if (edge == "left")
        return work.l <= mx && mx <= work.l + band && ey - 30 <= my && my <= ey + wh + 30;
    return work.r - band <= mx && mx <= work.r && ey - 30 <= my && my <= ey + wh + 30;
}

// 鼠标快速划过窄触发带时，两个轮询采样点可能都落在带外；
// 对 (ax,ay)->(bx,by) 线段按约 2px 步长补采，判断是否真实穿过触发带。
inline bool crosses_trigger(const std::string& edge, int ax, int ay, int bx, int by,
                            const Rect& work, int ex, int ey, int ww, int wh, int band) {
    int dx = bx - ax, dy = by - ay;
    int n = std::min<int>(128, std::max<int>(std::abs(dx), std::abs(dy)) / 2);
    for (int i = 1; i < n; ++i) {
        int x = ax + dx * i / n;
        int y = ay + dy * i / n;
        if (in_trigger(edge, x, y, work, ex, ey, ww, wh, band)) return true;
    }
    return false;
}

// Default colored icon PNG mapping, aligned with default_icon_png() in launcher_win.py.
inline std::wstring default_icon_png(const std::wstring& plugin_dir, const Json& item,
                                     const std::wstring& icon_hint) {
    std::wstring hay = icon_hint + L" " + utf8_to_wide(item.find("name") ? item["name"].as_string() : "")
                       + L" " + utf8_to_wide(item.find("value") ? item["value"].as_string() : "");
    std::transform(hay.begin(), hay.end(), hay.begin(), ::towlower);
    std::wstring low = icon_hint;
    std::transform(low.begin(), low.end(), low.begin(), ::towlower);
    std::wstring tag;
    if (low.size() > 3 && low.substr(0, 3) == L"ph:") tag = low.substr(3);

    // 新机图标基线：与本机当前保留的图标一致（icons 下 4 个 + system_icons 下 25 个彩色 emoji PNG），
    // 不再引用已删除的 action/search/shell/url.png；占位图标改用语义对应的彩色 emoji PNG。
    struct Pair { const wchar_t* key; const wchar_t* png; };
    static const Pair ph[] = {
        {L"search", L"system_icons/emoji_1f50d.png"},
        {L"folder", L"folder.png"},
        {L"globe", L"system_icons/emoji_1f310.png"},
        {L"web", L"system_icons/emoji_1f310.png"},
        {L"desktop", L"system_icons/emoji_1f5a5.png"},
        {L"screenshot", L"system_icons/emoji_1f4f7.png"},
        {L"code", L"script.png"}, {L"terminal", L"script.png"}, {L"github", L"script.png"},
        {L"play", L"system_icons/emoji_1f680.png"},
        {L"note", L"app.png"}, {L"file", L"app.png"},
        {L"text", L"app.png"}, {L"app-window", L"app.png"}, {L"app", L"app.png"},
    };
    std::wstring fn;
    if (!tag.empty() && tag != L"terminal") {
        for (const auto& p : ph) if (tag == p.key) { fn = p.png; break; }
    }
    if (fn.empty()) {
        std::string kind = item.find("kind") ? item["kind"].as_string() : "";
        struct KP { const char* kind; const wchar_t* png; };
        static const KP kp[] = {
            {"app", L"app.png"}, {"folder", L"folder.png"},
            {"url", L"system_icons/emoji_1f310.png"},
            {"action", L"system_icons/emoji_1f680.png"},
            {"script", L"script.png"}, {"hotkey", L"hotkey.png"},
            {"shell", L"system_icons/emoji_1f5a5.png"},
            {"search", L"system_icons/emoji_1f50d.png"},
        };
        for (const auto& p : kp) if (kind == p.kind) { fn = p.png; break; }
    }
    if (fn.empty()) {
        for (const auto& p : ph) if (hay.find(p.key) != std::wstring::npos) { fn = p.png; break; }
    }
    if (fn.empty()) fn = L"app.png";
    std::wstring full = (fn.find(L"/") != std::wstring::npos)
        ? join_path(plugin_dir, fn)
        : join_path(join_path(plugin_dir, L"icons"), fn);
    return file_exists(full) ? full : std::wstring();
}

// Segoe MDL2 glyph fallback, aligned with glyph() in launcher_win.py.
inline std::wstring fallback_glyph(const Json& item, const std::wstring& icon_hint) {
    std::wstring hay = icon_hint + L" " + utf8_to_wide(item.find("name") ? item["name"].as_string() : "")
                       + L" " + utf8_to_wide(item.find("value") ? item["value"].as_string() : "");
    std::transform(hay.begin(), hay.end(), hay.begin(), ::towlower);
    struct Pair { const wchar_t* key; wchar_t ch; };
    static const Pair order[] = {
        {L"github", 0xE943}, {L"screenshot", 0xE7C5}, {L"download", 0xE896},
        {L"setting", 0xE713}, {L"terminal", 0xE7F8}, {L"mail", 0xE715},
        {L"envelope", 0xE715}, {L"music", 0xE8D6}, {L"play", 0xE768},
        {L"star", 0xE734}, {L"search", 0xE721}, {L"code", 0xE943},
        {L"folder", 0xE8B7}, {L"desktop", 0xE7C5}, {L"globe", 0xE774},
        {L"web", 0xE774}, {L"note", 0xE8A5}, {L"file", 0xE8A5},
        {L"text", 0xE8A5}, {L"app", 0xE7B4},
    };
    for (const auto& p : order) if (hay.find(p.key) != std::wstring::npos) return std::wstring(1, p.ch);
    std::string kind = item.find("kind") ? item["kind"].as_string() : "";
    wchar_t ch = 0xE8A5;
    if (kind == "app") ch = 0xE7B4;
    else if (kind == "folder") ch = 0xE8B7;
    else if (kind == "url") ch = 0xE774;
    else if (kind == "action" || kind == "script" || kind == "hotkey") ch = 0xE7F8;
    return std::wstring(1, ch);
}

} // namespace sp
