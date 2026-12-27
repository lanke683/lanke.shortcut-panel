#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "geom.hpp"
#include "icons.hpp"
#include "protocol.hpp"
#include "shell_drop.hpp"
#include <windows.h>
#include <windowsx.h>
#include <gdiplus.h>
#include <shellapi.h>
#include <functional>
#include <memory>
#include <thread>
#include <atomic>
#include <chrono>
#include <vector>
#include <string>
#include <algorithm>

namespace sp {

class MenuEngine;

static const UINT APP_SHOW = WM_APP + 1;
static const UINT APP_HIDE = WM_APP + 2;
static const UINT APP_REFRESH = WM_APP + 3;
static const UINT APP_QUIT = WM_APP + 4;
static const UINT APP_TOP = WM_APP + 5;
static const UINT APP_REDRAW = WM_APP + 7;
static const UINT APP_RELOAD = WM_APP + 8;
static const UINT APP_STYLE = WM_APP + 9;
static const UINT TIMER_ID = 1;
static const UINT ANIM_TIMER_ID = 2;
static const int ANIM_IN_MS = 240;    // 贴边展开：柔和缓出
static const int ANIM_OUT_MS = 140;   // 贴边收回：利落，不拖沓
// style.json / window.json 中的数值以 200% 缩放（192 DPI）下的物理像素为基准，
// 即 96 DPI 逻辑像素的 2 倍；固定基准可保证不同缩放的设备视觉比例一致。
static const int REF_DPI = 192;

struct LauncherCallbacks {
    std::function<void(const Json&)> launch;
    std::function<void(const std::vector<std::wstring>&)> drop_files;
    std::function<void(const std::vector<Json>&)> drop_shell;
    std::function<void(const std::string&, const Json&)> on_reorder;
    std::function<void(const std::string&)> on_tab;
    std::function<void(int, int, int, int, const std::string&, const std::string&)> save_window;
    std::function<void(bool)> on_top_changed;
    std::function<void(const Json&, const std::string&, bool)> rename_apply;
    std::function<void(const std::string&)> ui_command;
    std::function<void(const std::string&, const Json&)> item_command;
};

class Launcher {
public:
    Launcher(RpcHost* host, IconStore* icons, const std::wstring& plugin_dir,
             const std::wstring& data_dir, const Json& settings, const Json& data,
             const LauncherCallbacks& cbs)
        : host_(host), icons_(icons), plugin_dir_(plugin_dir), data_dir_(data_dir),
          settings_(settings), data_(data), cbs_(cbs) {
        base_dpi_ = REF_DPI;
        load_settings(settings_);
        sync_dpi(base_dpi_);
        current_ = data_.find("current") ? data_["current"].as_string() : "";
    }

    ~Launcher();

    void start() {
        if (alive_.load()) return;
        std::thread t([this]() { thread_main(); });
        t.detach();
        for (int i = 0; i < 60 && !hwnd_.load(); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }

    void post(UINT msg, WPARAM wp = 0, LPARAM lp = 0) {
        HWND h = hwnd_.load();
        if (h && IsWindow(h)) PostMessageW(h, msg, wp, lp);
    }

    void show() { post(APP_SHOW); }
    void hide() { post(APP_HIDE); }
    void quit() { post(APP_QUIT); }
    void refresh() { clear_caches(); reload_data(); post(APP_REFRESH); }
    void reload() { clear_caches(); reload_data(); post(APP_RELOAD); }
    void set_settings_open(bool on) {
        std::lock_guard<std::mutex> lk(mu_);
        settings_open_ = on;
        if (on) { pending_hide_ = false; settings_open_since_ = now_sec(); }
        // 设置窗打开期间让出顶层（唯一例外），关闭后立刻由 APP_TOP 顶回最高层
        post(APP_TOP, 0);
    }
    bool is_settings_open() const { return settings_open_.load(); }
    // 宿主关闭设置窗口未必发 ui/event close；按实际窗口存在性兜底，避免
    // settings_open_ 卡住导致面板一直不恢复置顶、贴边滑出被普通窗口盖住。
    static bool settings_window_present() {
        bool found = false;
        EnumWindows([](HWND h, LPARAM lp) -> BOOL {
            if (!IsWindowVisible(h)) return TRUE;
            wchar_t buf[128];
            int n = GetWindowTextW(h, buf, 128);
            if (n > 0 && std::wstring(buf, n).find(L"插件设置") != std::wstring::npos) {
                *((bool*)lp) = true;
                return FALSE;
            }
            return TRUE;
        }, (LPARAM)&found);
        return found;
    }
    void refresh_settings_open() {
        if (!settings_open_.load()) return;
        if (now_sec() - settings_open_since_ > 1.5 && !settings_window_present()) {
            settings_open_ = false;
            post(APP_TOP, 0);
        }
    }
    bool is_topmost() const { return topmost_.load(); }
    void set_topmost(bool on) {
        std::lock_guard<std::mutex> lk(mu_);
        topmost_ = on;
        post(APP_TOP, on ? 1 : 0);
    }
    void toggle_top_from_ui() {
        bool v;
        { std::lock_guard<std::mutex> lk(mu_); v = !topmost_; }
        set_topmost(v);
        if (cbs_.on_top_changed) cbs_.on_top_changed(v);
    }
    std::string current_cat_id() const {
        std::lock_guard<std::mutex> lk(mu_);
        return current_;
    }
    void goto_main() {
        std::string id = first_cat_id();
        {
            std::lock_guard<std::mutex> lk(mu_);
            current_ = id;
            hover_ = -1;
        }
        // 与 Python 版 _goto_main 一致：切换分类立刻写回 current，
        // 否则随后新建脚本/条目会按磁盘里的旧分类落到初始面板。
        if (cbs_.on_tab) cbs_.on_tab(current_);
        invalidate();
    }
    void enter_folder(const std::string& cid) {
        {
            std::lock_guard<std::mutex> lk(mu_);
            current_ = cid;
            hover_ = -1;
        }
        if (cbs_.on_tab) cbs_.on_tab(current_);
        invalidate();
    }
    void set_alpha(double v) {
        std::lock_guard<std::mutex> lk(mu_);
        apply_alpha(v);
        post(APP_REDRAW);
    }
    void set_style(int gap, int icon, int name) {
        std::lock_guard<std::mutex> lk(mu_);
        if (gap > 0) base_icon_gap_ = std::max(42, std::min(160, gap));
        if (icon > 0) base_icon_size_ = std::max(16, std::min(96, icon));
        if (name > 0) base_name_size_ = std::max(9, std::min(32, name));
        sync_dpi(dpi_current_);
        post(APP_STYLE);
    }
    void set_tile_alpha(int pct) {
        std::lock_guard<std::mutex> lk(mu_);
        tile_alpha_pct_ = std::max(0, std::min(100, pct));
        post(APP_REDRAW);
    }
    void set_corner(int corner) {
        std::lock_guard<std::mutex> lk(mu_);
        base_corner_ = std::max(4, std::min(160, corner));
        post(APP_STYLE);
    }
    void apply_settings(const Json& s) {
        std::lock_guard<std::mutex> lk(mu_);
        load_settings(s);
        sync_dpi(dpi_current_);
        post(APP_STYLE);
        post(APP_TOP, topmost_ ? 1 : 0);
    }
    void set_data(const Json& d) {
        std::lock_guard<std::mutex> lk(mu_);
        data_ = d;
        post(APP_RELOAD);
    }
    HWND hwnd() const { return hwnd_.load(); }
    Json debug_menu(const std::string& which);

    // Read-only diagnostic snapshot for headless self-tests (no window created).
    Json debug_summary() const {
        std::lock_guard<std::mutex> lk(mu_);
        Json r = Json::object();
        auto items = display_items();
        auto sz = layout_size();
        auto mn = min_size();
        r["items"] = Json::number((int)items.size());
        r["layout_w"] = Json::number(sz.first);
        r["layout_h"] = Json::number(sz.second);
        r["min_w"] = Json::number(mn.first);
        r["min_h"] = Json::number(mn.second);
        r["tile"] = Json::number(tile_);
        r["cols_setting"] = Json::number(columns_);
        r["alpha"] = Json::number(alpha_);
        r["topmost"] = Json::boolean(topmost_);
        r["dock_on"] = Json::boolean(dock_on_);
        Json names = Json::array();
        for (const auto& it : items) names.push(Json::string(it.find("name") ? it["name"].as_string() : ""));
        r["names"] = names;
        return r;
    }

private:
    friend class MenuEngine;
    RpcHost* host_;
    IconStore* icons_;
    std::unique_ptr<MenuEngine> menu_;
    ShellDropTarget* drop_target_ = nullptr;
    std::wstring plugin_dir_, data_dir_;
    LauncherCallbacks cbs_;
    std::atomic<HWND> hwnd_{ nullptr };
    std::atomic<bool> alive_{ false };
    mutable std::mutex mu_;

    // settings (base values at REF_DPI = 192, i.e. 2x 96-DPI logical pixels)
    Json settings_, data_;
    int columns_ = 4;
    int base_icon_size_ = 46, base_name_size_ = 25, base_icon_gap_ = 42;
    int tile_alpha_pct_ = 92, base_corner_ = 22;
    int alpha_ = alpha255(75);
    std::atomic<bool> topmost_{true};   // 默认置顶
    bool dock_on_ = true;
    std::atomic<bool> settings_open_{false};
    double last_top_log_ = 0.0;
    double settings_open_since_ = 0.0;
    int base_dpi_ = 96, dpi_current_ = 96;
    double dpi_scale_ = 1.0;
    int icon_size_ = 46, name_size_ = 25, icon_gap_ = 42, tile_ = 96;
    int sGap_ = SP_GAP, sVGap_ = SP_VGAP, sPad_ = SP_PAD, sTopPad_ = SP_TOP_PAD, sEdge_ = SP_EDGE;

    bool is_ui_thread_ = false;
    std::string current_;
    int hover_ = -1;
    std::string mode_ = "free", edge_;
    int dock_along_ = INT_MIN;
    bool shown_ = true, dragging_ = false, drag_moved_ = false;
    int drag_off_x_ = 0, drag_off_y_ = 0;
    double left_at_ = 0.0;
    double hide_at_ = 0.0;
    bool rearm_ = true, pending_hide_ = false, keep_pending_ = false;
    // 新机首次启动：顶部居中常驻，等鼠标移进面板一次、再移出后才转入贴边隐藏
    bool first_visit_ = false;
    double keep_until_ = 0.0;
    double last_activity_ = 0.0, last_trim_ = 0.0;
    POINT last_cursor_ = { -1, -1 };
    POINT edge_prev_cursor_ = { -1, -1 };
    bool edge_cursor_valid_ = false;   // 边缘触发轨迹穿越检测用
    bool down_docked_ = false, pressed_ = false, decided_ = false;
    bool tile_drag_ = false, drag_outside_ = false, down_ctrl_ = false;
    int drag_from_ = -1;
    Json drag_item_;
    int drag_grab_x_ = 0, drag_grab_y_ = 0;
    int drag_pt_x_ = 0, drag_pt_y_ = 0;
    int down_x_ = 0, down_y_ = 0;
    std::string down_kind_ = "blank";
    int down_idx_ = -1;
    double swallow_up_until_ = 0.0;
    double ui_freeze_until_ = 0.0;
    struct SlideAnim {
        bool active = false;
        bool is_out = false;
        bool need_redraw = false;
        int sx = 0, sy = 0, tx = 0, ty = 0;
        ULONGLONG start_ms = 0;
        int duration_ms = ANIM_IN_MS;
    } anim_;

    HFONT font_icon_ = nullptr, font_small_ = nullptr, font_emoji_ = nullptr;
    HBRUSH edit_brush_ = nullptr;
    struct EditState {
        WNDPROC orig = nullptr;
        bool is_cat = false;
        bool finishing = false;
        Json item = Json::null();
    };
    HWND active_edit_ = nullptr;
    std::vector<HWND> edit_hwnds_;
    std::vector<EditState> edit_states_;
    struct UlwBuf { int w = 0, h = 0; HBITMAP bm = nullptr; HDC dc = nullptr; HGDIOBJ old = nullptr; void* bits = nullptr; } ulw_;
    Json window_saved_;

    static double now_sec() {
        using namespace std::chrono;
        return duration<double>(steady_clock::now().time_since_epoch()).count();
    }

    void apply_alpha(double v) {
        alpha_ = alpha255(v > 100 ? v / 255.0 * 100.0 : v);
    }

    void load_settings(const Json& s) {
        settings_ = s;
        auto get = [&](const char* k, const char* legacy, double def) -> double {
            const Json* j = s.find(k);
            if (!j || (!j->is_number() && !j->is_string())) j = legacy ? s.find(legacy) : nullptr;
            if (!j) return def;
            if (j->is_number()) return j->as_double();
            if (j->is_string()) {
                try { return std::stod(j->str); } catch (...) { return def; }
            }
            return def;
        };
        columns_ = (int)std::max(2, std::min(8, (int)get("columns", nullptr, 4)));
        base_icon_size_ = (int)std::max(16, std::min(96, (int)get("iconSize", nullptr, 46)));
        base_name_size_ = (int)std::max(9, std::min(32, (int)get("nameSize", nullptr, 25)));
        base_icon_gap_ = (int)std::max(42, std::min(160, (int)get("iconGap", nullptr, 42)));
        tile_alpha_pct_ = (int)std::max(0, std::min(100, (int)get("tileAlpha", nullptr, 92)));
        base_corner_ = (int)std::max(4, std::min(160, (int)get("panelCorner", nullptr, 22)));
        apply_alpha(get("panelAlpha", "alpha", 75));
        // 默认置顶，与 plugin.json alwaysOnTop.default=true 一致；
        // 仅当用户显式关闭（alwaysOnTop=false）时才回到普通窗口层。
        const Json* ao = s.find("alwaysOnTop");
        const Json* tp = s.find("topmost");
        topmost_ = ao ? json_bool(*ao, true) : (tp ? json_bool(*tp, true) : true);
        // 贴边吸附/自动隐藏常开，不再提供开关：拖到边缘就吸附并隐藏，
        // 拖离边缘后按自由态停在当前位置并记住，不再自动收起。
        dock_on_ = true;
    }

    void begin_inline_rename(int idx, bool is_cat);
    void finish_inline_rename(HWND hwnd, bool commit);
    static LRESULT CALLBACK inline_edit_thunk(HWND, UINT, WPARAM, LPARAM);
    LRESULT inline_edit_wndproc(HWND, UINT, WPARAM, LPARAM);
    void create_menu();
    void drop_menu_fonts();
    void dispatch_menu_rbutton(int x, int y);
    bool handle_tile_click(const Json& it, int idx);
    bool menu_is_busy();

    void clear_caches() {
        // UI-thread GDI cache reset is handled in APP_REFRESH; icons live in IconStore.
        if (icons_) icons_->clear_all();
    }

    void reload_data() {
        // Read persisted shortcuts.json directly (same format as Python version).
        std::lock_guard<std::mutex> lk(mu_);
        Json d = load_json_file(join_path(data_dir_, L"shortcuts.json"));
        if (d.is_object() && d.find("categories") && d["categories"].is_array() && !d["categories"].arr.empty())
            data_ = d;
    }

    int tile_from_gap() const {
        int name_h = std::max(16, base_name_size_ + 11);
        int min_tile = base_icon_size_ + 4 + 4 + name_h + 2;
        int base_tile = std::max(min_tile, std::max(48, base_icon_gap_ + base_icon_size_ - SP_GAP));
        return (int)std::lround(base_tile * dpi_scale_);
    }

    void sync_dpi(int dpi) {
        dpi_current_ = dpi > 0 ? dpi : base_dpi_;
        dpi_scale_ = std::max(0.25, std::min(4.0, dpi_current_ / (double)(base_dpi_ ? base_dpi_ : 96)));
        icon_size_ = std::max(8, (int)std::lround(base_icon_size_ * dpi_scale_));
        name_size_ = std::max(7, (int)std::lround(base_name_size_ * dpi_scale_));
        icon_gap_ = std::max(16, (int)std::lround(base_icon_gap_ * dpi_scale_));
        sGap_ = std::max(2, (int)std::lround(SP_GAP * dpi_scale_));
        sVGap_ = std::max(2, (int)std::lround(SP_VGAP * dpi_scale_));
        sPad_ = std::max(3, (int)std::lround(SP_PAD * dpi_scale_));
        sTopPad_ = std::max(6, (int)std::lround(SP_TOP_PAD * dpi_scale_));
        sEdge_ = std::max(3, (int)std::lround(SP_EDGE * dpi_scale_));
        tile_ = tile_from_gap();
    }

    void make_fonts() {
        if (font_icon_) DeleteObject(font_icon_);
        if (font_small_) DeleteObject(font_small_);
        if (font_emoji_) DeleteObject(font_emoji_);
        font_icon_ = CreateFontW(-icon_size_, 0, 0, 0, 400, 0, 0, 0, 1, 0, 0, 0, 0, L"Segoe MDL2 Assets");
        font_small_ = CreateFontW(-name_size_, 0, 0, 0, 400, 0, 0, 0, 1, 0, 0, 0, 0, L"Microsoft YaHei UI");
        int es = std::max((int)std::lround(12 * dpi_scale_), icon_size_);
        font_emoji_ = CreateFontW(-es, 0, 0, 0, 400, 0, 0, 0, 1, 0, 0, 0, 0, L"Segoe UI Emoji");
    }

    void apply_region(int W, int H) {
        int r = std::max(4, (int)std::lround(base_corner_ * dpi_scale_));
        HRGN hrgn = CreateRoundRectRgn(0, 0, W + 1, H + 1, r, r);
        if (hrgn) SetWindowRgn(hwnd_.load(), hrgn, TRUE);
    }

    // ---------- data / layout ----------
    const Json* cats() const {
        const Json* c = data_.find("categories");
        return c && c->is_array() ? c : nullptr;
    }
    std::string first_cat_id() const {
        const Json* c = cats();
        return c && !c->arr.empty() ? c->arr[0].find("id") ? c->arr[0]["id"].as_string() : "" : "";
    }
    const Json* cat_by_id(const std::string& id) const {
        const Json* c = cats();
        if (!c) return nullptr;
        for (const auto& x : c->arr) if (x.is_object() && x.find("id") && x["id"].as_string() == id) return &x;
        return nullptr;
    }
    const Json* cur_cat() const {
        const Json* c = cat_by_id(current_);
        if (c) return c;
        const Json* all = cats();
        return all && !all->arr.empty() ? &all->arr[0] : nullptr;
    }
    bool is_main() const { return cats() && !cats()->arr.empty() && current_ == first_cat_id(); }

    static std::string key_of(const Json& item) {
        const Json* c = item.find("_cat");
        if (c && c->is_string()) return "c:" + c->as_string();
        const Json* id = item.find("id");
        if (id && id->is_string()) return "i:" + id->as_string();
        return "";
    }

    std::vector<Json> display_items() const {
        std::vector<Json> out;
        const Json* c = cur_cat();
        if (c && c->find("items") && (*c)["items"].is_array())
            for (const auto& it : (*c)["items"].arr) if (it.is_object()) out.push_back(it);
        std::string cur = c && c->find("id") ? (*c)["id"].as_string() : "";
        const Json* all = cats();
        if (is_main() && all) {
            for (const auto& cc : all->arr) {
                if (!cc.is_object()) continue;
                std::string cid = cc.find("id") ? cc["id"].as_string() : "";
                if (cid == cur) continue;
                Json folder = Json::object();
                folder["_cat"] = Json::string(cid);
                folder["name"] = Json::string(cc.find("name") && !cc["name"].as_string().empty() ? cc["name"].as_string() : "收藏夹");
                folder["kind"] = Json::string("folder");
                folder["icon"] = Json::string(cc.find("icon") && !cc["icon"].as_string().empty() ? cc["icon"].as_string() : "ph:folder");
                out.push_back(folder);
            }
        }
        const Json* orders = data_.find("orders");
        const Json* order = orders && orders->is_object() ? orders->find(cur) : nullptr;
        if (order && order->is_array() && !order->arr.empty()) {
            std::map<std::string, Json> by_key;
            for (const auto& it : out) { std::string k = key_of(it); if (!k.empty()) by_key[k] = it; }
            std::vector<Json> ord;
            std::set<std::string> seen;
            for (const auto& kj : order->arr) {
                std::string k = kj.as_string();
                auto it = by_key.find(k);
                if (it != by_key.end()) { ord.push_back(it->second); seen.insert(k); }
            }
            for (const auto& it : out) if (!seen.count(key_of(it))) ord.push_back(it);
            out.swap(ord);
        }
        return out;
    }

    bool reorder_live(int from_disp, int to_disp) {
        auto items = display_items();
        if (from_disp < 0 || from_disp >= (int)items.size() || to_disp < 0 || to_disp >= (int)items.size()
            || from_disp == to_disp) return false;
        std::vector<std::string> keys;
        for (const auto& it : items) { std::string k = key_of(it); if (k.empty()) return false; keys.push_back(k); }
        std::string moved = keys[from_disp];
        keys.erase(keys.begin() + from_disp);
        keys.insert(keys.begin() + to_disp, moved);
        std::string cur = cur_cat() && cur_cat()->find("id") ? (*cur_cat())["id"].as_string() : "";
        data_["orders"][cur] = Json::array();
        for (const auto& k : keys) data_["orders"][cur].push(Json::string(k));
        return true;
    }

    void commit_order() {
        auto items = display_items();
        std::string cur = cur_cat() && cur_cat()->find("id") ? (*cur_cat())["id"].as_string() : "";
        Json keys = Json::array();
        for (const auto& it : items) keys.push(Json::string(key_of(it)));
        data_["orders"][cur] = keys;
        if (cbs_.on_reorder) cbs_.on_reorder(cur, keys);
    }

    int client_w() const {
        if (hwnd_.load()) { RECT rc; GetClientRect(hwnd_.load(), &rc); return rc.right; }
        return layout_size().first;
    }
    int client_h() const {
        if (hwnd_.load()) { RECT rc; GetClientRect(hwnd_.load(), &rc); return rc.bottom; }
        return layout_size().second;
    }
    std::pair<int, int> min_size() const {
        return { sPad_ * 2 + tile_, sTopPad_ + sPad_ + tile_ };
    }
    std::pair<int, int> layout_size() const {
        int n = (int)display_items().size();
        int rows = std::max(1, (int)std::ceil(n / (double)columns_));
        int W = std::max(sPad_ * 2 + columns_ * tile_ + (columns_ - 1) * sGap_,
                         (int)std::lround(240 * dpi_scale_));
        int H = sPad_ * 2 + rows * (tile_ + sVGap_) - sVGap_;
        return { W, H };
    }
    int cols() const {
        int fit = (client_w() - sPad_ * 2 + sGap_) / (tile_ + sGap_);
        return std::max(1, fit);
    }
    Rect tile_rect(int i) const {
        int c = cols(), t = tile_;
        int row = i / c, col = i % c;
        int avail = client_w() - sPad_ * 2;
        double gap = sGap_;
        if (c > 1 && avail > c * t) gap = (avail - c * t) / (double)(c - 1);
        int x = (int)std::lround(sPad_ + col * (t + gap));
        int y = sTopPad_ + row * (t + sVGap_);
        return { x, y, x + t, y + t };
    }
    std::pair<std::string, int> hit(int x, int y) const {
        auto items = display_items();
        for (int i = 0; i < (int)items.size(); ++i) {
            Rect rc = tile_rect(i);
            if (x >= rc.l && x <= rc.r && y >= rc.t && y <= rc.b) return { "tile", i };
        }
        return { "blank", -1 };
    }

    void remember_window() {
        HWND h = hwnd_.load();
        if (!h || !IsWindow(h)) return;
        RECT rc; GetWindowRect(h, &rc);
        int w = rc.right - rc.left, hh = rc.bottom - rc.top;
        Rect mon, work; work_area(h, mon, work);
        int x = rc.left, y = rc.top;
        std::string md = "free", ed = "";
        if (mode_ == "docked" && !edge_.empty()) {
            int sx, sy, hx, hy;
            dock_targets(edge_, work, mon.b, w, hh, 0, 0, dock_along_, sx, sy, hx, hy);
            x = sx; y = sy; md = "docked"; ed = edge_;
        } else {
            if (rc.left < work.l || rc.top < work.t || rc.right > work.r || rc.bottom > work.b) return;
        }
        // 统一以 REF_DPI 为基准保存，跨不同缩放的设备恢复时按各自 DPI 换算
        double inv = dpi_scale_ > 0 ? 1.0 / dpi_scale_ : 1.0;
        if (cbs_.save_window) cbs_.save_window(
            (int)std::lround(x * inv), (int)std::lround(y * inv),
            (int)std::lround(w * inv), (int)std::lround(hh * inv), md, ed);
    }

    // ---------- drawing ----------
    void* ulw_buffer(int W, int H) {
        if (ulw_.bm && ulw_.w == W && ulw_.h == H) return ulw_.bits;
        release_ulw();
        HDC screen = GetDC(nullptr);
        BITMAPINFO bi;
        ZeroMemory(&bi, sizeof(bi));
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = W;
        bi.bmiHeader.biHeight = H;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        HBITMAP bm = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        HDC dc = CreateCompatibleDC(screen);
        ReleaseDC(nullptr, screen);
        if (!bm || !dc) { if (bm) DeleteObject(bm); if (dc) DeleteDC(dc); return nullptr; }
        ulw_.w = W; ulw_.h = H; ulw_.bm = bm; ulw_.dc = dc;
        ulw_.old = SelectObject(dc, bm);
        ulw_.bits = bits;
        return bits;
    }
    // 收起/隐藏后释放离屏 32bpp DIB（约 2MB+），下次展开或重绘时再重建。
    void release_ulw() {
        if (ulw_.bm) {
            SelectObject(ulw_.dc, ulw_.old);
            DeleteObject(ulw_.bm);
            DeleteDC(ulw_.dc);
            ulw_ = UlwBuf();
        }
    }

    bool draw_picture(HDC mem, const Rect& rc, const std::wstring& p) const {
        if (p.empty() || !file_exists(p)) return false;
        typedef int (WINAPI *PFN_CreateFromStream)(IStream*, void**);
        typedef int (WINAPI *PFN_GetImageWidth)(void*, UINT*);
        typedef int (WINAPI *PFN_GetImageHeight)(void*, UINT*);
        typedef int (WINAPI *PFN_CreateFromHDC)(HDC, void**);
        typedef int (WINAPI *PFN_DrawImageRectI)(void*, void*, int, int, int, int);
        typedef int (WINAPI *PFN_SetInterpolationMode)(void*, int);
        typedef int (WINAPI *PFN_SetPixelOffsetMode)(void*, int);
        typedef int (WINAPI *PFN_SetSmoothingMode)(void*, int);
        typedef int (WINAPI *PFN_SetCompositingQuality)(void*, int);
        typedef int (WINAPI *PFN_DisposeImage)(void*);
        typedef int (WINAPI *PFN_DeleteGraphics)(void*);
        HMODULE gd = GetModuleHandleW(L"gdiplus.dll");
        if (!gd) return false;
        auto from_stream = (PFN_CreateFromStream)GetProcAddress(gd, "GdipCreateBitmapFromStream");
        auto img_w = (PFN_GetImageWidth)GetProcAddress(gd, "GdipGetImageWidth");
        auto img_h = (PFN_GetImageHeight)GetProcAddress(gd, "GdipGetImageHeight");
        auto from_hdc = (PFN_CreateFromHDC)GetProcAddress(gd, "GdipCreateFromHDC");
        auto draw_i = (PFN_DrawImageRectI)GetProcAddress(gd, "GdipDrawImageRectI");
        auto set_interp = (PFN_SetInterpolationMode)GetProcAddress(gd, "GdipSetInterpolationMode");
        auto set_pixel = (PFN_SetPixelOffsetMode)GetProcAddress(gd, "GdipSetPixelOffsetMode");
        auto set_smooth = (PFN_SetSmoothingMode)GetProcAddress(gd, "GdipSetSmoothingMode");
        auto set_comp = (PFN_SetCompositingQuality)GetProcAddress(gd, "GdipSetCompositingQuality");
        auto dispose = (PFN_DisposeImage)GetProcAddress(gd, "GdipDisposeImage");
        auto del_g = (PFN_DeleteGraphics)GetProcAddress(gd, "GdipDeleteGraphics");
        if (!from_stream || !img_w || !img_h || !from_hdc || !draw_i) return false;
        // Load unlocked via memory stream so local icon files can be renamed/deleted.
        HANDLE hf = CreateFileW(p.c_str(), GENERIC_READ,
                                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hf == INVALID_HANDLE_VALUE) return false;
        DWORD sz = GetFileSize(hf, nullptr);
        if (!sz || sz > 64u * 1024 * 1024) { CloseHandle(hf); return false; }
        HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE, sz);
        if (!hg) { CloseHandle(hf); return false; }
        void* dst = GlobalLock(hg);
        DWORD read = 0;
        bool ok_read = dst && ReadFile(hf, dst, sz, &read, nullptr) && read == sz;
        GlobalUnlock(hg);
        CloseHandle(hf);
        if (!ok_read) { GlobalFree(hg); return false; }
        IStream* stream = nullptr;
        if (FAILED(CreateStreamOnHGlobal(hg, TRUE, &stream)) || !stream) { GlobalFree(hg); return false; }
        void* img = nullptr;
        int st = from_stream(stream, &img);
        stream->Release();
        if (st != 0 || !img) return false;
        UINT iw = 0, ih = 0;
        img_w(img, &iw); img_h(img, &ih);
        void* g = nullptr;
        bool ok = iw && ih && rc.r > rc.l && rc.b > rc.t && from_hdc(mem, &g) == 0 && g;
        if (ok) {
            double sc = std::min((rc.r - rc.l) / (double)iw, (rc.b - rc.t) / (double)ih);
            int dw = std::max(1, (int)(iw * sc)), dh = std::max(1, (int)(ih * sc));
            int x = rc.l + ((rc.r - rc.l) - dw) / 2;
            int y = rc.t + ((rc.b - rc.t) - dh) / 2;
            // GDI+ 默认 Bilinear 缩小图片会产生锯齿/走样，启用高质量双三次插值
            if (set_interp) set_interp(g, 7);      // InterpolationModeHighQualityBicubic
            if (set_pixel) set_pixel(g, 4);        // PixelOffsetModeHalf
            if (set_smooth) set_smooth(g, 2);      // SmoothingModeHighQuality
            if (set_comp) set_comp(g, 2);          // CompositingQualityHighQuality
            draw_i(g, img, x, y, dw, dh);
        }
        if (g && del_g) del_g(g);
        if (dispose) dispose(img);
        return ok;
    }

    std::wstring resolve_img_path(const std::wstring& p) const {
        if (p.empty()) return p;
        if (p[0] == L'\\' || p[0] == L'/' || (p.size() > 1 && p[1] == L':')) return p;
        std::wstring a = join_path(plugin_dir_, p);
        if (file_exists(a)) return a;
        return join_path(data_dir_, p);
    }

    void paint_tile(HDC mem, const Json& item, const Rect& rc, bool hot, bool ghost) {
        if (hot && !ghost) {
            HBRUSH br = CreateSolidBrush(C_TILE_SELECT);
            HGDIOBJ ob = SelectObject(mem, br);
            HGDIOBJ op = SelectObject(mem, GetStockObject(NULL_PEN));
            int rad = std::max(6, (int)std::lround(10 * dpi_scale_));
            RoundRect(mem, rc.l, rc.t, rc.r, rc.b, rad, rad);
            SelectObject(mem, op);
            SelectObject(mem, ob);
            DeleteObject(br);
        }
        if (ghost) return;
        int name_h = (int)std::lround(std::max(16, base_name_size_ + 11) * dpi_scale_);
        int icon_top = (int)std::lround(4 * dpi_scale_);
        int icon_gap = (int)std::lround(4 * dpi_scale_);
        Rect ic_rc = { rc.l, rc.t + icon_top, rc.r, rc.b - name_h - icon_gap };
        int iw = ic_rc.r - ic_rc.l, ih = ic_rc.b - ic_rc.t;
        int side = std::max((int)std::lround(16 * dpi_scale_),
                            std::min(icon_size_, std::min(iw, ih) - (int)std::lround(4 * dpi_scale_)));
        int bx = ic_rc.l + (iw - side) / 2;
        int by = ic_rc.t + (ih - side) / 2;
        Rect icon_box = { bx, by, bx + side, by + side };
        bool drawn = false;
        std::wstring icon = utf8_to_wide(item.find("icon") ? item["icon"].as_string() : "");
        std::wstring low = icon;
        std::transform(low.begin(), low.end(), low.begin(), ::towlower);
        if (low.size() > 4 && low.substr(0, 4) == L"img:") {
            drawn = draw_picture(mem, icon_box, resolve_img_path(icon.substr(4)));
        } else if (low.size() > 3 && low.substr(0, 3) == L"ic:") {
            std::wstring ch = icon.substr(3);
            if (!ch.empty()) {
                // COLR 彩色 emoji 在 GDI 下退化为单色轮廓，优先用彩色 PNG 资源
                std::wstring ep = emoji_png_path(plugin_dir_, ch);
                if (!ep.empty()) drawn = draw_picture(mem, icon_box, ep);
                if (!drawn) {
                    SelectObject(mem, font_emoji_);
                    DrawTextW(mem, ch.c_str(), -1, (LPRECT)&ic_rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
                }
                drawn = true;
            }
        }
        if (!drawn) {
            std::wstring ip = utf8_to_wide(item.find("iconPath") ? item["iconPath"].as_string() : "");
            if (!ip.empty() && icons_) {
                HICON h = icons_->icon(ip, false);
                if (h) { DrawIconEx(mem, bx, by, h, side, side, 0, nullptr, DI_NORMAL); drawn = true; }
            }
        }
        if (!drawn) {
            std::wstring fb = default_icon_png(plugin_dir_, item, icon);
            if (!fb.empty()) drawn = draw_picture(mem, icon_box, fb);
        }
        if (!drawn) {
            SelectObject(mem, font_icon_);
            SetTextColor(mem, C_ICON);
            std::wstring g = fallback_glyph(item, icon);
            DrawTextW(mem, g.c_str(), -1, (LPRECT)&ic_rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }
        SelectObject(mem, font_small_);
        SetTextColor(mem, C_TEXT);
        std::wstring name = utf8_to_wide(item.find("name") ? item["name"].as_string() : "");
        if (name.empty()) name = L"(未命名)";
        Rect tr = { rc.l + 2, rc.b - name_h, rc.r - 2, rc.b - 3 };
        SIZE sz; GetTextExtentPoint32W(mem, name.c_str(), (int)name.size(), &sz);
        UINT align = sz.cx > (tr.r - tr.l) ? DT_LEFT : DT_CENTER;
        DrawTextW(mem, name.c_str(), -1, (LPRECT)&tr, align | DT_VCENTER | DT_SINGLELINE);
    }

    void paint_stop(HDC mem, int cx, int cy, int radius = 13) {
        HPEN pen = CreatePen(PS_SOLID, 3, C_STOP);
        HGDIOBJ op = SelectObject(mem, pen);
        Ellipse(mem, cx - radius, cy - radius, cx + radius, cy + radius);
        int d = 6;
        MoveToEx(mem, cx - d, cy - d, nullptr); LineTo(mem, cx + d, cy + d);
        MoveToEx(mem, cx + d, cy - d, nullptr); LineTo(mem, cx - d, cy + d);
        SelectObject(mem, op);
        DeleteObject(pen);
    }

    void draw(int W, int H) {
        if (W <= 0 || H <= 0 || !ulw_buffer(W, H)) return;
        HDC mem = ulw_.dc;
        HBRUSH sentinel = CreateSolidBrush(RGB(255, 0, 255));
        RECT full = { 0, 0, W, H };
        FillRect(mem, &full, sentinel);
        DeleteObject(sentinel);
        int r = std::max(4, (int)std::lround(base_corner_ * dpi_scale_));
        HRGN hrgn = CreateRoundRectRgn(0, 0, W + 1, H + 1, r, r);
        // SelectClipRgn 返回的是结果码（不是旧 HRGN），不能拿返回值当旧区域还原；
        // 每帧绘制结束后清空裁剪区，再删临时区域，避免 HRGN 泄漏。
        if (hrgn) SelectClipRgn(mem, hrgn);
        HBRUSH br = CreateSolidBrush(C_BG);
        FillRect(mem, &full, br);
        DeleteObject(br);
        SetBkMode(mem, TRANSPARENT);
        int old_stretch = begin_halftone(mem);   // DrawIconEx 缩放到磁贴尺寸时抗锯齿
        auto items = display_items();
        for (int i = 0; i < (int)items.size(); ++i)
            paint_tile(mem, items[i], tile_rect(i), i == hover_, tile_drag_ && i == drag_from_);
        if (tile_drag_ && drag_from_ >= 0 && drag_from_ < (int)items.size()) {
            Rect rc = { drag_pt_x_, drag_pt_y_, drag_pt_x_ + tile_, drag_pt_y_ + tile_ };
            paint_tile(mem, items[drag_from_], rc, false, false);
            HPEN pen = CreatePen(PS_SOLID, 2, drag_outside_ ? C_STOP : C_DRAG);
            HGDIOBJ op = SelectObject(mem, pen);
            HGDIOBJ ob = SelectObject(mem, GetStockObject(HOLLOW_BRUSH));
            RoundRect(mem, rc.l, rc.t, rc.r, rc.b, 10, 10);
            SelectObject(mem, ob);
            SelectObject(mem, op);
            DeleteObject(pen);
            if (drag_outside_) paint_stop(mem, drag_pt_x_ + tile_ / 2, drag_pt_y_ + tile_ / 2);
        }
        // Per-pixel alpha composition (BGRA): sentinel -> transparent,
        // background -> panel alpha, selected block -> tile alpha blended then panel alpha.
        unsigned char* px = (unsigned char*)ulw_.bits;
        int a = alpha_;
        int ta = alpha255((double)tile_alpha_pct_);
        int bg_b = 34, bg_g = 30, bg_r = 30;
        int sel_b = 88, sel_g = 78, sel_r = 78;
        int mb = (sel_b * ta + bg_b * (255 - ta)) / 255;
        int mg = (sel_g * ta + bg_g * (255 - ta)) / 255;
        int mr = (sel_r * ta + bg_r * (255 - ta)) / 255;
        // 悬停高亮块位置：决定图标/文字边缘合成时使用的底板色
        int hot_l = 0, hot_t = 0, hot_r = -1, hot_b = -1;
        if (hover_ >= 0 && hover_ < (int)items.size() && !tile_drag_) {
            Rect hrc = tile_rect(hover_);
            hot_l = hrc.l; hot_t = hrc.t; hot_r = hrc.r; hot_b = hrc.b;
        }
        for (int y = 0, i = 0; y < H; ++y) {
            bool hot_row = (y >= hot_t && y < hot_b);
            for (int x = 0; x < W; ++x, ++i, px += 4) {
                unsigned char b = px[0], g = px[1], rr = px[2];
                bool in_hot = hot_row && (x >= hot_l && x < hot_r);
                int br = in_hot ? sel_r : bg_r;
                int bg_ = in_hot ? sel_g : bg_g;
                int bb = in_hot ? sel_b : bg_b;
                if (b == 255 && g == 0 && rr == 255) {
                    px[0] = px[1] = px[2] = px[3] = 0;
                } else if (b == bg_b && g == bg_g && rr == bg_r) {
                    px[0] = (unsigned char)(bg_b * a / 255);
                    px[1] = (unsigned char)(bg_g * a / 255);
                    px[2] = (unsigned char)(bg_r * a / 255);
                    px[3] = (unsigned char)a;
                } else if (b == sel_b && g == sel_g && rr == sel_r) {
                    px[0] = (unsigned char)(mb * a / 255);
                    px[1] = (unsigned char)(mg * a / 255);
                    px[2] = (unsigned char)(mr * a / 255);
                    px[3] = (unsigned char)a;
                } else {
                    // 图标/文字抗锯齿边缘：按所在底板反解覆盖度，输出预乘 alpha 的 RGB，
                    // 与半透明底板无缝衔接，消除实色锯齿毛边
                    edge_composite(px[0], px[1], px[2], px[3], a, br, bg_, bb);
                }
            }
        }
        if (hrgn) { SelectClipRgn(mem, nullptr); DeleteObject(hrgn); }
        HDC screen = GetDC(nullptr);
        BLENDFUNCTION bf = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
        POINT pt = { 0, 0 };
        SIZE sz = { W, H };
        UpdateLayeredWindow(hwnd_.load(), screen, nullptr, &sz, mem, &pt, 0, &bf, ULW_ALPHA);
        ReleaseDC(nullptr, screen);
        end_halftone(mem, old_stretch);
    }

    void invalidate() {
        HWND h = hwnd_.load();
        if (!h || !IsWindow(h)) return;
        if (is_ui_thread_) {
            // 贴边滑动期间只做位移，不重绘整块分层位图，避免掉帧；
            // 动画结束后统一补一次重绘。
            if (anim_.active) { anim_.need_redraw = true; return; }
            repaint_now();
        } else post(APP_REDRAW);
    }
    void repaint_now() {
        HWND h = hwnd_.load();
        if (!h || !IsWindow(h)) return;
        last_activity_ = now_sec();
        RECT rc; GetClientRect(h, &rc);
        draw(rc.right, rc.bottom);
    }

    // ---------- dock / slide ----------
    // 非阻塞按时间插值滑动：以 GetTickCount64 计时，二次缓出（快起慢停），
    // 展开 ANIM_IN_MS / 收回 ANIM_OUT_MS，每帧只做一次位移，不重绘分层位图。
    void cancel_anim() {
        HWND h = hwnd_.load();
        if (h && IsWindow(h)) KillTimer(h, ANIM_TIMER_ID);
        anim_ = SlideAnim();
    }
    void slide(int tx, int ty, int duration_ms = ANIM_IN_MS, bool is_out = false) {
        HWND h = hwnd_.load();
        if (!h) return;
        RECT rc; GetWindowRect(h, &rc);
        duration_ms = std::max(1, duration_ms);
        if (!ulw_.bm) repaint_now();   // 画布已释放时先重建，避免展开首帧空白
        anim_.active = true;
        anim_.is_out = is_out;
        anim_.need_redraw = false;
        anim_.sx = rc.left; anim_.sy = rc.top;
        anim_.tx = tx; anim_.ty = ty;
        anim_.duration_ms = duration_ms;
        ULONGLONG now_ms = GetTickCount64();
        // 预扣首拍约 16ms，点击/触发立刻有位移反馈，总时长仍受 duration_ms 约束
        anim_.start_ms = now_ms > 16 ? now_ms - 16 : 0;
        last_activity_ = now_sec();
        SetTimer(h, ANIM_TIMER_ID, 10, nullptr);
        on_anim_tick();
    }
    void finish_slide() {
        HWND h = hwnd_.load();
        if (h && IsWindow(h)) KillTimer(h, ANIM_TIMER_ID);
        bool is_out = anim_.is_out, need_redraw = anim_.need_redraw;
        anim_ = SlideAnim();
        if (is_out) {
            shown_ = false;
            hide_at_ = now_sec();
            dock_z_restore();
        } else {
            shown_ = true;
            pending_hide_ = false;
        }
        last_activity_ = now_sec();
        if (need_redraw) invalidate();
    }
    void on_anim_tick() {
        if (!anim_.active) { cancel_anim(); return; }
        HWND h = hwnd_.load();
        if (!h || !IsWindow(h)) { anim_.active = false; return; }
        ULONGLONG now_ms = GetTickCount64();
        ULONGLONG elapsed = now_ms >= anim_.start_ms ? now_ms - anim_.start_ms : 0;
        double t = (double)elapsed / (double)anim_.duration_ms;
        if (t >= 1.0) {
            SetWindowPos(h, nullptr, anim_.tx, anim_.ty, 0, 0,
                         SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            last_activity_ = now_sec();
            finish_slide();
            return;
        }
        // 二次缓出：起手利落、末端减速停靠，避免匀速硬停
        double e = 1.0 - (1.0 - t) * (1.0 - t);
        double dx = (double)(anim_.tx - anim_.sx) * e;
        double dy = (double)(anim_.ty - anim_.sy) * e;
        int nx = anim_.sx + (int)(dx + (dx >= 0 ? 0.5 : -0.5));
        int ny = anim_.sy + (int)(dy + (dy >= 0 ? 0.5 : -0.5));
        SetWindowPos(h, nullptr, nx, ny, 0, 0,
                     SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        last_activity_ = now_sec();
    }
    void enter_dock(const std::string& e) {
        HWND h = hwnd_.load();
        RECT rc; GetWindowRect(h, &rc);
        dock_along_ = (e == "top" || e == "bottom") ? rc.left : rc.top;
        mode_ = "docked"; edge_ = e; shown_ = true; left_at_ = 0.0;
        first_visit_ = false;
        RpcHost::debug("[cpp-launcher] dock enter edge=" + e);
    }
    void leave_dock() {
        cancel_anim();
        bool was_hidden = (mode_ == "docked" && !shown_);
        mode_ = "free"; edge_.clear(); shown_ = true; left_at_ = 0.0;
        first_visit_ = false;
        dock_z_restore();
        if (was_hidden && hwnd_.load()) {
            Rect mon, work; work_area(hwnd_.load(), mon, work);
            RECT rc; GetWindowRect(hwnd_.load(), &rc);
            int ww = rc.right - rc.left, wh = rc.bottom - rc.top;
            int nx = std::min<int>(std::max<int>(rc.left, work.l), work.r - ww);
            int ny = std::min<int>(std::max<int>(rc.top, work.t), work.b - wh);
            SetWindowPos(hwnd_.load(), nullptr, nx, ny, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            remember_window();
        }
    }
    // 置顶开关与实际窗口层级对齐：贴边滑出/宿主重排等会让 WS_EX_TOPMOST
    // 悄悄丢失，而菜单里的「置顶」仍显示勾选，导致任意覆盖顶端触发带的窗口
    // 都能把面板盖住。这里按 topmost_ 自愈，不勾时仍保持普通层。
    void sync_topmost(bool force = false) {
        HWND h = hwnd_.load();
        if (!h || !IsWindow(h)) return;
        // 勾选置顶即最高优先级，唯一例外：右键「插件设置」窗打开期间让出顶层，
        // 避免面板压在设置窗前面（见截图）；关闭后由 APP_TOP 立刻顶回最高层。
        bool want = topmost_.load() && !settings_open_.load();
        bool has = (GetWindowLongW(h, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
        if (!force && want == has) return;
        BOOL ok = SetWindowPos(h, want ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                               SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        bool after = (GetWindowLongW(h, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
        double now = now_sec();
        if (want != has && now - last_top_log_ > 3.0) {
            last_top_log_ = now;
            RpcHost::debug(std::string("[cpp-launcher] topmost resync want=") + (want ? "1" : "0") +
                           " had=" + (has ? "1" : "0") + " now=" + (after ? "1" : "0") +
                           " ok=" + (ok ? "1" : "0"));
        }
    }
    void dock_z_top() {
        sync_topmost();
    }
    void dock_z_restore() {
        if (hwnd_.load() && !topmost_)
            SetWindowPos(hwnd_.load(), HWND_NOTOPMOST, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        else
            sync_topmost();
    }
    void slide_out() {
        HWND h = hwnd_.load();
        if (!h) return;
        Rect mon, work; work_area(h, mon, work);
        RECT rc; GetWindowRect(h, &rc);
        int sx, sy, hx, hy;
        dock_targets(edge_, work, mon.b, rc.right - rc.left, rc.bottom - rc.top,
                     SP_PEEK, 0, dock_along_, sx, sy, hx, hy);
        // 收回更利落（约 140ms）；此刻鼠标多半还在触发带里，
        // 先复位 rearm_，等它离开触发带再靠近才弹，避免点击磁贴后自己弹回。
        rearm_ = false;
        slide(hx, hy, ANIM_OUT_MS, true);
    }
    void slide_in() {
        if (!hwnd_.load()) return;
        dock_z_top();
        Rect mon, work; work_area(hwnd_.load(), mon, work);
        RECT rc; GetWindowRect(hwnd_.load(), &rc);
        int sx, sy, hx, hy;
        dock_targets(edge_, work, mon.b, rc.right - rc.left, rc.bottom - rc.top,
                     0, 0, dock_along_, sx, sy, hx, hy);
        slide(sx, sy, ANIM_IN_MS, false);
    }
    void do_pending_hide() {
        pending_hide_ = false;
        if (mode_ == "docked") slide_out();
        else hide();
    }
    void request_hide(bool immediate) {
        if (immediate) { pending_hide_ = false; do_pending_hide(); return; }
        pending_hide_ = true;
    }

    void on_timer() {
        HWND h = hwnd_.load();
        refresh_settings_open();
        sync_topmost();   // 勾选置顶优先级最高：被外部降层时立刻补回，平时零开销
        if (!h || dragging_ || active_edit_ || menu_is_busy()) return;
        if (GetAsyncKeyState(VK_LBUTTON) & 0x8000) { left_at_ = 0.0; return; }
        double now = now_sec();
        POINT p; GetCursorPos(&p);
        // Idle working-set trim: return dormant shared pages (DLLs, fonts, icon
        // caches) to the OS so the host's "运行中 · N MB" readout stays low.
        if (last_activity_ == 0.0 || last_cursor_.x != p.x || last_cursor_.y != p.y) {
            last_cursor_ = p;
            last_activity_ = now;
        }
        if (now - last_activity_ > 8.0 && now - last_trim_ > 8.0) {
            SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);
            if (!shown_) release_ulw();
            last_trim_ = now;
        }
        bool anim_busy = anim_.active;
        RECT rc; GetWindowRect(h, &rc);
        int m = SP_HIDE_MARGIN;
        bool inside = (rc.left - m) <= p.x && p.x <= (rc.right + m) &&
                      (rc.top - m) <= p.y && p.y <= (rc.bottom + m);
        if (keep_until_ > 0.0) {
            if (inside || now >= keep_until_) keep_until_ = 0.0;
            else return;
        }
        if (pending_hide_) { if (!inside) do_pending_hide(); return; }
        if (!dock_on_ || mode_ != "docked") return;
        // 首次常驻：鼠标还没进过面板前不自动收起；进过一次之后再移出就正常贴边隐藏
        if (first_visit_) {
            if (inside) { first_visit_ = false; left_at_ = 0.0; }
            else return;
        }
        Rect mon, work; work_area(h, mon, work);
        int ww = rc.right - rc.left, wh = rc.bottom - rc.top;
        int sx, sy, hx, hy;
        dock_targets(edge_, work, mon.b, ww, wh, 0, 0, dock_along_, sx, sy, hx, hy);
        bool near_edge = in_trigger(edge_, p.x, p.y, work, sx, sy, ww, wh, SP_BAND);
        // 8px 触发带很窄，鼠标快速划过时采样点可能直接跨过；
        // 对上一采样点到当前点的线段按 2px 步长补采，真正扫过触发带才算命中，
        // 不扩大静态触发带，避免误弹。
        if (!near_edge && edge_cursor_valid_ &&
            crosses_trigger(edge_, edge_prev_cursor_.x, edge_prev_cursor_.y, p.x, p.y,
                            work, sx, sy, ww, wh, SP_BAND)) {
            near_edge = true;
        }
        edge_prev_cursor_ = p;
        edge_cursor_valid_ = true;
        // 滑动期间只跟踪 rearm，不打断动画：
        // 收回途中鼠标离开过触发带再回来，收完即可立刻弹出；一直停在带里则不自己弹回。
        if (anim_busy) {
            if (!shown_ && !near_edge) rearm_ = true;
            return;
        }
        if (!shown_) {
            if (!near_edge) rearm_ = true;
            else if (rearm_) { slide_in(); left_at_ = 0.0; }
        } else {
            if (inside) left_at_ = 0.0;
            // 设置窗口打开时不自动收起面板，但显式拖动贴边产生的 pending_hide_ 仍照常执行
            else if (!settings_open_) slide_out();
        }
    }

    double rescale_for_dpi(int new_dpi) {
        double old_scale = dpi_scale_;
        drop_menu_fonts();
        sync_dpi(new_dpi);
        make_fonts();
        double new_scale = dpi_scale_;
        double ratio = 1.0;
        if (old_scale > 0 && std::abs(new_scale - old_scale) > 1e-6) {
            ratio = new_scale / old_scale;
            RECT rc; GetWindowRect(hwnd_.load(), &rc);
            auto mn = min_size();
            int cw = std::max(mn.first, (int)std::lround((rc.right - rc.left) * ratio));
            int ch = std::max(mn.second, (int)std::lround((rc.bottom - rc.top) * ratio));
            SetWindowPos(hwnd_.load(), nullptr, rc.left, rc.top, cw, ch,
                         SWP_NOZORDER | SWP_NOACTIVATE);
        }
        RECT rc; GetWindowRect(hwnd_.load(), &rc);
        apply_region(std::max<int>(rc.right - rc.left, 10), std::max<int>(rc.bottom - rc.top, 10));
        invalidate();
        return ratio;
    }

    // ---------- WndProc ----------
    // RegisterDragDrop 会子类化窗口并独占 GWLP_USERDATA 保存 OLE 拖放目标；
    // 因此本窗口自己的实例指针必须用 SetPropW 保存，不能碰 GWLP_USERDATA，
    // 否则鼠标消息恢复的同时拖放回调会被 OLE 静默丢弃。
    static LRESULT CALLBACK wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        // WM_NCCREATE 时窗口属性尚未建立，必须先于 self 判断处理。
        if (msg == WM_NCCREATE) {
            CREATESTRUCTW* cs = (CREATESTRUCTW*)lp;
            SetPropW(hwnd, L"LankeShortcutPanelSelf", cs->lpCreateParams);
            return DefWindowProcW(hwnd, msg, wp, lp);
        }
        Launcher* self = (Launcher*)GetPropW(hwnd, L"LankeShortcutPanelSelf");
        return self ? self->dispatch(hwnd, msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
    }

    LRESULT dispatch(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        switch (msg) {
        case WM_CREATE:
            DragAcceptFiles(hwnd, TRUE);
            OleInitialize(nullptr);
            drop_target_ = new ShellDropTarget(hwnd);
            {
                HRESULT hr = RegisterDragDrop(hwnd, drop_target_);
                RpcHost::debug("[cpp-drop] RegisterDragDrop hr=0x" +
                               std::to_string((unsigned)(hr & 0xFFFFFFFF)));
                if (FAILED(hr)) { drop_target_->Release(); drop_target_ = nullptr; }
            }
            return 0;
        case WM_DESTROY:
            if (drop_target_) { RevokeDragDrop(hwnd); drop_target_->Release(); drop_target_ = nullptr; OleUninitialize(); }
            RemovePropW(hwnd, L"LankeShortcutPanelSelf");
            remember_window();
            KillTimer(hwnd, TIMER_ID);
            KillTimer(hwnd, ANIM_TIMER_ID);
            if (ulw_.bm) {
                SelectObject(ulw_.dc, ulw_.old);
                DeleteObject(ulw_.bm);
                DeleteDC(ulw_.dc);
                ulw_ = UlwBuf();
            }
            if (font_icon_) DeleteObject(font_icon_);
            if (font_small_) DeleteObject(font_small_);
            if (font_emoji_) DeleteObject(font_emoji_);
            if (edit_brush_) DeleteObject(edit_brush_);
            PostQuitMessage(0);
            return 0;
        case WM_EXITSIZEMOVE: remember_window(); return 0;
        case WM_CLOSE: request_hide(true); return 0;
        case WM_DROPFILES: {
            HDROP hd = (HDROP)wp;
            UINT n = DragQueryFileW(hd, 0xFFFFFFFF, nullptr, 0);
            std::vector<std::wstring> paths;
            for (UINT i = 0; i < n; ++i) {
                wchar_t buf[1024];
                DragQueryFileW(hd, i, buf, 1024);
                if (buf[0]) paths.push_back(buf);
            }
            DragFinish(hd);
            if (!paths.empty() && cbs_.drop_files) cbs_.drop_files(paths);
            return 0;
        }
        case WM_SHELL_DROP:
            ShellDropTarget::consume(wp, lp, cbs_.drop_files, cbs_.drop_shell);
            return 0;
        case APP_SHOW: {
            bool interrupted_out = anim_.active && anim_.is_out;
            cancel_anim();
            pending_hide_ = false;
            ShowWindow(hwnd, SW_SHOW);
            if (!ulw_.bm) repaint_now();
            if (mode_ == "docked" && (!shown_ || interrupted_out)) slide_in();
            sync_topmost();
            return 0;
        }
        case APP_HIDE: cancel_anim(); ShowWindow(hwnd, SW_HIDE); release_ulw(); return 0;
        case APP_QUIT: DestroyWindow(hwnd); return 0;
        case APP_REFRESH:
        case APP_RELOAD: {
            RECT rc; GetWindowRect(hwnd, &rc);
            apply_region(std::max<int>(rc.right - rc.left, 10), std::max<int>(rc.bottom - rc.top, 10));
            invalidate();
            return 0;
        }
        case APP_TOP:
            sync_topmost(true);
            invalidate();
            return 0;
        case APP_STYLE: {
            std::lock_guard<std::mutex> lk(mu_);
            sync_dpi(window_dpi(hwnd));
            make_fonts();
            RECT rc; GetWindowRect(hwnd, &rc);
            apply_region(std::max<int>(rc.right - rc.left, 10), std::max<int>(rc.bottom - rc.top, 10));
            invalidate();
            return 0;
        }
        case APP_REDRAW: invalidate(); return 0;
        case WM_TIMER:
            if (wp == ANIM_TIMER_ID) on_anim_tick();
            else on_timer();
            return 0;
        case WM_DPICHANGED: rescale_for_dpi(window_dpi(hwnd)); remember_window(); return 0;
        case WM_GETMINMAXINFO: {
            MINMAXINFO* mmi = (MINMAXINFO*)lp;
            auto mn = min_size();
            mmi->ptMinTrackSize.x = mn.first;
            mmi->ptMinTrackSize.y = mn.second;
            return 0;
        }
        case WM_SIZE: {
            RECT rc; GetWindowRect(hwnd, &rc);
            apply_region(std::max<int>(rc.right - rc.left, 10), std::max<int>(rc.bottom - rc.top, 10));
            invalidate();
            return 0;
        }
        case WM_PAINT: {
            PAINTSTRUCT ps;
            BeginPaint(hwnd, &ps);
            RECT rc; GetClientRect(hwnd, &rc);
            draw(rc.right, rc.bottom);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_NCHITTEST: {
            RECT rc; GetWindowRect(hwnd, &rc);
            int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
            bool l = x <= rc.left + sEdge_, rr = x >= rc.right - sEdge_;
            bool t = y <= rc.top + sEdge_, b = y >= rc.bottom - sEdge_;
            if (t && l) return HTTOPLEFT;
            if (t && rr) return HTTOPRIGHT;
            if (b && l) return HTBOTTOMLEFT;
            if (b && rr) return HTBOTTOMRIGHT;
            if (l) return HTLEFT;
            if (rr) return HTRIGHT;
            if (t) return HTTOP;
            if (b) return HTBOTTOM;
            return HTCLIENT;
        }
        case WM_MOUSEMOVE: {
            int cx = GET_X_LPARAM(lp), cy = GET_Y_LPARAM(lp);
            if (pressed_ && !decided_ && (std::abs(cx - down_x_) >= 5 || std::abs(cy - down_y_) >= 5)) {
                decided_ = true;
                if (down_kind_ == "tile" && down_idx_ >= 0 && !down_ctrl_) {
                    tile_drag_ = true;
                    drag_from_ = down_idx_;
                    Rect r0 = tile_rect(down_idx_);
                    drag_pt_x_ = r0.l; drag_pt_y_ = r0.t;
                    drag_outside_ = false;
                    hover_ = down_idx_;
                    invalidate();
                } else {
                    dragging_ = true;
                    POINT sp; GetCursorPos(&sp);
                    RECT rc; GetWindowRect(hwnd, &rc);
                    drag_off_x_ = sp.x - rc.left; drag_off_y_ = sp.y - rc.top;
                    if (down_docked_) leave_dock();
                }
            }
            if (tile_drag_) {
                int W = client_w(), H = client_h(), t = tile_;
                drag_pt_x_ = std::max(0, std::min(cx - drag_grab_x_, W - t));
                drag_pt_y_ = std::max(0, std::min(cy - drag_grab_y_, H - t));
                drag_outside_ = !(0 <= cx && cx <= W && 0 <= cy && cy <= H);
                if (!drag_outside_) {
                    auto ht = hit(cx, cy);
                    if (ht.first == "tile" && ht.second >= 0 && reorder_live(drag_from_, ht.second)) {
                        drag_from_ = ht.second;
                    }
                }
                invalidate();
                return 0;
            }
            if (dragging_) {
                POINT sp; GetCursorPos(&sp);
                int dpi = monitor_dpi_for_point(sp.x, sp.y);
                double want = std::max(0.25, std::min(4.0, dpi / (double)(base_dpi_ ? base_dpi_ : 96)));
                if (std::abs(want - dpi_scale_) > 1e-6) {
                    double ratio = rescale_for_dpi(dpi);
                    drag_off_x_ = (int)std::lround(drag_off_x_ * ratio);
                    drag_off_y_ = (int)std::lround(drag_off_y_ * ratio);
                }
                int nx = sp.x - drag_off_x_, ny = sp.y - drag_off_y_;
                RECT rc; GetWindowRect(hwnd, &rc);
                if (std::abs(nx - rc.left) > 2 || std::abs(ny - rc.top) > 2) drag_moved_ = true;
                SetWindowPos(hwnd, nullptr, nx, ny, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
                return 0;
            }
            auto ht = hit(cx, cy);
            int hv = ht.first == "tile" ? ht.second : -1;
            if (hv != hover_) { hover_ = hv; invalidate(); }
            return 0;
        }
        case WM_LBUTTONDOWN: {
            if (active_edit_) { finish_inline_rename(active_edit_, true); return 0; }
            if (now_sec() < ui_freeze_until_ || now_sec() < swallow_up_until_) return 0;
            swallow_up_until_ = 0.0;
            int cx = GET_X_LPARAM(lp), cy = GET_Y_LPARAM(lp);
            if (mode_ == "docked" && !shown_) { slide_in(); return 0; }
            auto ht = hit(cx, cy);
            down_docked_ = (mode_ == "docked" && shown_);
            pressed_ = true; decided_ = false; tile_drag_ = false;
            dragging_ = false; drag_moved_ = false;
            down_x_ = cx; down_y_ = cy;
            down_kind_ = ht.first; down_idx_ = ht.second;
            down_ctrl_ = (wp & 0x0008) != 0;
            auto items = display_items();
            if (ht.first == "tile" && ht.second >= 0 && ht.second < (int)items.size()) {
                Rect r0 = tile_rect(ht.second);
                drag_grab_x_ = cx - r0.l; drag_grab_y_ = cy - r0.t;
            } else { drag_grab_x_ = drag_grab_y_ = 0; }
            SetCapture(hwnd);
            return 0;
        }
        case WM_LBUTTONUP: {
            if (now_sec() < ui_freeze_until_) {
                pressed_ = false; dragging_ = false; ReleaseCapture(); return 0;
            }
            if (now_sec() < swallow_up_until_) {
                swallow_up_until_ = 0.0;
                pressed_ = false; dragging_ = false; ReleaseCapture(); return 0;
            }
            ReleaseCapture();
            pressed_ = false;
            if (tile_drag_) {
                commit_order();
                tile_drag_ = false; drag_from_ = -1; drag_outside_ = false; hover_ = -1;
                invalidate();
                return 0;
            }
            bool was_drag = dragging_ && drag_moved_;
            dragging_ = false;
            decided_ = true;
            if (!was_drag && down_kind_ == "tile" && down_idx_ >= 0) {
                auto items = display_items();
                if (down_idx_ < (int)items.size()) {
                    Json it = items[down_idx_];
                    if (!handle_tile_click(it, down_idx_)) {
                        if (cbs_.launch) cbs_.launch(it);
                        if (mode_ == "docked") request_hide(false);
                    }
                }
            } else if (was_drag) {
                if (mode_ == "free") {
                    POINT ep; GetCursorPos(&ep);
                    int dpi = monitor_dpi_for_point(ep.x, ep.y);
                    double want = std::max(0.25, std::min(4.0, dpi / (double)(base_dpi_ ? base_dpi_ : 96)));
                    if (std::abs(want - dpi_scale_) > 1e-6) rescale_for_dpi(dpi);
                }
                if (mode_ == "free" && dock_on_) {
                    RECT rc; GetWindowRect(hwnd, &rc);
                    Rect mon, work; work_area(hwnd, mon, work);
                    std::string e = nearest_edge(rc.left, rc.top, rc.right - rc.left,
                                                 rc.bottom - rc.top, work, SP_SNAP_ZONE, seam_edges(hwnd));
                    if (!e.empty()) { enter_dock(e); request_hide(false); }
                }
                remember_window();
            }
            invalidate();
            return 0;
        }
        case WM_LBUTTONDBLCLK:
            if (!is_main()) {
                goto_main();
                swallow_up_until_ = now_sec() + 1.0;
            }
            return 0;
        case WM_RBUTTONUP:
            dispatch_menu_rbutton(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
            return 0;
        case WM_CTLCOLOREDIT: {
            HDC hdc = (HDC)wp;
            SetBkColor(hdc, C_EDIT_BG);
            SetTextColor(hdc, C_TEXT);
            if (!edit_brush_) edit_brush_ = CreateSolidBrush(C_EDIT_BG);
            return (LRESULT)edit_brush_;
        }
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    void thread_main() {
        typedef BOOL(WINAPI *PFN_SetThreadDpiAwarenessContext)(void*);
        auto fn = (PFN_SetThreadDpiAwarenessContext)GetProcAddress(
            GetModuleHandleW(L"user32.dll"), "SetThreadDpiAwarenessContext");
        if (fn) fn((void*)(intptr_t)-4); // PER_MONITOR_AWARE_V2
        else {
            HMODULE sh = LoadLibraryW(L"shcore.dll");
            if (sh) {
                auto p = (BOOL(WINAPI *)(int))GetProcAddress(sh, "SetProcessDpiAwareness");
                if (p) p(2);
            }
        }
        base_dpi_ = REF_DPI;
        create_menu();
        {
            std::lock_guard<std::mutex> lk(mu_);
            sync_dpi(base_dpi_);
            make_fonts();
            window_saved_ = load_json_file(join_path(data_dir_, L"window.json"));
        }
        WNDCLASSW wc;
        ZeroMemory(&wc, sizeof(wc));
        wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
        wc.lpfnWndProc = wndproc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, (LPCWSTR)IDC_ARROW);
        wc.lpszClassName = L"LankeShortcutPanelWin";
        if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
            RpcHost::debug("[cpp-launcher] RegisterClassW failed");

        int W, H, x, y;
        {
            std::lock_guard<std::mutex> lk(mu_);
            Rect mon, work;
            const Json* sv = window_saved_.is_object() ? &window_saved_ : nullptr;
            double sf = 1.0;
            if (sv && sv->find("x") && sv->find("y")) {
                int mdpi = monitor_dpi_from_handle(
                    monitor_for_point((*sv)["x"].as_int(), (*sv)["y"].as_int()), base_dpi_);
                sf = std::max(0.25, std::min(4.0, mdpi / (double)(base_dpi_ ? base_dpi_ : REF_DPI)));
                int sx = (int)std::lround((*sv)["x"].as_int() * sf);
                int sy = (int)std::lround((*sv)["y"].as_int() * sf);
                if (!work_area_point(sx, sy, mon, work)) work_area(nullptr, mon, work);
            } else work_area(nullptr, mon, work);
            sync_dpi(monitor_dpi_from_handle(monitor_for_point((mon.l + mon.r) / 2, (mon.t + mon.b) / 2), base_dpi_));
            sf = dpi_scale_;
            make_fonts();
            auto sz = layout_size();
            W = sz.first; H = sz.second;
            x = work.r - W - 20; y = work.t + 20;
            if (sv && sv->find("x") && sv->find("y") && sv->find("w") && sv->find("h")) {
                int sx = (int)std::lround((*sv)["x"].as_int() * sf);
                int sy = (int)std::lround((*sv)["y"].as_int() * sf);
                auto mn = min_size();
                int sw = std::max(mn.first, std::min((int)std::lround((*sv)["w"].as_int() * sf), work.r - work.l));
                int sh = std::max(mn.second, std::min((int)std::lround((*sv)["h"].as_int() * sf), work.b - work.t));
                std::string smd = sv->find("mode") ? (*sv)["mode"].as_string() : "free";
                std::string sed = sv->find("edge") ? (*sv)["edge"].as_string() : "";
                if (dock_on_ && smd == "docked" && (sed == "top" || sed == "bottom" || sed == "left" || sed == "right")) {
                    W = sw; H = sh;
                    dock_along_ = (sed == "top" || sed == "bottom") ? sx : sy;
                    int ex, ey, hx, hy;
                    dock_targets(sed, work, mon.b, W, H, 0, 0, dock_along_, ex, ey, hx, hy);
                    mode_ = "docked"; edge_ = sed; shown_ = false; rearm_ = true;
                    x = hx; y = hy;
                } else if (work.l <= sx && sx <= work.r - sw && work.t <= sy && sy <= work.b - sh) {
                    W = sw; H = sh; x = sx; y = sy;
                }
            } else {
                // 新机首次启动：默认尺寸对齐本机当前面板（REF_DPI 基准 1308x283，按当前 DPI 等比缩放），
                // 顶部居中常驻；等鼠标移进面板一次、再移出后才转入贴边隐藏。
                auto mn0 = min_size();
                W = std::max(mn0.first, std::min((int)std::lround(1308 * dpi_scale_), work.r - work.l));
                H = std::max(mn0.second, std::min((int)std::lround(283 * dpi_scale_), work.b - work.t));
                x = work.l + (work.r - work.l - W) / 2;
                y = work.t;
                dock_along_ = x;
                mode_ = "docked"; edge_ = "top"; shown_ = true;
                first_visit_ = true;
            }
        }
        // 出生即置顶：对 WS_EX_NOACTIVATE 工具窗口，事后用 SetWindowPos(HWND_TOPMOST)
        // 补置顶可能在系统重排 Z 序前一直不落位（勾着置顶却被最大化窗口盖住）。
        // 建窗时直接带 WS_EX_TOPMOST，之后只在用户切换 / 设置窗开关时事件驱动调整。
        DWORD ex_style = WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;
        if (topmost_.load() && !settings_open_.load()) ex_style |= WS_EX_TOPMOST;
        HWND h = CreateWindowExW(ex_style,
                                 L"LankeShortcutPanelWin", L"捷径面板", WS_POPUP,
                                 x, y, W, H, nullptr, nullptr, GetModuleHandleW(nullptr), this);
        if (!h) { RpcHost::debug("[cpp-launcher] CreateWindowExW failed"); return; }
        hwnd_.store(h);
        is_ui_thread_ = true;
        {
            std::lock_guard<std::mutex> lk(mu_);
            sync_dpi(window_dpi(h));
            make_fonts();
            // 与 Python 版一致：尺寸完全由用户拖动控制，加载时直接用恢复值，
            // 不按内容自动贴合高度。
            apply_region(W, H);
            sync_topmost();
        }
        ShowWindow(h, SW_SHOW);
        repaint_now();
        // 16ms 轮询：8px 触发带很窄，45ms 容易漏采快速划过边缘
        SetTimer(h, TIMER_ID, 16, nullptr);
        alive_.store(true);
        MSG msg;
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        alive_.store(false);
        hwnd_.store(nullptr);
    }
};

} // namespace sp
#include "menu.hpp"
