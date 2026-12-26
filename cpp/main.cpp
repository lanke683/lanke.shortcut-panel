#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "protocol.hpp"
#include "store.hpp"
#include "icons.hpp"
#include "geom.hpp"
#include "launcher.hpp"
#include "actions.hpp"
#include "ui.hpp"
#include <windows.h>
#include <shellapi.h>
#include <memory>
#include <mutex>
#include <vector>

using namespace sp;

class PanelHandler : public Handler {
public:
    PanelHandler() : data_(utf8_to_wide(env_utf8("WS_DATA_DIR"))) {
        if (data_.data_dir.empty()) {
            std::string pd = env_utf8("WS_PLUGIN_DIR");
            if (pd.empty()) {
                wchar_t buf[MAX_PATH];
                GetModuleFileNameW(nullptr, buf, MAX_PATH);
                std::wstring exepath(buf);
                size_t slash = exepath.find_last_of(L"\\/");
                pd = wide_to_utf8(slash == std::wstring::npos ? std::wstring() : exepath.substr(0, slash));
            }
            data_.data_dir = join_path(utf8_to_wide(pd), L"data");
            ensure_dir(data_.data_dir);
        }
        plugin_dir_ = utf8_to_wide(env_utf8("WS_PLUGIN_DIR"));
        if (plugin_dir_.empty()) {
            wchar_t buf[MAX_PATH];
            GetModuleFileNameW(nullptr, buf, MAX_PATH);
            std::wstring exepath(buf);
            size_t slash = exepath.find_last_of(L"\\/");
            plugin_dir_ = slash == std::wstring::npos ? std::wstring() : exepath.substr(0, slash);
        }
    }

    void on_initialized(const Json& params) override {
        {
            std::lock_guard<std::mutex> lk(settings_mu_);
            settings_ = params.find("settings") ? *params.find("settings") : Json::object();
        const Json* dd = params.find("dataDir");
        if (dd && dd->is_string() && !dd->str.empty()) {
            data_.data_dir = utf8_to_wide(dd->str);
            ensure_dir(data_.data_dir);
        }
        const Json* pd = params.find("pluginDir");
        if (pd && pd->is_string() && !pd->str.empty()) plugin_dir_ = utf8_to_wide(pd->str);
            restore_style();   // 所有非 manifest 设置以本地 style.json 为唯一账本（调用时持 settings_mu_）
        }
        Json init_settings = snapshot_settings();
        cleanup_old_scripts(data_);
        Json d = data_.load_data();
        int cats = d.find("categories") && d["categories"].is_array() ? (int)d["categories"].arr.size() : 0;
        RpcHost::debug("[shortcut-panel] cpp initialized: categories=" + std::to_string(cats) +
                       " dataDir=" + wide_to_utf8(data_.data_dir));

        LauncherCallbacks cbs;
        cbs.launch = [this](const Json& item) {
            run_item(host_, data_, item, [this](const Json& it) {
                if (ui_) ui_->open_search_box(it);
            });
        };
        cbs.drop_files = [this](const std::vector<std::wstring>& paths) {
            if (ui_) ui_->drop_files(paths);
        };
        cbs.drop_shell = [this](const std::vector<Json>& items) {
            if (ui_) ui_->drop_shell(items);
        };
        cbs.on_reorder = [this](const std::string& cat_id, const Json& keys) {
            Json cur = data_.load_data();
            cur["orders"][cat_id] = keys;
            data_.save_data(cur);
        };
        cbs.on_tab = [this](const std::string& cid) {
            Json cur = data_.load_data();
            cur["current"] = Json::string(cid);
            data_.save_data(cur);
        };
        cbs.save_window = [this](int x, int y, int w, int h,
                                 const std::string& mode, const std::string& edge) {
            Json wj = Json::object();
            wj["x"] = Json::number(x); wj["y"] = Json::number(y);
            wj["w"] = Json::number(w); wj["h"] = Json::number(h);
            wj["mode"] = Json::string(mode); wj["edge"] = Json::string(edge);
            data_.save_json(L"window.json", wj);
        };
        cbs.on_top_changed = [this](bool v) {
            Json s = Json::object();
            s["alwaysOnTop"] = Json::boolean(v);
            publish_settings(s);
        };
        cbs.ui_command = [this](const std::string& cmd) {
            if (ui_) ui_->ui_command(cmd);
        };
        cbs.item_command = [this](const std::string& cmd, const Json& item) {
            if (ui_) ui_->item_command(cmd, item);
        };
        cbs.rename_apply = [this](const Json& ref, const std::string& name, bool is_cat) {
            ::sp::rename_apply(data_, ref, name, is_cat);
            if (ui_) ui_->reload_ui();
        };

        launcher_.reset(new Launcher(host_, &icons_, plugin_dir_, data_.data_dir, init_settings, d, cbs));
        ui_.reset(new UiForms(host_, &data_, launcher_.get()));
        ui_->set_settings(init_settings);
        ui_->set_publish_settings([this](const Json& patch) { publish_settings(patch); });
        ui_->set_plugin_dir(plugin_dir_);
        initialized_ = true;
        // 与 Python 版一致：始终启动 launcher 线程，autoOpen=false 只隐藏窗口，
        // 这样在 Win顺搜索「捷径面板」点打开时仍能把面板叫出来。
        launcher_->start();
        const Json* ao = init_settings.find("autoOpen");
        if (ao && !json_bool(*ao, true)) launcher_->hide();
    }

    Json on_query(const Json& params) override {
        Json items = Json::array();
        Json it = Json::object();
        it["id"] = Json::string("main");
        it["title"] = Json::string("\xe6\x8d\xb7\xe5\xbe\x84\xe9\x9d\xa2\xe6\x9d\xbf");
        it["subtitle"] = Json::string("\xe5\x9b\x9e\xe8\xbd\xa6\xe6\x89\x93\xe5\xbc\x80\xe6\x8d\xb7\xe5\xbe\x84\xe9\x9d\xa2\xe6\x9d\xbf");
        it["icon"] = Json::string("ph:app-window");
        items.push(it);
        Json r = Json::object();
        r["items"] = items;
        return r;
    }

    Json on_action(const Json& params) override {
        if (launcher_) launcher_->show();
        Json effects = Json::array();
        Json hide = Json::object();
        hide["type"] = Json::string("hide");
        effects.push(hide);
        Json r = Json::object();
        r["effects"] = effects;
        return r;
    }

    void on_settings_changed(const Json& params) override {
        Json merged;
        {
            std::lock_guard<std::mutex> lk(settings_mu_);
            settings_ = params.find("settings") ? *params.find("settings") : Json::object();
            restore_style();   // 宿主回推可能带 ini 旧值，用本地账兜底，避免冲掉刚改的设置
            merged = settings_;
        }
        if (ui_) ui_->set_settings(merged);
        if (launcher_) launcher_->apply_settings(merged);
    }

    void on_show_settings() override {
        if (launcher_) launcher_->set_settings_open(true);
        if (ui_) ui_->open_settings_ui();
    }

    void on_ui_event(const Json& params) override {
        if (ui_) ui_->on_event(params);
    }

    void on_shutdown() override {
        if (launcher_) launcher_->quit();
        icons_.clear_all();
    }

    void set_host(RpcHost* h) { host_ = h; }

private:
    // 所有设置统一走这一本账：先落本地 style.json，再同步面板/设置窗/右键菜单，
    // 最后通知宿主（宿主只接受 plugin.json 声明的 autoOpen，其余键会被忽略）。
    // 不依赖宿主 settingsChanged 回推，彻底消除各处显示与实际状态打架。
    void publish_settings(const Json& patch) {
        if (!patch.is_object()) return;
        Json merged;
        {
            std::lock_guard<std::mutex> lk(settings_mu_);
            for (const auto& kv : patch.obj) settings_[kv.first] = kv.second;
            save_local_settings();   // 调用时持 settings_mu_
            merged = settings_;
        }
        if (ui_) ui_->set_settings(merged);
        if (launcher_) launcher_->apply_settings(merged);
        host_->update_settings(patch);
    }
    Json snapshot_settings() const {
        std::lock_guard<std::mutex> lk(settings_mu_);
        return settings_;
    }
    // 本地设置账：保存所有非 manifest 设置项（样式 6 项 + 面板置顶 + 列数）。
    // autoOpen 由 Win顺主菜单真管并会回推，不写进本地账。
    static std::vector<const char*> local_setting_keys() {
        return {"iconGap", "iconSize", "nameSize", "panelCorner",
                "panelAlpha", "tileAlpha", "alwaysOnTop", "columns"};
    }
    void restore_style() {
        Json local = data_.load_json(L"style.json");
        if (!local.is_object()) return;
        for (const char* k : local_setting_keys())
            if (local.find(k)) settings_[k] = (*local.find(k));
    }
    void save_local_settings() {
        Json local = data_.load_json(L"style.json");
        if (!local.is_object()) local = Json::object();
        for (const char* k : local_setting_keys())
            if (settings_.find(k)) local[k] = (*settings_.find(k));
        data_.save_json(L"style.json", local);
    }

    Store data_;
    IconStore icons_;
    RpcHost* host_ = nullptr;
    std::wstring plugin_dir_;
    std::unique_ptr<Launcher> launcher_;
    std::unique_ptr<UiForms> ui_;
    mutable std::mutex settings_mu_;
    Json settings_;
    bool initialized_ = false;
};

static LONG WINAPI veh_log(PEXCEPTION_POINTERS ep) {
    if (ep && ep->ExceptionRecord) {
        DWORD code = ep->ExceptionRecord->ExceptionCode;
        if (code == 0x40010006 || code == 0x40010007) return EXCEPTION_CONTINUE_SEARCH;
        ULONG_PTR addr = (ULONG_PTR)ep->ExceptionRecord->ExceptionAddress;
        fprintf(stderr, "[cpp-veh] code=0x%08lx addr=0x%p stage=%s\n",
                (unsigned long)code, (void*)addr, g_menu_stage ? g_menu_stage : "none");
        fflush(stderr);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    AddVectoredExceptionHandler(1, veh_log);
    OleInitialize(nullptr);
    PanelHandler handler;
    RpcHost host(&handler);
    handler.set_host(&host);
    host.serve();
    OleUninitialize();
    return 0;
}
