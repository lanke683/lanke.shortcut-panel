#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "store.hpp"
#include "geom.hpp"
#include "icons.hpp"
#include <windows.h>
#include <commdlg.h>
#include <gdiplus.h>
#include <algorithm>
#include <functional>
#include <map>
#include <memory>
#include <thread>
#include <unordered_map>
#include <string>
#include <vector>

namespace sp {

struct IconEntry {
    std::string value;
    std::string label;
    std::wstring emoji;
    std::wstring file;
};

inline std::string icon_key(const std::string& value, const std::wstring& plugin_dir) {
    if (value.empty()) return "";
    if (value.find("img:") != 0) return value;
    std::wstring p = utf8_to_wide(value.substr(4));
    wchar_t full[MAX_PATH] = {0};
    if (GetFullPathNameW(p.c_str(), MAX_PATH, full, nullptr) && full[0]) p = full;
    if (!plugin_dir.empty()) {
        wchar_t pd[MAX_PATH] = {0};
        if (GetFullPathNameW(plugin_dir.c_str(), MAX_PATH, pd, nullptr) && pd[0]) {
            std::wstring a = p, b = pd;
            std::transform(a.begin(), a.end(), a.begin(), ::towlower);
            std::transform(b.begin(), b.end(), b.begin(), ::towlower);
            if (b.back() != L'\\') b += L'\\';
            if (a.size() > b.size() && a.compare(0, b.size(), b) == 0) {
                std::wstring rel = p.substr(b.size());
                std::replace(rel.begin(), rel.end(), L'\\', L'/');
                std::transform(rel.begin(), rel.end(), rel.begin(), ::towlower);
                return "img:" + wide_to_utf8(rel);
            }
        }
    }
    size_t slash = p.find_last_of(L"\\/");
    std::wstring nm = slash == std::wstring::npos ? p : p.substr(slash + 1);
    std::transform(nm.begin(), nm.end(), nm.begin(), ::towlower);
    return "img:" + wide_to_utf8(nm);
}

inline std::wstring pick_file_dialog(const std::wstring& title, const std::wstring& filter,
                                     const std::wstring& initial_dir = L"", const std::wstring& prefill = L"") {
    wchar_t buf[4096];
    if (!prefill.empty()) wcsncpy(buf, prefill.c_str(), 4095);
    else buf[0] = 0;
    OPENFILENAMEW ofn;
    ZeroMemory(&ofn, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.lpstrFilter = filter.c_str();
    ofn.lpstrFile = buf;
    ofn.nMaxFile = 4096;
    ofn.lpstrTitle = title.c_str();
    ofn.lpstrInitialDir = initial_dir.empty() ? nullptr : initial_dir.c_str();
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_EXPLORER | OFN_LONGNAMES;
    return GetOpenFileNameW(&ofn) ? std::wstring(buf) : std::wstring();
}

inline std::vector<std::string> load_deleted_icons(Store& store) {
    Json j = store.load_json(L"deleted_icons.json");
    std::vector<std::string> out;
    if (j.is_object() && j.find("deleted") && j["deleted"].is_array()) {
        for (const auto& v : j["deleted"].arr) if (v.is_string()) out.push_back(v.str);
    } else if (j.is_array()) {
        for (const auto& v : j.arr) if (v.is_string()) out.push_back(v.str);
    }
    return out;
}

inline bool delete_icon_logical(Store& store, const std::string& value, const std::wstring& plugin_dir) {
    std::string key = icon_key(value, plugin_dir);
    if (key.empty()) return false;
    std::vector<std::string> keys = load_deleted_icons(store);
    if (std::find(keys.begin(), keys.end(), key) == keys.end()) keys.push_back(key);
    std::sort(keys.begin(), keys.end());
    Json d = Json::object();
    d["deleted"] = Json::array();
    for (const auto& k : keys) d["deleted"].push(Json::string(k));
    return store.save_json(L"deleted_icons.json", d);
}

inline std::vector<IconEntry> build_icon_entries(Store& store, const std::wstring& plugin_dir) {
    static const struct { const char* emoji; const char* label; } EMOJI[] = {
        {"\xf0\x9f\x8c\x90", "\xe7\xbd\x91\xe9\xa1\xb5/\xe6\xb5\x8f\xe8\xa7\x88\xe5\x99\xa8"},
        {"\xf0\x9f\x94\x8d", "\xe6\x90\x9c\xe7\xb4\xa2"},
        {"\xe2\x9c\x89\xef\xb8\x8f", "\xe9\x82\xae\xe4\xbb\xb6"},
        {"\xf0\x9f\x92\xac", "\xe8\x81\x8a\xe5\xa4\xa9/\xe5\xbe\xae\xe4\xbf\xa1"},
        {"\xf0\x9f\x93\xba", "\xe8\xa7\x86\xe9\xa2\x91/B\xe7\xab\x99"},
        {"\xf0\x9f\x8e\xb5", "\xe9\x9f\xb3\xe4\xb9\x90"},
        {"\xf0\x9f\x8e\xae", "\xe6\xb8\xb8\xe6\x88\x8f"},
        {"\xf0\x9f\x93\xb7", "\xe5\x9b\xbe\xe7\x89\x87/\xe7\x9b\xb8\xe6\x9c\xba"},
        {"\xf0\x9f\x93\x81", "\xe6\x96\x87\xe4\xbb\xb6\xe5\xa4\xb9"},
        {"\xf0\x9f\x93\x84", "\xe6\x96\x87\xe6\xa1\xa3"},
        {"\xf0\x9f\x93\x9a", "\xe4\xb9\xa6\xe7\xb1\x8d/\xe9\x98\x85\xe8\xaf\xbb"},
        {"\xf0\x9f\x9b\x92", "\xe8\xb4\xad\xe7\x89\xa9/\xe7\x94\xb5\xe5\x95\x86"},
        {"\xf0\x9f\x92\xb0", "\xe9\x87\x91\xe8\x9e\x8d/\xe4\xba\xa4\xe6\x98\x93"},
        {"\xf0\x9f\x93\x88", "\xe8\x82\xa1\xe7\xa5\xa8/\xe8\xa1\x8c\xe6\x83\x85"},
        {"\xf0\x9f\xa4\x96", "AI/\xe5\x8a\xa9\xe6\x89\x8b"},
        {"\xf0\x9f\x92\xbb", "\xe7\xbc\x96\xe7\xa8\x8b/\xe5\xbc\x80\xe5\x8f\x91"},
        {"\xe2\x98\x81\xef\xb8\x8f", "\xe4\xba\x91\xe7\x9b\x98"},
        {"\xe2\xad\x90", "\xe6\x94\xb6\xe8\x97\x8f"},
        {"\xf0\x9f\x94\xa7", "\xe5\xb7\xa5\xe5\x85\xb7/\xe8\xae\xbe\xe7\xbd\xae"},
        {"\xf0\x9f\x93\x8c", "\xe7\xbd\xae\xe9\xa1\xb6/\xe6\xa0\x87\xe8\xae\xb0"},
        {"\xf0\x9f\x9a\x80", "\xe5\x90\xaf\xe5\x8a\xa8/\xe5\x8a\xa0\xe9\x80\x9f"},
        {"\xf0\x9f\x97\xba\xef\xb8\x8f", "\xe5\x9c\xb0\xe5\x9b\xbe/\xe5\xaf\xbc\xe8\x88\xaa"},
        {"\xf0\x9f\x93\xb0", "\xe6\x96\xb0\xe9\x97\xbb/\xe8\xb5\x84\xe8\xae\xaf"},
        {"\xf0\x9f\x96\xa5\xef\xb8\x8f", "\xe7\x94\xb5\xe8\x84\x91/\xe7\xb3\xbb\xe7\xbb\x9f"},
        {"\xf0\x9f\x8e\xac", "\xe5\xbd\xb1\xe8\xa7\x86"},
    };
    std::vector<IconEntry> out;
    out.push_back(IconEntry{"", "\xef\xbc\x88\xe4\xb8\x8d\xe9\x80\x89\xe6\x8b\xa9\xef\xbc\x89", L"", L""});
    for (const auto& e : EMOJI) {
        IconEntry ie;
        ie.value = std::string("ic:") + e.emoji;
        ie.label = std::string(e.emoji) + " " + e.label;
        ie.emoji = utf8_to_wide(e.emoji);
        out.push_back(ie);
    }
    struct DirSpec { const wchar_t* dir; const char* prefix; };
    const DirSpec dirs[] = {
        {L"brand_icons", "\xe2\x97\x86 "}, {L"system_icons", "\xe2\x96\xa3 "}, {L"icons", ""}
    };
    for (const auto& ds : dirs) {
        std::wstring d = join_path(plugin_dir, ds.dir);
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW(join_path(d, L"*.png").c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                // emoji_<hex>.png 是 ic: 彩色 emoji 的绘制资源，不作为独立图标重复列出
                if (_wcsnicmp(fd.cFileName, L"emoji_", 6) == 0) continue;
                std::wstring full = join_path(d, fd.cFileName);
                std::wstring nm = fd.cFileName;
                size_t dot = nm.find_last_of(L'.');
                if (dot != std::wstring::npos) nm = nm.substr(0, dot);
                IconEntry ie;
                ie.value = "img:" + wide_to_utf8(full);
                ie.label = std::string(ds.prefix) + wide_to_utf8(nm);
                ie.file = full;
                out.push_back(ie);
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
    }
    std::wstring ud = store.user_icons_dir();
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(join_path(ud, L"*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        std::vector<std::wstring> names;
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            std::wstring n = fd.cFileName;
            std::transform(n.begin(), n.end(), n.begin(), ::towlower);
            if (n.size() > 4 && (n.substr(n.size() - 4) == L".png" || n.substr(n.size() - 4) == L".jpg" ||
                                 n.substr(n.size() - 5) == L".jpeg" || n.substr(n.size() - 4) == L".gif" ||
                                 n.substr(n.size() - 4) == L".bmp" || n.substr(n.size() - 4) == L".ico"))
                names.push_back(fd.cFileName);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
        std::sort(names.begin(), names.end());
        for (const auto& fn : names) {
            std::wstring full = join_path(ud, fn);
            std::wstring nm = fn;
            size_t dot = nm.find_last_of(L'.');
            if (dot != std::wstring::npos) nm = nm.substr(0, dot);
            size_t k = 0;
            while (k < nm.size() && nm[k] >= L'0' && nm[k] <= L'9') ++k;
            if (k && k < nm.size() && nm[k] == L'_') nm = nm.substr(k + 1);
            IconEntry ie;
            ie.value = "img:" + wide_to_utf8(full);
            ie.label = "\xe2\x98\x85 " + wide_to_utf8(nm);
            ie.file = full;
            out.push_back(ie);
        }
    }
    std::vector<std::string> deleted = load_deleted_icons(store);
    std::vector<IconEntry> filtered;
    for (auto& e : out) {
        if (e.value.empty()) { filtered.push_back(e); continue; }
        std::string k = icon_key(e.value, plugin_dir);
        if (std::find(deleted.begin(), deleted.end(), k) == deleted.end()) filtered.push_back(e);
    }
    return filtered;
}

// 与 Python 版 icon_grid.py 一致的深色原生窗口图标选择器
// 布局常量以 192 DPI 为基准（与 launcher.hpp 的 REF_DPI 一致），
// 按当前主屏 DPI 等比缩放，避免新机在不同缩放下窗口/图标/文字比例失调。
class IconPickerState {
public:
    static const int PICKER_REF_DPI = 192;

    IconPickerState(Store& store, std::wstring plugin_dir, std::string current)
        : store_(store), plugin_dir_(std::move(plugin_dir)), current_(std::move(current)) {
        scale_ = std::max(0.25, std::min(4.0, primary_dpi() / (double)PICKER_REF_DPI));
        w_ = S(BASE_W);
        h_ = S(BASE_H);
        entries_ = build_icon_entries(store_, plugin_dir_);
        selected_ = current_;
        apply_filter();
    }
    int S(int v) const { return std::max(1, (int)std::lround(v * scale_)); }

    std::string show(HWND /*owner*/) {
        RpcHost::debug("[cpp-picker] show enter");
        ULONG_PTR gdi_tok = 0;
        Gdiplus::GdiplusStartupInput si;
        bool gdi_ok = (Gdiplus::GdiplusStartup(&gdi_tok, &si, nullptr) == Gdiplus::Ok);
        make_fonts();
        WNDCLASSW wc; ZeroMemory(&wc, sizeof(wc));
        wc.lpfnWndProc = &IconPickerState::wndproc;
        wc.lpszClassName = L"SP_ICON_PICKER_CPP";
        wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
        wc.hbrBackground = nullptr;
        wc.style = CS_HREDRAW | CS_VREDRAW;
        RegisterClassW(&wc);

        RECT rc = {0, 0, w_, h_};
        AdjustWindowRectEx(&rc, WS_OVERLAPPEDWINDOW, FALSE, 0);
        int ww = rc.right - rc.left, wh = rc.bottom - rc.top;
        int sx = GetSystemMetrics(SM_CXSCREEN), sy = GetSystemMetrics(SM_CYSCREEN);
        int x = std::max(0, (sx - ww) / 2), y = std::max(0, (sy - wh) / 2);
        // 隐藏的 Static owner：不进任务栏 / Alt+Tab，但保留原生标题栏与边框
        HWND owner = CreateWindowExW(WS_EX_TOOLWINDOW, L"Static", L"", WS_POPUP,
                                     0, 0, 0, 0, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        HWND hwnd = CreateWindowExW(WS_EX_TOPMOST, wc.lpszClassName, L"选择已上传的图标",
                                    WS_OVERLAPPEDWINDOW, x, y, ww, wh, owner, nullptr,
                                    GetModuleHandleW(nullptr), this);
        if (!hwnd) {
            RpcHost::debug("[cpp-picker] create failed");
            if (owner) DestroyWindow(owner);
            clear_fonts();
            if (gdi_ok) Gdiplus::GdiplusShutdown(gdi_tok);
            return "";
        }
        hwnd_ = hwnd;
        // 标题栏图标：取 WinShun 主程序图标，与表单一致
        HICON ws_icon = find_winshun_icon();
        if (ws_icon) {
            SendMessageW(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)ws_icon);
            SendMessageW(hwnd, WM_SETICON, ICON_BIG, (LPARAM)ws_icon);
        }
        // 深色标题栏：必须显式 LoadLibraryW，仅 GetModuleHandleW 时 dwmapi.dll 可能未加载，
        // 导致属性根本没设置（表现为客户区深色、原生标题栏仍是白色）。
        typedef HRESULT (WINAPI *PFN_DwmSetWindowAttribute)(HWND, DWORD, LPCVOID, DWORD);
        HMODULE dwm_mod = LoadLibraryW(L"dwmapi.dll");
        PFN_DwmSetWindowAttribute dwm = dwm_mod
            ? (PFN_DwmSetWindowAttribute)GetProcAddress(dwm_mod, "DwmSetWindowAttribute") : nullptr;
        auto apply_dark_title = [&]() {
            if (!dwm) return;
            int dark = 1;
            dwm(hwnd, 20, &dark, sizeof(dark)); // DWMWA_USE_IMMERSIVE_DARK_MODE (Win10 20H1+/Win11)
            dwm(hwnd, 19, &dark, sizeof(dark)); // 旧版 Win10 兼容
        };
        apply_dark_title();
        ShowWindow(hwnd, SW_SHOW);
        // 部分 Win10 在窗口显示前设置 DWM 属性不生效，显示后再设一次并刷新非客户区
        apply_dark_title();
        if (dwm) {
            DWORD border  = 0xFF000000 | C_BORDER();
            DWORD caption = 0xFF000000 | C_BG();
            DWORD text    = 0xFF000000 | C_TEXT();
            dwm(hwnd, 34, &border, sizeof(border));   // DWMWA_BORDER_COLOR (Win11)
            dwm(hwnd, 35, &caption, sizeof(caption)); // DWMWA_CAPTION_COLOR (Win11)
            dwm(hwnd, 36, &text, sizeof(text));       // DWMWA_TEXT_COLOR (Win11)
            RedrawWindow(hwnd, nullptr, nullptr, RDW_FRAME | RDW_INVALIDATE | RDW_UPDATENOW);
        }
        UpdateWindow(hwnd);
        SetFocus(hwnd);
        RpcHost::debug("[cpp-picker] ready entries=" + std::to_string((int)shown_.size()));

        MSG msg;
        // 只接收本选择器窗口消息，避免跨线程 SendMessage 与面板/弹层互相等待
        while (!done_ && IsWindow(hwnd)) {
            if (PeekMessageW(&msg, hwnd, 0, 0, PM_REMOVE)) {
                if (msg.message == WM_QUIT) break;
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            } else Sleep(4);
        }
        RpcHost::debug("[cpp-picker] close result=" + result_);
        if (IsWindow(hwnd)) DestroyWindow(hwnd);
        if (owner && IsWindow(owner)) DestroyWindow(owner);
        hwnd_ = nullptr;
        bmp_cache_.clear();
        clear_fonts();
        if (gdi_ok) Gdiplus::GdiplusShutdown(gdi_tok);
        return result_;
    }

private:
    // ---- 配色（与 Python 版 icon_grid.py 一致）----
    static COLORREF C_BG()          { return RGB(30, 30, 34); }
    static COLORREF C_INPUT_BG()    { return RGB(52, 52, 58); }
    static COLORREF C_TEXT()        { return RGB(238, 238, 242); }
    static COLORREF C_DIM()         { return RGB(150, 150, 160); }
    static COLORREF C_BORDER()      { return RGB(58, 58, 66); }
    static COLORREF C_CELL_HOVER()  { return RGB(62, 62, 70); }
    static COLORREF C_CELL_SEL()    { return RGB(56, 110, 116); }
    static COLORREF C_ACCENT()      { return RGB(64, 121, 126); }
    static COLORREF C_ACCENT_HOVER(){ return RGB(76, 142, 148); }
    static COLORREF C_BTN_BG()      { return RGB(52, 52, 58); }
    static COLORREF C_BTN_HOVER()   { return RGB(62, 62, 70); }
    static COLORREF C_SCR_BG()      { return RGB(38, 38, 43); }
    static COLORREF C_SCR_THUMB()   { return RGB(90, 90, 100); }
    static COLORREF C_ICON()        { return RGB(120, 190, 255); }

    // ---- 布局 ----
    static const int BASE_W = 700, BASE_H = 820;
    static const int SEARCH_H = 88, FOOTER_H = 76, PAD = 24;
    static const int SCROLL_W = 18, SCR_ARROW = 24;
    static const int COLS = 5, CELL_H = 128, CELL_GAP = 8;
    static const int ICON_SIDE = 76, NAME_H = 30, GRID_PAD_BOTTOM = 16;
    static const int GRID_X = PAD, GRID_Y = SEARCH_H;

    struct Hit {
        int kind = 0;   // 0 none, 1 search, 2 btn, 3 scr, 4 cell, 5 dlgmask
        int idx = -1;
        std::string name;
        bool operator==(const Hit& o) const { return kind == o.kind && idx == o.idx && name == o.name; }
        bool operator!=(const Hit& o) const { return !(*this == o); }
    };
    struct Confirm {
        bool open = false;
        bool failed = false;
        std::string val;
        std::wstring title;
    };

    Store& store_;
    std::wstring plugin_dir_;
    std::string current_;
    std::vector<IconEntry> entries_, shown_;
    std::string selected_, result_;
    HWND hwnd_ = nullptr;
    double scale_ = 1.0;
    int w_ = BASE_W, h_ = BASE_H;
    int cell_w_ = 0, rows_ = 1, max_scroll_ = 0, scroll_ = 0;
    std::wstring query_;
    Hit hover_, pressed_;
    bool drag_thumb_ = false, drag_lock_ = false, done_ = false;
    int drag_start_y_ = 0, drag_start_scroll_ = 0;
    Confirm confirm_;
    HFONT font_name_ = nullptr, font_mdl2_ = nullptr, font_emoji_ = nullptr;
    std::unordered_map<std::wstring, std::unique_ptr<Gdiplus::Bitmap> > bmp_cache_;

    void make_fonts() {
        font_name_ = CreateFontW(-S(19), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
                                 OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                 DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
        font_mdl2_ = CreateFontW(-S(ICON_SIDE), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
                                 OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                 DEFAULT_PITCH | FF_DONTCARE, L"Segoe MDL2 Assets");
        font_emoji_ = CreateFontW(-S(ICON_SIDE), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
                                  OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                  DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI Emoji");
    }
    void clear_fonts() {
        if (font_name_) DeleteObject(font_name_);
        if (font_mdl2_) DeleteObject(font_mdl2_);
        if (font_emoji_) DeleteObject(font_emoji_);
        font_name_ = font_mdl2_ = font_emoji_ = nullptr;
    }
    static HICON find_winshun_icon() {
        static HICON cached = nullptr;
        static bool tried = false;
        if (tried) return cached;
        tried = true;
        const char* path = getenv("PATH");
        if (!path) return nullptr;
        std::string p(path), low = p;
        std::transform(low.begin(), low.end(), low.begin(), ::tolower);
        size_t pos = 0;
        while (pos < p.size()) {
            size_t end = p.find(';', pos);
            if (end == std::string::npos) end = p.size();
            std::string part = p.substr(pos, end - pos);
            std::string lpart = low.substr(pos, end - pos);
            while (!lpart.empty() && (lpart.back() == '\\' || lpart.back() == '/')) {
                part.pop_back(); lpart.pop_back();
            }
            if (lpart.size() > 4 && lpart.substr(lpart.size() - 4) == "\\bin" && lpart.find("winshun") != std::string::npos) {
                std::string exe = part.substr(0, part.size() - 4) + "\\WinShun.exe";
                cached = ExtractIconW(nullptr, utf8_to_wide(exe).c_str(), 0);
                break;
            }
            pos = end + 1;
        }
        return cached;
    }

    static std::wstring label_of(const std::string& label) {
        std::wstring t = utf8_to_wide(label);
        size_t a = t.find_first_not_of(L" \t");
        if (a == std::wstring::npos) return L"";
        t = t.substr(a);
        size_t sp = t.find(L' ');
        if (sp != std::wstring::npos) {
            std::wstring rest = t.substr(sp + 1);
            size_t b = rest.find_first_not_of(L" \t");
            if (b != std::wstring::npos) return rest.substr(b);
        }
        return t;
    }
    static std::wstring to_lower(std::wstring s) {
        std::transform(s.begin(), s.end(), s.begin(), ::towlower);
        return s;
    }
    static RECT mkrect(int l, int t, int r, int b) { RECT rc = {l, t, r, b}; return rc; }
    static bool in_rect(int x, int y, const RECT& r) {
        return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
    }
    static void fill_rect(HDC dc, const RECT& r, COLORREF c) {
        HBRUSH br = CreateSolidBrush(c);
        FillRect(dc, &r, br);
        DeleteObject(br);
    }
    static void round_rect(HDC dc, const RECT& r, int w, int h, COLORREF fill, COLORREF pen_color) {
        HBRUSH br = CreateSolidBrush(fill);
        HPEN pen = CreatePen(PS_SOLID, 1, pen_color);
        HGDIOBJ ob = SelectObject(dc, br), op = SelectObject(dc, pen);
        RoundRect(dc, r.left, r.top, r.right, r.bottom, w, h);
        SelectObject(dc, op); SelectObject(dc, ob);
        DeleteObject(pen); DeleteObject(br);
    }
    static void text_in(HDC dc, const RECT& r, const std::wstring& s, COLORREF color, UINT flags) {
        SetTextColor(dc, color);
        DrawTextW(dc, s.c_str(), -1, (LPRECT)&r, flags);
    }

    void layout() {
        cell_w_ = std::max(S(40), (w_ - S(PAD) * 2 - S(SCROLL_W)) / COLS);
        int grid_h = std::max(0, h_ - S(FOOTER_H) - S(GRID_Y) - S(GRID_PAD_BOTTOM));
        rows_ = std::max(1, grid_h / S(CELL_H));
        int total_rows = ((int)shown_.size() + COLS - 1) / COLS;
        max_scroll_ = std::max(0, total_rows - rows_);
        if (scroll_ > max_scroll_) scroll_ = max_scroll_;
    }
    std::vector<std::pair<int, RECT> > cell_rects() const {
        std::vector<std::pair<int, RECT> > out;
        int n = (int)shown_.size(), first = scroll_ * COLS;
        for (int r = 0; r < rows_; ++r) {
            for (int c = 0; c < COLS; ++c) {
                int idx = first + r * COLS + c;
                if (idx >= n) break;
                int x0 = S(GRID_X) + c * cell_w_, y0 = S(GRID_Y) + r * S(CELL_H);
                out.push_back(std::make_pair(idx, mkrect(x0, y0, x0 + cell_w_, y0 + S(CELL_H))));
            }
        }
        return out;
    }
    RECT scr_rect() const {
        return mkrect(w_ - S(PAD) - S(SCROLL_W), S(GRID_Y), w_ - S(PAD), S(GRID_Y) + rows_ * S(CELL_H));
    }
    RECT thumb_rect() const {
        RECT s = scr_rect();
        int track_top = s.top + S(SCR_ARROW), track_bot = s.bottom - S(SCR_ARROW);
        int track_h = std::max(1, track_bot - track_top);
        int thumb_h = std::max(S(24), (int)(track_h * rows_ / (double)(rows_ + max_scroll_)));
        int pos = max_scroll_ <= 0 ? 0 : (int)((track_h - thumb_h) * scroll_ / (double)max_scroll_);
        return mkrect(s.left + S(2), track_top + pos, s.right - S(2), track_top + pos + thumb_h);
    }
    RECT search_rect() const    { return mkrect(S(PAD), S(18), S(PAD + 320), S(70)); }
    RECT search_btn_rect() const{ return mkrect(S(PAD + 330), S(18), S(PAD + 430), S(70)); }
    RECT local_btn_rect() const { return mkrect(w_ - S(PAD) - S(210), S(18), w_ - S(PAD), S(70)); }
    std::map<std::string, RECT> footer_rects() const {
        int y0 = h_ - S(FOOTER_H) + S(15);
        std::map<std::string, RECT> m;
        m["delete"] = mkrect(S(PAD), y0, S(PAD + 110), y0 + S(46));
        m["cancel"] = mkrect(w_ - S(PAD) - S(120), y0, w_ - S(PAD), y0 + S(46));
        m["ok"]     = mkrect(w_ - S(PAD) - S(272), y0, w_ - S(PAD) - S(132), y0 + S(46));
        return m;
    }
    struct ConfirmRects { RECT dlg, cancel, ok; };
    ConfirmRects confirm_rects() const {
        int dw = S(380), dh = S(176), x0 = (w_ - dw) / 2, y0 = (h_ - dh) / 2;
        int x1 = x0 + dw, y1 = y0 + dh, bw = S(110), bh = S(42), gap = S(16);
        ConfirmRects c;
        c.dlg = mkrect(x0, y0, x1, y1);
        c.cancel = mkrect(x1 - S(PAD) - bw - gap - bw, y1 - S(22) - bh, x1 - S(PAD) - bw - gap, y1 - S(22));
        c.ok = mkrect(x1 - S(PAD) - bw, y1 - S(22) - bh, x1 - S(PAD), y1 - S(22));
        return c;
    }

    void apply_filter() {
        std::wstring q = to_lower(query_);
        shown_.clear();
        for (const auto& e : entries_) {
            std::wstring text = to_lower(utf8_to_wide(e.label) + L" " + utf8_to_wide(e.value));
            if (q.empty() || text.find(q) != std::wstring::npos) shown_.push_back(e);
        }
        if (!selected_.empty()) {
            bool found = false;
            for (const auto& e : shown_) if (e.value == selected_) { found = true; break; }
            if (!found) selected_.clear();
        }
        scroll_ = 0;
        layout();
        if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
    }
    void scroll_by(int rows) {
        scroll_ = std::max(0, std::min(max_scroll_, scroll_ + rows));
        if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
    }
    bool can_delete() const { return !selected_.empty(); }
    void finish_confirm() { result_ = selected_; done_ = true; }
    void finish_cancel() { result_.clear(); done_ = true; }

    void draw_button(HDC mem, const RECT& r, const wchar_t* text, const std::string& name,
                     bool primary, bool link, bool enabled) {
        bool hot = enabled && hover_.kind == 2 && hover_.name == name;
        bool pressed = enabled && pressed_.kind == 2 && pressed_.name == name;
        if (link) {
            SelectObject(mem, font_name_);
            text_in(mem, r, text, (hot || pressed) ? C_TEXT() : RGB(96, 176, 182),
                    DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            return;
        }
        COLORREF bg = primary ? ((hot || pressed) ? C_ACCENT_HOVER() : C_ACCENT())
                              : ((hot || pressed) ? C_BTN_HOVER() : C_BTN_BG());
        COLORREF fg = primary ? RGB(255, 255, 255) : (enabled ? C_TEXT() : C_DIM());
        round_rect(mem, r, S(10), S(10), bg, primary ? bg : C_BORDER());
        SelectObject(mem, font_name_);
        text_in(mem, r, text, fg, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }

    bool draw_bitmap_cached(HDC mem, const RECT& box, const std::wstring& path) {
        if (path.empty()) return false;
        auto it = bmp_cache_.find(path);
        if (it == bmp_cache_.end()) {
            std::unique_ptr<Gdiplus::Bitmap> nb(new Gdiplus::Bitmap(path.c_str()));
            if (nb->GetLastStatus() != Gdiplus::Ok) nb.reset();
            it = bmp_cache_.emplace(path, std::move(nb)).first;
        }
        Gdiplus::Bitmap* bmp = it->second.get();
        if (!bmp) return false;
        Gdiplus::Graphics g(mem);
        // 高质量双三次插值，避免图标缩小时边缘锯齿
        g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
        g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
        g.SetSmoothingMode(Gdiplus::SmoothingModeHighQuality);
        g.SetCompositingQuality(Gdiplus::CompositingQualityHighQuality);
        int w = box.right - box.left, h = box.bottom - box.top;
        double s = std::min((double)w / std::max(1U, bmp->GetWidth()),
                            (double)h / std::max(1U, bmp->GetHeight()));
        int dw = std::max(1, (int)(bmp->GetWidth() * s));
        int dh = std::max(1, (int)(bmp->GetHeight() * s));
        g.DrawImage(bmp, box.left + (w - dw) / 2, box.top + (h - dh) / 2, dw, dh);
        return true;
    }
    void draw_icon(HDC mem, const RECT& box, const RECT& draw_rc, const IconEntry& e) {
        std::string icon = e.value;
        std::string low = icon;
        std::transform(low.begin(), low.end(), low.begin(), ::tolower);
        if (low.find("img:") == 0) {
            std::wstring path = e.file.empty() ? utf8_to_wide(icon.substr(4)) : e.file;
            if (draw_bitmap_cached(mem, box, path)) return;
        } else if (low.find("ic:") == 0) {
            std::wstring ch = e.emoji.empty() ? utf8_to_wide(icon.substr(3)) : e.emoji;
            if (!ch.empty()) {
                // COLR 彩色 emoji 在 GDI 下退化为单色轮廓，优先用彩色 PNG 资源
                if (draw_bitmap_cached(mem, box, emoji_png_path(plugin_dir_, ch))) return;
                SelectObject(mem, font_emoji_);
                text_in(mem, draw_rc, ch, C_TEXT(), DT_CENTER | DT_VCENTER | DT_SINGLELINE);
                return;
            }
        } else if (low.find("ph:") == 0) {
            static const struct { const char* key; const wchar_t* glyph; } PH[] = {
                {"terminal", L"\uE756"}, {"folder", L"\uE8B7"}, {"file", L"\uE8A5"},
                {"search", L"\uE721"}, {"settings", L"\uE713"}, {"web", L"\uE774"},
            };
            std::string k = icon.substr(3);
            const wchar_t* glyph = L"\uE771";
            for (const auto& p : PH) if (p.key == k) { glyph = p.glyph; break; }
            SelectObject(mem, font_mdl2_);
            text_in(mem, draw_rc, glyph, C_ICON(), DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            return;
        }
        // 空值：浅灰空框，表示「不选择」
        int cx = (box.left + box.right) / 2, cy = (box.top + box.bottom) / 2;
        int side = std::min(box.right - box.left, box.bottom - box.top) * 2 / 3;
        round_rect(mem, mkrect(cx - side / 2, cy - side / 2, cx + side / 2, cy + side / 2),
                   S(3), S(3), C_SCR_BG(), C_SCR_THUMB());
    }

    void paint_confirm(HDC mem) {
        ConfirmRects c = confirm_rects();
        fill_rect(mem, mkrect(0, 0, w_, h_), RGB(0, 0, 0));
        round_rect(mem, c.dlg, S(12), S(12), C_BG(), C_BORDER());
        SelectObject(mem, font_name_);
        text_in(mem, mkrect(c.dlg.left + S(22), c.dlg.top + S(16), c.dlg.right - S(22), c.dlg.top + S(48)),
                confirm_.failed ? L"删除失败" : L"删除图标", C_TEXT(), DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        std::wstring msg = confirm_.failed ? confirm_.title
            : (L"确定从图标库删除「" + confirm_.title + L"」吗？");
        text_in(mem, mkrect(c.dlg.left + S(22), c.dlg.top + S(50), c.dlg.right - S(22), c.dlg.top + S(100)),
                msg, C_DIM(), DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        if (confirm_.failed) {
            draw_button(mem, c.ok, L"确定", "dlg_ok", true, false, true);
        } else {
            draw_button(mem, c.cancel, L"取消", "dlg_cancel", false, false, true);
            draw_button(mem, c.ok, L"删除", "dlg_ok", true, false, true);
        }
    }

    void paint(HWND hwnd) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        if (!dc) return;
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bm = CreateCompatibleBitmap(dc, w_, h_);
        HGDIOBJ old = SelectObject(mem, bm);
        SetBkMode(mem, TRANSPARENT);
        fill_rect(mem, mkrect(0, 0, w_, h_), C_BG());

        // 搜索行
        RECT sr = search_rect();
        round_rect(mem, sr, S(10), S(10), C_INPUT_BG(), C_ACCENT());
        SelectObject(mem, font_name_);
        text_in(mem, mkrect(sr.left + S(10), sr.top, sr.right - S(6), sr.bottom),
                query_.empty() ? L"搜索图标" : query_, query_.empty() ? C_DIM() : C_TEXT(),
                DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        draw_button(mem, search_btn_rect(), L"搜索", "search", false, false, true);
        draw_button(mem, local_btn_rect(), L"选择本地图标...", "local", false, false, true);

        // 图标网格
        auto cells = cell_rects();
        for (const auto& pr : cells) {
            int idx = pr.first;
            RECT r = pr.second;
            const IconEntry& e = shown_[idx];
            bool is_sel = (e.value == selected_);
            bool is_hov = (hover_.kind == 4 && hover_.idx == idx);
            RECT gx = mkrect(r.left + S(CELL_GAP), r.top + S(CELL_GAP), r.right - S(CELL_GAP), r.bottom - S(CELL_GAP));
            if (is_sel || is_hov)
                round_rect(mem, gx, S(8), S(8), is_sel ? C_CELL_SEL() : C_CELL_HOVER(), is_sel ? C_CELL_SEL() : C_CELL_HOVER());
            int iy1 = gx.bottom - S(NAME_H);
            int side = std::min(S(ICON_SIDE), std::min((int)(gx.right - gx.left - S(6)), (int)(iy1 - gx.top - S(4))));
            int bx = gx.left + (gx.right - gx.left - side) / 2;
            int by = gx.top + (iy1 - gx.top - side) / 2;
            RECT box = mkrect(bx, by, bx + side, by + side);
            int pad = std::max(S(8), side / 4);
            RECT draw_rc = mkrect(bx - pad, by - pad, bx + side + pad, by + side + pad);
            draw_icon(mem, box, draw_rc, e);
            SelectObject(mem, font_name_);
            text_in(mem, mkrect(gx.left, iy1, gx.right, gx.bottom), label_of(e.label),
                    is_sel ? C_TEXT() : C_DIM(), DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        }

        // 滚动条
        RECT s = scr_rect();
        fill_rect(mem, s, C_SCR_BG());
        SelectObject(mem, font_mdl2_);
        text_in(mem, mkrect(s.left, s.top, s.right, s.top + S(SCR_ARROW)), L"\uE70E", C_DIM(),
                DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        text_in(mem, mkrect(s.left, s.bottom - S(SCR_ARROW), s.right, s.bottom), L"\uE70D", C_DIM(),
                DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        round_rect(mem, thumb_rect(), S(4), S(4), C_SCR_THUMB(), C_SCR_THUMB());

        // 底部按钮栏
        HPEN pen = CreatePen(PS_SOLID, 1, C_BORDER());
        HGDIOBJ op = SelectObject(mem, pen);
        MoveToEx(mem, 0, h_ - S(FOOTER_H), nullptr);
        LineTo(mem, w_, h_ - S(FOOTER_H));
        SelectObject(mem, op); DeleteObject(pen);
        auto fr = footer_rects();
        draw_button(mem, fr["delete"], L"删除", "delete", false, false, can_delete());
        draw_button(mem, fr["cancel"], L"取消", "cancel", false, false, true);
        draw_button(mem, fr["ok"], L"选择(S)", "ok", true, false, true);

        if (confirm_.open) paint_confirm(mem);

        BitBlt(dc, 0, 0, w_, h_, mem, 0, 0, SRCCOPY);
        SelectObject(mem, old); DeleteObject(bm); DeleteDC(mem);
        EndPaint(hwnd, &ps);
    }

    Hit hit(int x, int y) {
        Hit h;
        if (confirm_.open) {
            ConfirmRects c = confirm_rects();
            if (in_rect(x, y, c.ok)) { h.kind = 2; h.name = "dlg_ok"; return h; }
            if (!confirm_.failed && in_rect(x, y, c.cancel)) { h.kind = 2; h.name = "dlg_cancel"; return h; }
            h.kind = 5; return h;
        }
        if (in_rect(x, y, search_rect())) { h.kind = 1; return h; }
        if (in_rect(x, y, search_btn_rect())) { h.kind = 2; h.name = "search"; return h; }
        if (in_rect(x, y, local_btn_rect())) { h.kind = 2; h.name = "local"; return h; }
        auto fr = footer_rects();
        for (const auto& kv : fr) if (in_rect(x, y, kv.second)) { h.kind = 2; h.name = kv.first; return h; }
        RECT s = scr_rect();
        if (in_rect(x, y, s)) {
            h.kind = 3;
            if (in_rect(x, y, thumb_rect())) h.name = "thumb";
            else if (y < s.top + S(SCR_ARROW)) h.name = "up";
            else if (y > s.bottom - S(SCR_ARROW)) h.name = "down";
            else h.name = "page";
            return h;
        }
        auto cells = cell_rects();
        for (const auto& pr : cells) if (in_rect(x, y, pr.second)) { h.kind = 4; h.idx = pr.first; return h; }
        return h;
    }

    void local_icon() {
        SetWindowPos(hwnd_, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        std::wstring p;
        try {
            p = pick_file_dialog(L"选择图片",
                L"图片文件\0*.png;*.jpg;*.jpeg;*.gif;*.bmp;*.ico\0所有文件\0*.*\0\0");
        } catch (...) {}
        SetWindowPos(hwnd_, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        hover_ = Hit(); pressed_ = Hit();
        if (!p.empty()) {
            std::wstring saved = archive_icon(p);
            result_ = "img:" + wide_to_utf8(saved.empty() ? p : saved);
            done_ = true;
        }
    }
    void delete_clicked() {
        if (!can_delete()) return;
        confirm_.open = true;
        confirm_.failed = false;
        confirm_.val = selected_;
        confirm_.title = L"该图标";
        for (const auto& e : entries_) if (e.value == selected_) { confirm_.title = label_of(e.label); break; }
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
    void confirm_action(bool yes) {
        if (!confirm_.open) return;
        if (!yes || confirm_.failed) {
            confirm_.open = false;
            InvalidateRect(hwnd_, nullptr, FALSE);
            return;
        }
        std::string val = confirm_.val;
        confirm_.open = false;
        bool ok = delete_icon_logical(store_, val, plugin_dir_);
        if (!ok) {
            confirm_.open = true;
            confirm_.failed = true;
            confirm_.title = L"删除失败，请检查文件是否被占用";
            InvalidateRect(hwnd_, nullptr, FALSE);
            return;
        }
        entries_.erase(std::remove_if(entries_.begin(), entries_.end(),
            [&](const IconEntry& e) { return e.value == val; }), entries_.end());
        bmp_cache_.clear();
        if (selected_ == val) selected_.clear();
        apply_filter();
    }
    void button_action(const std::string& name) {
        if (name == "dlg_ok") confirm_action(true);
        else if (name == "dlg_cancel") confirm_action(false);
        else if (name == "search") apply_filter();
        else if (name == "local") local_icon();
        else if (name == "delete") delete_clicked();
        else if (name == "ok") finish_confirm();
        else if (name == "cancel") finish_cancel();
    }

    static LRESULT CALLBACK wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        IconPickerState* self = (IconPickerState*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
        if (msg == WM_NCCREATE) {
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)((CREATESTRUCTW*)lp)->lpCreateParams);
            return DefWindowProcW(hwnd, msg, wp, lp);
        }
        if (!self) return DefWindowProcW(hwnd, msg, wp, lp);
        int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
        if (msg == WM_SIZE) {
            int cw = LOWORD(lp), ch = HIWORD(lp);
            if (cw > 0 && ch > 0 && (cw != self->w_ || ch != self->h_)) {
                self->w_ = cw; self->h_ = ch; self->layout();
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }
        if (msg == WM_PAINT) { self->paint(hwnd); return 0; }
        if (msg == WM_ERASEBKGND) return 1;
        if (msg == WM_MOUSEMOVE) {
            if (self->drag_thumb_) {
                RECT s = self->scr_rect(), t = self->thumb_rect();
                int track_h = std::max(1, (int)((s.bottom - self->S(SCR_ARROW)) - (s.top + self->S(SCR_ARROW)) - (t.bottom - t.top)));
                int delta = y - self->drag_start_y_;
                int step = self->max_scroll_ ? (int)(delta * self->max_scroll_ / (double)track_h + 0.5) : 0;
                self->scroll_ = std::max(0, std::min(self->max_scroll_, self->drag_start_scroll_ + step));
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            Hit h = self->hit(x, y);
            if (h != self->hover_) { self->hover_ = h; InvalidateRect(hwnd, nullptr, FALSE); }
            return 0;
        }
        if (msg == WM_LBUTTONDOWN) {
            Hit h = self->hit(x, y);
            self->pressed_ = h;
            if (h.kind == 4) {
                self->selected_ = self->shown_[h.idx].value;
                InvalidateRect(hwnd, nullptr, FALSE);
            } else if (h.kind == 3) {
                if (h.name == "up") self->scroll_by(-1);
                else if (h.name == "down") self->scroll_by(1);
                else if (h.name == "page") {
                    int cy = (y - self->S(GRID_Y)) / self->S(CELL_H);
                    self->scroll_ = std::max(0, std::min(self->max_scroll_, cy - self->rows_ / 2));
                    InvalidateRect(hwnd, nullptr, FALSE);
                } else if (h.name == "thumb") {
                    self->drag_thumb_ = true;
                    self->drag_start_y_ = y;
                    self->drag_start_scroll_ = self->scroll_;
                }
            }
            return 0;
        }
        if (msg == WM_LBUTTONUP) {
            Hit was = self->pressed_;
            self->pressed_ = Hit();
            if (self->drag_thumb_) { self->drag_thumb_ = false; return 0; }
            Hit h = self->hit(x, y);
            if (h.kind == 2 && was == h) self->button_action(h.name);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        if (msg == WM_LBUTTONDBLCLK) {
            Hit h = self->hit(x, y);
            if (h.kind == 4) {
                self->selected_ = self->shown_[h.idx].value;
                self->finish_confirm();
            }
            return 0;
        }
        if (msg == WM_MOUSEWHEEL) {
            int d = GET_WHEEL_DELTA_WPARAM(wp) > 0 ? -1 : 1;
            self->scroll_by(d);
            return 0;
        }
        if (msg == WM_CHAR) {
            unsigned ch = (unsigned)(wp & 0xFFFF);
            if (self->confirm_.open) {
                if (ch == VK_RETURN) self->confirm_action(true);
                return 0;
            }
            if (ch == VK_BACK) {
                if (!self->query_.empty()) { self->query_.pop_back(); self->apply_filter(); }
            } else if (ch == VK_RETURN) {
                self->finish_confirm();
            } else if (ch == 0) {
                self->query_.push_back((wchar_t)((wp >> 8) & 0xFFFF));
                self->apply_filter();
            } else if (ch >= 32) {
                self->query_.push_back((wchar_t)ch);
                self->apply_filter();
            }
            return 0;
        }
        if (msg == WM_IME_CHAR) {
            if (self->confirm_.open) return 0;
            unsigned ch = (unsigned)(wp & 0xFFFF);
            if (ch >= 32) { self->query_.push_back((wchar_t)ch); self->apply_filter(); }
            return 0;
        }
        if (msg == WM_KEYDOWN && wp == VK_ESCAPE) {
            if (self->confirm_.open) self->confirm_action(false);
            else self->finish_cancel();
            return 0;
        }
        if (msg == WM_SETCURSOR) {
            if ((lp & 0xFFFF) == HTCLIENT) {
                SetCursor(LoadCursorW(nullptr, MAKEINTRESOURCEW(32512)));
                return 1;
            }
            return DefWindowProcW(hwnd, msg, wp, lp);
        }
        if (msg == WM_CLOSE) { self->finish_cancel(); return 0; }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    std::wstring archive_icon(const std::wstring& src) {
        std::wstring dir = store_.user_icons_dir();
        size_t dot = src.find_last_of(L'.');
        if (dot == std::wstring::npos) return L"";
        std::wstring ext = src.substr(dot);
        std::transform(ext.begin(), ext.end(), ext.begin(), ::towlower);
        if (ext != L".png" && ext != L".jpg" && ext != L".jpeg" && ext != L".gif" && ext != L".bmp" && ext != L".ico")
            return L"";
        size_t slash = src.find_last_of(L"\\/");
        std::wstring stem = src.substr(slash == std::wstring::npos ? 0 : slash + 1,
                                       (slash == std::wstring::npos ? src.size() : src.size() - slash - 1) - ext.size());
        for (int n = 1; n <= 999; ++n) {
            wchar_t idx[16]; swprintf(idx, 16, L"%02d_", n);
            std::wstring dst = join_path(dir, idx + stem + ext);
            if (!file_exists(dst)) {
                if (!CopyFileW(src.c_str(), dst.c_str(), FALSE)) return L"";
                return dst;
            }
        }
        return L"";
    }
};

inline std::string pick_icon_native(Store& store, const std::wstring& plugin_dir, const std::string& current) {
    // 选择器放到独立线程：主 RPC 线程不再跑嵌套消息循环，避免与面板/弹层互相等待导致「未响应」。
    std::string result;
    std::thread t([&]() {
        typedef void* (WINAPI *PFN_SetThreadDpiAwarenessContext)(void*);
        PFN_SetThreadDpiAwarenessContext set_dpi = (PFN_SetThreadDpiAwarenessContext)GetProcAddress(
            GetModuleHandleW(L"user32.dll"), "SetThreadDpiAwarenessContext");
        if (set_dpi) set_dpi((void*)-4); // PER_MONITOR_AWARE_V2
        OleInitialize(nullptr);
        IconPickerState st(store, plugin_dir, current);
        result = st.show(nullptr);
        OleUninitialize();
    });
    t.join();
    return result;
}

} // namespace sp
