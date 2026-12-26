#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "json.hpp"
#include <windows.h>
#include <string>
#include <map>
#include <mutex>
#include <condition_variable>
#include <functional>
#include <atomic>
#include <deque>
#include <thread>
#include <chrono>

namespace sp {

struct Handler {
    virtual ~Handler() = default;
    virtual void on_initialized(const Json& params) {}
    virtual Json on_query(const Json& params) { Json r = Json::object(); r["items"] = Json::array(); return r; }
    virtual Json on_action(const Json& params) { Json r = Json::object(); r["effects"] = Json::array(); return r; }
    virtual Json on_details(const Json& params) { return Json::object(); }
    virtual void on_cancel(const Json& params) {}
    virtual void on_settings_changed(const Json& params) {}
    virtual void on_appearance(const Json& params) {}
    virtual void on_show_settings() {}
    virtual Json on_tray_menu() { Json r = Json::object(); r["items"] = Json::array(); return r; }
    virtual void on_menu(const Json& params) {}
    virtual void on_hotkey(const Json& params) {}
    virtual void on_ui_event(const Json& params) {}
    virtual void on_shutdown() {}
};

class RpcHost {
public:
    explicit RpcHost(Handler* h) : handler_(h) {}
    ~RpcHost() = default;

    static void debug(const std::string& text) {
        std::string line = text + "\n";
        DWORD wrote = 0;
        WriteFile(GetStdHandle(STD_ERROR_HANDLE), line.data(), (DWORD)line.size(), &wrote, nullptr);
    }

    void send(const Json& msg) {
        std::string line = msg.stringify() + "\n";
        std::lock_guard<std::mutex> lk(write_mutex_);
        DWORD wrote = 0;
        WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), line.data(), (DWORD)line.size(), &wrote, nullptr);
    }
    void notify(const std::string& method, const Json& params) {
        Json m = Json::object();
        m["jsonrpc"] = Json::string("2.0");
        m["method"] = Json::string(method);
        m["params"] = params;
        send(m);
    }

    // Call a Win顺 tool. Safe from UI/worker threads while serve() is running.
    Json tool(const std::string& name, const Json& arguments) {
        int id = next_id_.fetch_add(1);
        Json req = Json::object();
        req["jsonrpc"] = Json::string("2.0");
        req["id"] = Json::number(id);
        req["method"] = Json::string("winshun/tool");
        Json p = Json::object();
        p["name"] = Json::string(name);
        p["arguments"] = arguments;
        req["params"] = p;
        {
            std::unique_lock<std::mutex> lk(wait_mutex_);
            if (ended_) return gone();
            waiters_[id] = std::make_shared<Waiter>();
        }
        send(req);
        auto w = [&]() {
            std::unique_lock<std::mutex> lk(wait_mutex_);
            return waiters_.find(id) != waiters_.end() ? waiters_[id] : nullptr;
        }();
        if (!w) return gone();
        if (std::this_thread::get_id() == serve_thread_) {
            // Mirror winshun.py: handlers on the serve thread pump incoming lines
            // until the tool answer arrives, otherwise the host would never be read.
            while (true) {
                std::string line = next_line();
                if (line.empty()) return gone();
                if (handle_line(line)) return gone();
                {
                    std::lock_guard<std::mutex> lk(w->m);
                    if (w->ready) return w->answer;
                }
            }
        }
        std::unique_lock<std::mutex> lk(w->m);
        // 宿主万一漏回这条 tool 应答，后台线程不能永久挂死；超时后清理等待项。
        if (!w->cv.wait_for(lk, std::chrono::seconds(15), [&]() { return w->ready; })) {
            lk.unlock();
            std::lock_guard<std::mutex> lk2(wait_mutex_);
            auto it = waiters_.find(id);
            if (it != waiters_.end() && it->second == w) waiters_.erase(it);
            return gone();
        }
        return w->answer;
    }

    Json ui_open(const std::string& title, const Json& body, const std::string& id = "main", const Json& options = Json()) {
        Json a = Json::object();
        a["id"] = Json::string(id);
        a["title"] = Json::string(title);
        a["body"] = body;
        if (options.is_object()) for (const auto& kv : options.obj) a[kv.first] = kv.second;
        return tool("ui_open", a);
    }
    Json ui_update(const std::string& id, const Json& options) {
        Json a = Json::object();
        a["id"] = Json::string(id);
        // 宿主的 ui_update 只认顶层窗口选项（patch/values/notice/body 等）；
        // 写回输入框的值必须放在 values 里，否则宿主忽略、输入框数值不变。
        static const char* TOP_KEYS[] = {
            "patch", "values", "footer", "notice", "toolbar", "body",
            "title", "subtitle", "collapsed", "alwaysOnTop", "focus", "activate"
        };
        Json vals = Json::object();
        if (options.is_object()) {
            for (const auto& kv : options.obj) {
                bool top = false;
                for (const char* k : TOP_KEYS) if (kv.first == k) { top = true; break; }
                if (top) a[kv.first] = kv.second;
                else vals[kv.first] = kv.second;
            }
        }
        if (!vals.obj.empty()) a["values"] = vals;
        return tool("ui_update", a);
    }
    Json ui_close(const std::string& id) {
        Json a = Json::object();
        a["id"] = Json::string(id);
        return tool("ui_close", a);
    }
    void ui_notice(const std::string& text, const std::string& tone = "info", const std::string& id = "manage") {
        Json a = Json::object();
        a["text"] = Json::string(text);
        a["tone"] = Json::string(tone);
        a["durationMs"] = Json::number(2500);
        Json o = Json::object();
        o["notice"] = a;
        ui_update(id, o);
    }
    void update_settings(const Json& values) {
        Json p = Json::object();
        p["settings"] = values;
        notify("winshun/settings/update", p);
    }
    static Json gone() {
        Json e = Json::object();
        e["code"] = Json::number(-32000);
        e["message"] = Json::string("Win顺 went away");
        Json r = Json::object();
        r["error"] = e;
        return r;
    }

    void serve() {
        serve_thread_ = std::this_thread::get_id();
        while (true) {
            std::string line = next_line();
            if (line.empty()) break;
            if (handle_line(line)) return;
        }
        finish();
    }

private:
    struct Waiter {
        std::mutex m;
        std::condition_variable cv;
        bool ready = false;
        Json answer;
    };
    using WaiterPtr = std::shared_ptr<Waiter>;

    Handler* handler_;
    std::mutex write_mutex_;
    std::mutex wait_mutex_;
    std::map<int, WaiterPtr> waiters_;
    std::atomic<int> next_id_{1};
    bool ended_ = false;
    std::thread::id serve_thread_;
    std::mutex line_mutex_;
    std::deque<std::string> queued_;
    std::string read_buf_;

    std::string next_line() {
        {
            std::lock_guard<std::mutex> lk(line_mutex_);
            if (!queued_.empty()) {
                std::string s = queued_.front();
                queued_.pop_front();
                return s;
            }
        }
        HANDLE hIn = GetStdHandle(STD_INPUT_HANDLE);
        char chunk[4096];
        while (true) {
            size_t pos = read_buf_.find('\n');
            if (pos != std::string::npos) {
                std::string line = read_buf_.substr(0, pos);
                read_buf_.erase(0, pos + 1);
                if (!line.empty() && line.back() == '\r') line.pop_back();
                return line;
            }
            DWORD n = 0;
            if (!ReadFile(hIn, chunk, sizeof(chunk), &n, nullptr) || n == 0) return "";
            read_buf_.append(chunk, n);
        }
    }

    void finish() {
        std::map<int, WaiterPtr> all;
        {
            std::lock_guard<std::mutex> lk(wait_mutex_);
            ended_ = true;
            all.swap(waiters_);
        }
        for (auto& kv : all) {
            {
                std::lock_guard<std::mutex> lk(kv.second->m);
                kv.second->answer = gone();
                kv.second->ready = true;
            }
            kv.second->cv.notify_all();
        }
    }

    void reply(const Json& msg_id, const Json& result) {
        Json r = Json::object();
        r["jsonrpc"] = Json::string("2.0");
        r["id"] = msg_id;
        r["result"] = result;
        send(r);
    }
    void reply_error(const Json& msg_id, int code, const std::string& message) {
        Json e = Json::object();
        e["code"] = Json::number(code);
        e["message"] = Json::string(message);
        Json r = Json::object();
        r["jsonrpc"] = Json::string("2.0");
        r["id"] = msg_id;
        r["error"] = e;
        send(r);
    }

    bool handle_line(const std::string& line) {
        bool ok = false;
        Json msg = Json::parse(line, &ok);
        if (!ok || !msg.is_object()) { debug("not JSON: " + line.substr(0, 200)); return false; }
        const Json* p_method = msg.find("method");
        const Json* p_id = msg.find("id");
        Json id = p_id ? *p_id : Json();
        if (!p_method) {
            // answer to a tool call
            if (p_id && p_id->is_number()) {
                WaiterPtr w;
                {
                    std::lock_guard<std::mutex> lk(wait_mutex_);
                    int key = (int)p_id->as_int();
                    auto it = waiters_.find(key);
                    if (it != waiters_.end()) { w = it->second; waiters_.erase(it); }
                }
                if (w) {
                    const Json* err = msg.find("error");
                    Json ans = err ? Json::object() : (msg.find("result") ? *msg.find("result") : Json::object());
                    if (err) ans["error"] = *err;
                    {
                        std::lock_guard<std::mutex> lk(w->m);
                        w->answer = ans;
                        w->ready = true;
                    }
                    w->cv.notify_all();
                }
            }
            return false;
        }
        std::string method = p_method->as_string();
        const Json params = msg.find("params") ? *msg.find("params") : Json::object();
        if (method == "initialize") {
            Json r = Json::object();
            r["protocolVersion"] = Json::string("1");
            r["name"] = Json::string("shortcut-panel");
            reply(id, r);
            if (handler_) handler_->on_initialized(params);
        } else if (method == "query") {
            Json r = handler_ ? handler_->on_query(params) : Json::object();
            if (!r.is_object() || !r.find("items")) {
                Json x = Json::object(); x["items"] = r.is_array() ? r : Json::array();
                r = x;
            }
            reply(id, r);
        } else if (method == "action") {
            Json r = handler_ ? handler_->on_action(params) : Json::object();
            if (!r.is_object() || !r.find("effects")) {
                Json x = Json::object(); x["effects"] = r.is_array() ? r : Json::array();
                r = x;
            }
            reply(id, r);
        } else if (method == "details") {
            reply(id, handler_ ? handler_->on_details(params) : Json::object());
        } else if (method == "cancel") {
            if (handler_) handler_->on_cancel(params);
        } else if (method == "settingsChanged") {
            if (handler_) handler_->on_settings_changed(params);
        } else if (method == "appearance") {
            if (handler_) handler_->on_appearance(params);
        } else if (method == "showSettings") {
            reply(id, Json::object());
            if (handler_) handler_->on_show_settings();
        } else if (method == "trayMenu") {
            reply(id, handler_ ? handler_->on_tray_menu() : Json::object());
        } else if (method == "menu") {
            if (handler_) handler_->on_menu(params);
        } else if (method == "hotkey") {
            if (handler_) handler_->on_hotkey(params);
        } else if (method == "ui/event") {
            if (handler_) handler_->on_ui_event(params);
        } else if (method == "shutdown") {
            if (handler_) handler_->on_shutdown();
            reply(id, Json::object());
            finish();
            return true;
        } else if (!p_id->is_null()) {
            reply_error(id, -32601, "Method not found: " + method);
        }
        return false;
    }
};

} // namespace sp
