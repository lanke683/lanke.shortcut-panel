#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "actions.hpp"
#include "icon_picker.hpp"
#include "launcher.hpp"
#include <windows.h>
#include <commdlg.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <map>
#include <mutex>
#include <thread>
#include <tuple>
#include <string>
#include <vector>

namespace sp {

static const char* UI_MANAGE = "manage";
static const char* UI_FORM = "form";
static const char* UI_SETTINGS = "settings";
static const char* UI_HELP = "script_help";

static const char* KINDS[] = {"app", "folder", "url", "action", "shell", "search"};
static const std::pair<const char*, const char*> KIND_LABEL[] = {
    {"app", "程序/文件"}, {"folder", "文件夹"}, {"url", "网址"},
    {"action", "运行程序"}, {"shell", "系统文件"}, {"search", "搜索框"},
    {"script", "执行脚本"}, {"hotkey", "快捷键"},
};
static const std::pair<const char*, const char*> SCRIPT_TYPES[] = {
    {"CMD_K", "CMD命令（完成后保留窗口）"},
    {"CMD_C", "CMD命令（完成后关闭窗口）"},
    {"CMD_H", "CMD命令（隐藏命令行窗口）"},
    {"BAT", "BAT批处理脚本(.bat)"},
    {"CMD_F", "CMD批处理脚本(.cmd)"},
    {"PS", "PowerShell脚本(.ps1)"},
    {"AHK", "AutoHotKey脚本(.ahk)"},
    {"CUSTOM", "自定义脚本类型"},
};
static const std::pair<const char*, const char*> SCRIPT_ENCODINGS[] = {
    {"utf-8", "UTF8（有BOM）"}, {"UTF8-NOBOM", "UTF8（无BOM）"},
    {"utf-16", "UTF-16 LE"}, {"utf-16BE", "UTF-16 BE"},
    {"us-ascii", "ASCII"}, {"utf-7", "UTF7"}, {"utf-32", "UTF32"},
    {"default", "系统默认（gb2312）"},
};
static const std::tuple<const char*, const char*, const char*> SEARCH_PRESETS[] = {
    {"bilibili", "搜哔哩", "https://search.bilibili.com/all?keyword={q}"},
    {"baidu", "百度搜索", "https://www.baidu.com/s?wd={q}"},
    {"google", "搜谷歌", "https://www.google.com/search?q={q}"},
    {"bing", "搜必应", "https://www.bing.com/search?q={q}"},
    {"youtube", "搜YouTube", "https://www.youtube.com/results?search_query={q}"},
    {"douyin", "抖音搜索", "https://www.douyin.com/search/{q}"},
    {"zhihu", "知乎搜索", "https://www.zhihu.com/search?type=content&q={q}"},
    {"github", "搜GitHub", "https://github.com/search?q={q}"},
    {"custom", "自定义", ""},
};

inline std::string kind_label(const std::string& k) {
    for (const auto& p : KIND_LABEL) if (k == p.first) return p.second;
    return k;
}
inline std::string kind_icon(const std::string& k) {
    if (k == "folder") return "ph:folder";
    if (k == "url") return "ph:globe-hemisphere";
    if (k == "action" || k == "script" || k == "hotkey") return "ph:terminal";
    if (k == "shell") return "ph:desktop";
    if (k == "search") return "ph:search";
    return "ph:app-window";
}
inline Json jarr() { return Json::array(); }
inline Json jobj() { return Json::object(); }

inline Json node(const char* type, const std::string& id = "") {
    Json n = Json::object();
    n["type"] = Json::string(type);
    if (!id.empty()) n["id"] = Json::string(id);
    return n;
}
inline Json option(const std::string& value, const std::string& title) {
    Json o = Json::object();
    o["value"] = Json::string(value);
    o["title"] = Json::string(title);
    return o;
}
inline Json choice_node(const std::string& id, const std::string& value,
                        const std::vector<std::pair<std::string, std::string>>& opts, bool live = false) {
    Json c = node("choice", id);
    c["value"] = Json::string(value);
    c["options"] = jarr();
    for (const auto& o : opts) c["options"].push(option(o.first, o.second));
    if (live) c["live"] = Json::boolean(true);
    return c;
}
inline Json setting_row(const std::string& title, Json control) {
    Json r = node("settingRow");
    r["title"] = Json::string(title);
    r["control"] = control;
    return r;
}
inline Json stepper_node(const std::string& id, const std::string& title, int value) {
    Json row = node("row");
    row["fill"] = Json::boolean(false);
    row["spacing"] = Json::number(6);
    Json inp = node("input", id);
    inp["value"] = Json::string(std::to_string(value));
    inp["width"] = Json::number(88);
    inp["inputMode"] = Json::string("numeric");
    row["children"].push(inp);
    Json dec = node("button", id + "_dec"); dec["text"] = Json::string("\xe2\x88\x92"); dec["tabFocus"] = Json::boolean(false);
    Json inc = node("button", id + "_inc"); inc["text"] = Json::string("+"); inc["tabFocus"] = Json::boolean(false);
    row["children"].push(dec); row["children"].push(inc);
    return setting_row(title, row);
}
inline Json slider_node(const std::string& id, const std::string& title, int value,
                        int lo, int hi, const char* unit) {
    Json row = node("row");
    row["fill"] = Json::boolean(false);
    row["spacing"] = Json::number(8);
    Json s = node("slider", id);
    s["value"] = Json::number(value); s["min"] = Json::number(lo); s["max"] = Json::number(hi);
    s["step"] = Json::number(1); s["decimals"] = Json::number(0);
    s["unit"] = Json::string(unit); s["live"] = Json::boolean(true);
    row["children"].push(s);
    return setting_row(title, row);
}
inline Json input_node(const std::string& id, const std::string& label, const std::string& value,
                       const std::string& placeholder = "", bool live = true) {
    Json n = node("input", id);
    if (!label.empty()) n["label"] = Json::string(label);
    n["value"] = Json::string(value);
    if (!placeholder.empty()) n["placeholder"] = Json::string(placeholder);
    if (live) n["live"] = Json::boolean(true);
    return n;
}
inline Json text_node(const std::string& text, const char* variant = "caption", const char* tone = "muted") {
    Json n = node("text");
    n["text"] = Json::string(text);
    n["variant"] = Json::string(variant);
    n["tone"] = Json::string(tone);
    return n;
}
inline Json button_node(const std::string& id, const std::string& text, const char* variant = "subtle", bool close = false) {
    Json n = node("button", id);
    n["text"] = Json::string(text);
    n["variant"] = Json::string(variant);
    n["tabFocus"] = Json::boolean(false);
    if (close) n["close"] = Json::boolean(true);
    return n;
}
inline Json footer_actions(const std::vector<Json>& actions) {
    Json f = Json::object();
    f["actions"] = jarr();
    for (const auto& a : actions) f["actions"].push(a);
    return f;
}
inline Json two_buttons(const std::string& token, const char* save_text = "保存") {
    return footer_actions({
        button_node("form_cancel__" + token, "\xe5\x8f\x96\xe6\xb6\x88", "subtle", true),
        button_node("form_save__" + token, save_text, "primary"),
    });
}

inline int setting_int(const Json& s, const char* key, int def, int lo, int hi) {
    double v = def;
    if (s.is_object() && s.find(key)) {
        const Json& j = *s.find(key);
        if (j.is_number()) v = j.as_double();
        else if (j.is_string()) { try { v = std::stod(j.str); } catch (...) {} }
    }
    int i = (int)std::lround(v);
    return std::max(lo, std::min(hi, i));
}
inline int alpha_pct(const Json& s, const char* key, int def) {
    double x = def;
    if (s.is_object() && s.find(key)) {
        const Json& j = *s.find(key);
        if (j.is_number()) x = j.as_double();
        else if (j.is_string()) { try { x = std::stod(j.str); } catch (...) {} }
    }
    if (x > 100) x = x / 255.0 * 100.0;
    return std::max(0, std::min(100, (int)std::lround(x)));
}
inline int ui_int(const Json& values, const std::string& key, int def) {
    if (!values.is_object() || !values.find(key)) return def;
    const Json& j = (*values.find(key));
    try {
        double v = j.is_number() ? j.as_double() : std::stod(j.str);
        return (int)std::lround(v);
    } catch (...) { return def; }
}
inline std::string ui_str(const Json& values, const std::string& key, const std::string& def = "") {
    if (!values.is_object() || !values.find(key)) return def;
    const Json& j = *values.find(key);
    return j.is_string() ? j.str : j.stringify();
}

inline std::wstring desktop_path() {
    wchar_t buf[MAX_PATH];
    if (SHGetFolderPathW(nullptr, CSIDL_DESKTOPDIRECTORY, nullptr, 0, buf) == S_OK && buf[0]) return buf;
    const char* up = getenv("USERPROFILE");
    return up ? join_path(utf8_to_wide(up), L"Desktop") : L"C:\\";
}

class UiForms {
public:
    UiForms(RpcHost* host, Store* store, Launcher* launcher)
        : host_(host), store_(store), launcher_(launcher) {}

    void on_event(const Json& event) {
        if (!event.is_object()) return;
        std::string typ = event.find("type") ? event["type"].as_string() : "";
        std::string cid = event.find("id") ? event["id"].as_string() : "";
        Json values = event.find("values") ? *event.find("values") : Json::object();
        {
            std::lock_guard<std::mutex> lk(settings_values_mutex_);
            if (settings_values_.find(cid) != settings_values_.end()) {
                const Json* raw = event.find("value");
                settings_values_[cid] = raw ? (raw->is_string() ? raw->str : raw->stringify()) : ui_str(values, cid);
            }
        }
        if (typ == "submit" && (cid == "sb_q" || (values.is_object() && values.find("sb_q")))) {
            Json vv = values.is_object() ? values : Json::object();
            if (ui_str(vv, "sb_q").empty() && event.find("value"))
                vv["sb_q"] = (*event.find("value")).is_string() ? (*event.find("value")) : Json::string("");
            for (const auto& kv : form_state_) {
                if (kv.second.is_object() && kv.second.find("mode") && kv.second["mode"].as_string() == "search") {
                    handle_click("form_save__" + kv.first, vv);
                    return;
                }
            }
        }
        if (typ == "click" || typ == "submit" || typ == "chromeAction") {
            handle_click(cid, values);
        } else if (typ == "change") {
            // 用户手动改了图标输入框：清掉选择器缓存，以手动输入为准
            if (cid == "f_icon" || cid == "sc_icon" || cid == "f_iconfile") {
                std::lock_guard<std::mutex> lk(pending_mutex_);
                pending_fields_.erase(cid);
            }
            std::string val = event.find("value") ? (event["value"].is_string() ? event["value"].str : event["value"].stringify()) : ui_str(values, cid);
            if (cid == "sc_type") {
                // 与 Python 版一致：控制节点显隐必须包在 patch 里，直接发节点 id 宿主不认
                Json p = jobj(); p["patch"] = jobj();
                p["patch"]["sc_custom"] = jobj();
                p["patch"]["sc_custom"]["visible"] = Json::boolean(val == "CUSTOM");
                host_->ui_update(UI_FORM, p);
            } else if (cid == "as_preset") {
                for (const auto& pr : SEARCH_PRESETS) {
                    if (val == std::get<0>(pr)) {
                        Json v = jobj();
                        v["as_name"] = Json::string(std::get<1>(pr));
                        v["as_url"] = Json::string(std::get<2>(pr));
                        host_->ui_update(UI_FORM, v);
                        break;
                    }
                }
            } else if (cid == "f_iconfile" && !val.empty()) {
                Json v = jobj(); v["f_icon"] = Json::string("img:" + val);
                host_->ui_update(UI_FORM, v);
            } else if (cid == "s_gap" || cid == "s_icon" || cid == "s_name" ||
                       cid == "s_alpha" || cid == "s_tilealpha" || cid == "s_corner") {
                try {
                    int n = (int)std::lround(std::stod(val));
                    preview_setting(cid, n);
                } catch (...) {}
            }
        } else if (typ == "tab") {
            std::string cur = event.find("value") ? event["value"].as_string() : cid;
            if (!cur.empty()) {
                Json d = store_->load_data();
                for (const auto& c : d["categories"].arr)
                    if (c.is_object() && c.find("id") && c["id"].as_string() == cur) {
                        d["current"] = Json::string(cur);
                        store_->save_data(d);
                        break;
                    }
            }
        } else if (typ == "close") {
            if (cid == UI_SETTINGS && launcher_) {
                launcher_->set_settings_open(false);
                revert_preview();
                std::lock_guard<std::mutex> lk(settings_values_mutex_);
                settings_values_.clear();
            }
            if (cid == UI_FORM) {
                std::lock_guard<std::mutex> lk(pending_mutex_);
                pending_fields_.clear();
            }
            form_state_.erase(cid);
        }
    }

    void reload_ui() {
        if (launcher_) launcher_->refresh();
    }
    void notice(const std::string& text, const char* tone = "info") {
        Json a = jobj();
        a["text"] = Json::string(text);
        a["tone"] = Json::string(tone);
        a["durationMs"] = Json::number(2500);
        Json o = jobj(); o["notice"] = a;
        host_->ui_update(UI_MANAGE, o);
    }

    // ---------------- 右键菜单入口 ----------------

    // 当前面板所在分类（以 Launcher 内存为准，避免磁盘 current 短暂滞后导致新建项落到外层）
    std::string target_cat() const {
        std::string c = launcher_ ? launcher_->current_cat_id() : "";
        if (!c.empty()) return c;
        Json d = store_->load_data();
        return d.find("current") && d["current"].is_string() ? d["current"].str : "";
    }

    void ui_command(const std::string& cmd) {
        if (cmd == "refresh") { reload_ui(); return; }
        if (cmd == "open_settings") { open_settings_ui(); return; }
        if (cmd == "open_manage") { open_manage(); return; }
        if (cmd == "newitem") {
            open_item_form("newitem", target_cat(), Json());
            return;
        }
        if (cmd == "add_category") { open_cat_form("newcat", Json()); return; }
        if (cmd == "add_action") { add_action(target_cat()); return; }
        if (cmd == "add_script") { open_script_form("add_script", Json(), target_cat()); return; }
        if (cmd == "add_search") { add_search(target_cat()); return; }
        if (cmd == "add_shortcut") { add_shortcut(target_cat()); return; }
    }

    void item_command(const std::string& cmd, const Json& item) {
        if (cmd == "edit_item") {
            if (!item.is_object()) return;
            if (item.find("kind") && item["kind"].as_string() == "script") open_script_form("edit_script", item);
            else open_item_form("edititem", "", item);
        } else if (cmd == "delete_item") {
            std::string iid = item.find("id") ? item["id"].as_string() : "";
            delete_item_by_id(*store_, iid);
            reload_ui();
            notice("\xe5\xb7\xb2\xe5\x88\xa0\xe9\x99\xa4\xef\xbc\x9a" + (item.find("name") ? item["name"].as_string() : ""));
        } else if (cmd == "edit_category") {
            Json d = store_->load_data();
            std::string cid = item.find("_cat") ? item["_cat"].as_string() : "";
            for (const auto& c : d["categories"].arr)
                if (c.is_object() && c.find("id") && c["id"].as_string() == cid) { open_cat_form("renamecat", c); break; }
        } else if (cmd == "delete_category") {
            std::string cid = item.find("_cat") ? item["_cat"].as_string() : "";
            Json d = store_->load_data();
            if (d["categories"].arr.size() <= 1) { notice("\xe8\x87\xb3\xe5\xb0\x91\xe4\xbf\x9d\xe7\x95\x99\xe4\xb8\x80\xe4\xb8\xaa\xe6\x94\xb6\xe8\x97\x8f\xe5\xa4\xb9", "warn"); return; }
            delete_category_by_id(*store_, cid);
            reload_ui();
        }
    }

    // ---------------- hostUi 表单 ----------------

    void open_item_form(const std::string& mode, const std::string& cat_id, const Json& item) {
        std::string kind = item.is_object() && item.find("kind") ? item["kind"].as_string() : "app";
        std::string name = item.is_object() && item.find("name") ? item["name"].as_string() : "";
        std::string icon = item.is_object() && item.find("icon") ? item["icon"].as_string() : "";
        std::string value = item.is_object() && item.find("value") ? item["value"].as_string() : "";
        std::vector<Json> ch;
        ch.push_back(input_node("f_name", "\xe5\x90\x8d\xe7\xa7\xb0", name, "\xe7\xa3\x81\xe8\xb4\xb4\xe4\xb8\x8a\xe6\x98\xbe\xe7\xa4\xba\xe7\x9a\x84\xe5\x90\x8d\xe5\xad\x97"));
        Json icon_row = node("row"); icon_row["spacing"] = Json::number(8);
        Json fi = input_node("f_icon", "", icon, "\xe7\x82\xb9\xe5\x8f\xb3\xe4\xbe\xa7\xe6\x8c\x89\xe9\x92\xae\xe9\x80\x89\xe5\x9b\xbe\xe6\xa0\x87");
        fi["fill"] = Json::boolean(true);
        icon_row["children"].push(fi);
        icon_row["children"].push(button_node("f_iconpickbtn", "\xf0\x9f\x96\xbc \xe9\x80\x89\xe6\x8b\xa9\xe5\x9b\xbe\xe6\xa0\x87"));
        ch.push_back(icon_row);
        Json file_row = node("row"); file_row["spacing"] = Json::number(8);
        Json ff = input_node("f_iconfile", "", "", "\xe7\x82\xb9\xe5\x8f\xb3\xe4\xbe\xa7\xe6\x8c\x89\xe9\x92\xae\xe9\x80\x89\xe6\x9c\xac\xe5\x9c\xb0\xe5\x9b\xbe\xe7\x89\x87");
        ff["fill"] = Json::boolean(true);
        file_row["children"].push(ff);
        file_row["children"].push(button_node("f_iconpickfile", "\xf0\x9f\x96\xbc \xe9\x80\x89\xe6\x8b\xa9\xe5\x9b\xbe\xe7\x89\x87"));
        ch.push_back(file_row);
        std::vector<std::pair<std::string, std::string>> opts;
        for (const char* k : KINDS) opts.push_back({k, kind_label(k)});
        if (kind == "hotkey") opts.push_back({"hotkey", "快捷键"});
        ch.push_back(setting_row("\xe7\xb1\xbb\xe5\x9e\x8b", choice_node("f_kind", kind, opts)));
        ch.push_back(input_node("f_value", "\xe5\x86\x85\xe5\xae\xb9", value, "\xe7\xa8\x8b\xe5\xba\x8f\xe8\xb7\xaf\xe5\xbe\x84 / \xe6\x96\x87\xe4\xbb\xb6\xe5\xa4\xb9\xe8\xb7\xaf\xe5\xbe\x84 / http \xe7\xbd\x91\xe5\x9d\x80"));
        std::string token = new_id("f");
        form_state_[token] = jobj();
        form_state_[token]["mode"] = Json::string(mode);
        form_state_[token]["cat"] = Json::string(cat_id);
        form_state_[token]["item"] = item;
        Json body = node("column"); body["spacing"] = Json::number(12); body["children"] = jarr();
        for (const auto& c : ch) body["children"].push(c);
        Json a = jobj();
        a["id"] = Json::string(UI_FORM);
        a["title"] = Json::string(mode == "newitem" ? "\xe6\x96\xb0\xe5\xbb\xba\xe6\x9d\xa1\xe7\x9b\xae" : "\xe7\xbc\x96\xe8\xbe\x91\xe6\x9d\xa1\xe7\x9b\xae");
        a["body"] = body; a["width"] = Json::number(520); a["height"] = Json::number(560);
        a["resizable"] = Json::boolean(false); a["focus"] = Json::boolean(true);
        a["footer"] = two_buttons(token);
        host_->tool("ui_open", a);
    }

    void open_cat_form(const std::string& mode, const Json& cat) {
        std::string name = cat.is_object() && cat.find("name") ? cat["name"].as_string() : "";
        std::string icon = cat.is_object() && cat.find("icon") ? cat["icon"].as_string() : "";
        std::vector<Json> ch;
        ch.push_back(input_node("f_catname", "\xe5\x88\x86\xe7\xb1\xbb\xe5\x90\x8d\xe7\xa7\xb0", name, "\xe4\xbe\x8b\xe5\xa6\x82\xef\xbc\x9a\xe5\xb7\xa5\xe4\xbd\x9c / \xe5\xa8\xb1\xe4\xb9\x90"));
        Json row = node("row"); row["spacing"] = Json::number(8);
        Json fi = input_node("f_icon", "", icon, "\xe7\x82\xb9\xe5\x8f\xb3\xe4\xbe\xa7\xe6\x8c\x89\xe9\x92\xae\xe9\x80\x89\xe5\x9b\xbe\xe6\xa0\x87");
        fi["fill"] = Json::boolean(true);
        row["children"].push(fi);
        row["children"].push(button_node("f_iconpickbtn", "\xf0\x9f\x96\xbc \xe9\x80\x89\xe6\x8b\xa9\xe5\x9b\xbe\xe6\xa0\x87"));
        ch.push_back(row);
        Json row2 = node("row"); row2["spacing"] = Json::number(8);
        Json ff = input_node("f_iconfile", "", "", "\xe7\x82\xb9\xe5\x8f\xb3\xe4\xbe\xa7\xe6\x8c\x89\xe9\x92\xae\xe9\x80\x89\xe6\x9c\xac\xe5\x9c\xb0\xe5\x9b\xbe\xe7\x89\x87");
        ff["fill"] = Json::boolean(true);
        row2["children"].push(ff);
        row2["children"].push(button_node("f_iconpickfile", "\xf0\x9f\x96\xbc \xe9\x80\x89\xe6\x8b\xa9\xe5\x9b\xbe\xe7\x89\x87"));
        ch.push_back(row2);
        std::string token = new_id("f");
        form_state_[token] = jobj();
        form_state_[token]["mode"] = Json::string(mode);
        form_state_[token]["cat"] = Json::string(cat.is_object() && cat.find("id") ? cat["id"].as_string() : "");
        form_state_[token]["item"] = cat;
        Json body = node("column"); body["spacing"] = Json::number(12); body["children"] = jarr();
        for (const auto& c : ch) body["children"].push(c);
        Json a = jobj();
        a["id"] = Json::string(UI_FORM);
        a["title"] = Json::string(mode == "newcat" ? "\xe6\x96\xb0\xe5\xbb\xba\xe5\x88\x86\xe7\xb1\xbb" : "\xe7\xbc\x96\xe8\xbe\x91");
        a["body"] = body; a["width"] = Json::number(520); a["height"] = Json::number(520);
        a["resizable"] = Json::boolean(false); a["focus"] = Json::boolean(true);
        a["footer"] = two_buttons(token);
        host_->tool("ui_open", a);
    }

    void open_rename_form(const std::string& mode, const Json& ref) {
        std::string name = ref.is_object() && ref.find("name") ? ref["name"].as_string() : "";
        std::string token = new_id("f");
        form_state_[token] = jobj();
        form_state_[token]["mode"] = Json::string(mode);
        form_state_[token]["ref"] = ref;
        Json body = node("column"); body["spacing"] = Json::number(10); body["children"] = jarr();
        body["children"].push(input_node("rn_name", "\xe5\x90\x8d\xe7\xa7\xb0", name, "\xe8\xbe\x93\xe5\x85\xa5\xe6\x96\xb0\xe5\x90\x8d\xe7\xa7\xb0"));
        Json a = jobj();
        a["id"] = Json::string(UI_FORM);
        a["title"] = Json::string(mode == "renamecatlight" ? "\xe9\x87\x8d\xe5\x91\xbd\xe5\x90\x8d\xe6\x94\xb6\xe8\x97\x8f\xe5\xa4\xb9" : "\xe9\x87\x8d\xe5\x91\xbd\xe5\x90\x8d");
        a["body"] = body; a["width"] = Json::number(360); a["height"] = Json::number(150);
        a["resizable"] = Json::boolean(false);
        a["footer"] = two_buttons(token);
        host_->tool("ui_open", a);
    }

    void open_script_form(const std::string& mode, const Json& item, const std::string& cat_id = "") {
        std::string stype = item.is_object() && item.find("scriptType") ? item["scriptType"].as_string() : "CMD_K";
        std::string token = new_id("f");
        form_state_[token] = jobj();
        form_state_[token]["mode"] = Json::string(mode);
        form_state_[token]["cat"] = Json::string(cat_id);
        form_state_[token]["item"] = item;
        Json ta = node("textarea", "sc_content");
        ta["label"] = Json::string("\xe8\x84\x9a\xe6\x9c\xac\xe5\x86\x85\xe5\xae\xb9");
        ta["value"] = Json::string(item.is_object() && item.find("script") ? item["script"].as_string() : "");
        ta["mono"] = Json::boolean(true); ta["live"] = Json::boolean(true); ta["fill"] = Json::boolean(true);
        ta["placeholder"] = Json::string("\xe7\x9b\xb4\xe6\x8e\xa5\xe5\x86\x99\xe8\x84\x9a\xe6\x9c\xac\xe4\xbb\xa3\xe7\xa0\x81");
        Json second = node("column"); second["spacing"] = Json::number(8); second["children"] = jarr();
        std::vector<std::pair<std::string, std::string>> types;
        for (const auto& t : SCRIPT_TYPES) types.push_back({t.first, t.second});
        std::vector<std::pair<std::string, std::string>> encs;
        for (const auto& e : SCRIPT_ENCODINGS) encs.push_back({e.first, e.second});
        second["children"].push(setting_row("\xe8\x84\x9a\xe6\x9c\xac\xe7\xb1\xbb\xe5\x9e\x8b", choice_node("sc_type", stype, types, true)));
        second["children"].push(setting_row("\xe6\x96\x87\xe4\xbb\xb6\xe7\xbc\x96\xe7\xa0\x81", choice_node("sc_encoding", item.is_object() && item.find("encoding") ? item["encoding"].as_string() : "default", encs)));
        second["children"].push(input_node("sc_workdir", "\xe5\xb7\xa5\xe4\xbd\x9c\xe7\x9b\xae\xe5\xbd\x95", item.is_object() && item.find("workdir") ? item["workdir"].as_string() : "", "\xe7\x95\x99\xe7\xa9\xba\xe5\x88\x99\xe7\x94\xa8\xe6\xa1\x8c\xe9\x9d\xa2"));
        Json admin = node("checkbox", "sc_admin");
        admin["label"] = Json::string("\xe7\x94\xa8\xe7\xae\xa1\xe7\x90\x86\xe5\x91\x98\xe8\xba\xab\xe4\xbb\xbd\xe8\xbf\x90\xe8\xa1\x8c");
        admin["value"] = Json::boolean(item.is_object() && item.find("admin") ? as_bool(item["admin"]) : false);
        second["children"].push(admin);
        Json split = node("split");
        split["orientation"] = Json::string("vertical");
        split["ratio"] = Json::number(0.55); split["fill"] = Json::boolean(true);
        split["first"] = ta; split["second"] = second;
        Json right = node("column"); right["spacing"] = Json::number(8); right["children"] = jarr();
        Json img = node("image", "sc_icon_preview");
        img["source"] = Json::string(icon_pick_source(item.is_object() && item.find("icon") ? item["icon"].as_string() : "ph:terminal"));
        img["fit"] = Json::string("contain"); img["width"] = Json::number(96); img["height"] = Json::number(96);
        right["children"].push(img);
        right["children"].push(button_node("sc_iconpick", "\xe6\x9b\xb4\xe6\x8d\xa2\xe5\x9b\xbe\xe6\xa0\x87", "subtle"));
        Json sci = node("input", "sc_icon"); sci["value"] = Json::string(item.is_object() && item.find("icon") ? item["icon"].as_string() : "ph:terminal"); sci["live"] = Json::boolean(true); sci["visible"] = Json::boolean(false);
        right["children"].push(sci);
        right["children"].push(input_node("sc_name", "\xe6\xa0\x87\xe9\xa2\x98", item.is_object() && item.find("name") ? item["name"].as_string() : ""));
        right["children"].push(input_node("sc_desc", "\xe5\x8a\x9f\xe8\x83\xbd/\xe7\x94\xa8\xe9\x80\x94\xe8\xaf\xb4\xe6\x98\x8e", item.is_object() && item.find("desc") ? item["desc"].as_string() : ""));
        Json top = node("row"); top["spacing"] = Json::number(10); top["children"] = jarr();
        top["children"].push(split); top["children"].push(right);
        Json custom = node("section", "sc_custom");
        custom["title"] = Json::string("\xe8\x87\xaa\xe5\xae\x9a\xe4\xb9\x89\xe8\x84\x9a\xe6\x9c\xac\xe7\xb1\xbb\xe5\x9e\x8b");
        custom["note"] = Json::string("\xe4\xbb\x85\xe5\xbd\x93\xe8\x84\x9a\xe6\x9c\xac\xe7\xb1\xbb\xe5\x9e\x8b\xe9\x80\x89\xe3\x80\x8c\xe8\x87\xaa\xe5\xae\x9a\xe4\xb9\x89\xe6\x97\xb6\xe5\xa1\xab\xe5\x86\x99");
        custom["visible"] = Json::boolean(stype == "CUSTOM");
        custom["children"] = jarr();
        custom["children"].push(input_node("sc_ext", "\xe6\x89\xa9\xe5\xb1\x95\xe5\x90\x8d", item.is_object() && item.find("ext") ? item["ext"].as_string() : ".txt"));
        custom["children"].push(input_node("sc_runner", "\xe4\xbd\xbf\xe7\x94\xa8\xe6\x8c\x87\xe5\xae\x9a\xe8\xbd\xaf\xe4\xbb\xb6", item.is_object() && item.find("runner") ? item["runner"].as_string() : ""));
        custom["children"].push(input_node("sc_argtpl", "\xe5\x91\xbd\xe4\xbb\xa4\xe8\xa1\x8c\xe5\x8f\x82\xe6\x95\xb0\xe6\xa8\xa1\xe6\x9d\xbf\xef\xbc\x88%FILE%\xef\xbc\x89", item.is_object() && item.find("argTemplate") ? item["argTemplate"].as_string() : "%FILE%"));
        custom["children"].push(input_node("sc_params", "\xe8\x84\x9a\xe6\x9c\xac\xe5\x8f\x82\xe6\x95\xb0", item.is_object() && item.find("params") ? item["params"].as_string() : ""));
        Json body = node("column"); body["spacing"] = Json::number(8); body["children"] = jarr();
        body["children"].push(top); body["children"].push(custom);
        Json footer = footer_actions({
            button_node("sc_help", "\xe6\x9f\xa5\xe7\x9c\x8b\xe5\xb8\xae\xe5\x8a\xa9", "subtle"),
            button_node("form_save__" + token, "\xe4\xbf\x9d\xe5\xad\x98", "primary"),
            button_node("form_cancel__" + token, "\xe5\x8f\x96\xe6\xb6\x88", "subtle", true),
        });
        Json a = jobj();
        a["id"] = Json::string(UI_FORM);
        a["title"] = Json::string(mode == "edit_script" ? "\xe7\xbc\x96\xe8\xbe\x91\xe8\x84\x9a\xe6\x9c\xac" : "\xe6\x89\xa7\xe8\xa1\x8c\xe8\x84\x9a\xe6\x9c\xac");
        a["body"] = body; a["width"] = Json::number(560); a["height"] = Json::number(320);
        a["resizable"] = Json::boolean(true); a["focus"] = Json::boolean(true);
        a["scrollable"] = Json::boolean(true); a["padding"] = Json::number(10);
        a["footer"] = footer;
        host_->tool("ui_open", a);
    }

    void open_search_box(const Json& item) {
        std::string name = item.is_object() && item.find("name") ? item["name"].as_string() : "\xe6\x90\x9c\xe7\xb4\xa2";
        std::string template_ = item.is_object() && item.find("value") ? item["value"].as_string() : "";
        if (template_.empty()) return;
        std::string token = new_id("f");
        form_state_[token] = jobj();
        form_state_[token]["mode"] = Json::string("search");
        form_state_[token]["template"] = Json::string(template_);
        Json body = node("column"); body["spacing"] = Json::number(10); body["children"] = jarr();
        Json inp = input_node("sb_q", "\xe8\xaf\xb7\xe8\xbe\x93\xe5\x85\xa5\xe5\x86\x85\xe5\xae\xb9", "", "\xe8\xbe\x93\xe5\x85\xa5\xe5\x85\xb3\xe9\x94\xae\xe8\xaf\x8d\xe5\x90\x8e\xe6\x8c\x89 Enter \xe6\x90\x9c\xe7\xb4\xa2");
        body["children"].push(inp);
        body["children"].push(text_node("\xe6\x8f\x90\xe7\xa4\xba\xef\xbc\x9a\xe6\x8c\x89 Enter \xe5\x8d\xb3\xe5\x8f\xaf\xe5\xbf\xab\xe9\x80\x9f\xe7\xa1\xae\xe8\xae\xa4\xef\xbc\x8c\xe4\xb9\x9f\xe5\x8f\xaf\xe7\x82\xb9\xe4\xb8\x8b\xe6\x96\xb9\xe3\x80\x8c\xe7\xa1\xae\xe8\xae\xa4\xe3\x80\x8d"));
        Json a = jobj();
        a["id"] = Json::string(UI_FORM); a["title"] = Json::string(name); a["body"] = body;
        a["width"] = Json::number(480); a["height"] = Json::number(180);
        a["resizable"] = Json::boolean(false); a["focus"] = Json::boolean(true);
        a["footer"] = two_buttons(token, "\xe7\xa1\xae\xe8\xae\xa4");
        host_->tool("ui_open", a);
    }

    void open_settings_ui() {
        std::lock_guard<std::mutex> lk(settings_values_mutex_);
        Json s = current_settings();
        settings_values_.clear();
        settings_values_["s_gap"] = std::to_string(setting_int(s, "iconGap", 42, 42, 160));
        settings_values_["s_icon"] = std::to_string(setting_int(s, "iconSize", 46, 16, 96));
        settings_values_["s_name"] = std::to_string(setting_int(s, "nameSize", 25, 9, 32));
        settings_values_["s_corner"] = std::to_string(setting_int(s, "panelCorner", 22, 4, 160));
        settings_values_["s_alpha"] = std::to_string(alpha_pct(s, "panelAlpha", 75));
        settings_values_["s_tilealpha"] = std::to_string(alpha_pct(s, "tileAlpha", 92));
        // 以面板实时置顶状态为准：右键「置顶」切换后立即生效，
        // 不依赖宿主 settingsChanged 回推的 settings_ 快照，避免两处显示不同步。
        settings_values_["s_top"] = (launcher_ && launcher_->is_topmost()) ? "1" : "0";
        Json body = node("column"); body["spacing"] = Json::number(14); body["children"] = jarr();
        Json banner = node("banner"); banner["tone"] = Json::string("info");
        banner["title"] = Json::string("\xe6\x8f\x92\xe4\xbb\xb6\xe8\xae\xbe\xe7\xbd\xae");
        banner["text"] = Json::string("\xe8\xb0\x83\xe6\x95\xb4\xe5\x90\xaf\xe5\x8a\xa8\xe5\x99\xa8\xe7\x9a\x84\xe5\xa4\x96\xe8\xa7\x82\xe4\xb8\x8e\xe8\xb4\xb4\xe8\xbe\xb9\xe8\xa1\x8c\xe4\xb8\xba\xef\xbc\x8c\xe4\xbf\x9d\xe5\xad\x98\xe5\x90\x8e\xe7\xab\x8b\xe5\x8d\xb3\xe7\x94\x9f\xe6\x95\x88\xe3\x80\x82");
        body["children"].push(banner);
        body["children"].push(stepper_node("s_gap", "\xe5\x9b\xbe\xe6\xa0\x87\xe5\xae\xbd\xe5\xba\xa6", setting_int(s, "iconGap", 42, 42, 160)));
        body["children"].push(stepper_node("s_icon", "\xe5\x9b\xbe\xe6\xa0\x87\xe9\xab\x98\xe5\xba\xa6", setting_int(s, "iconSize", 46, 16, 96)));
        body["children"].push(stepper_node("s_name", "\xe5\xad\x97\xe4\xbd\x93\xe5\xa4\xa7\xe5\xb0\x8f", setting_int(s, "nameSize", 25, 9, 32)));
        body["children"].push(stepper_node("s_corner", "\xe9\x9d\xa2\xe6\x9d\xbf\xe5\x9c\x86\xe8\xa7\x92", setting_int(s, "panelCorner", 22, 4, 160)));
        body["children"].push(setting_row("\xe9\x9d\xa2\xe6\x9d\xbf\xe7\xbd\xae\xe9\xa1\xb6", choice_node("s_top", settings_values_["s_top"], {{"0", "\xe5\x85\xb3\xe9\x97\xad"}, {"1", "\xe5\xbc\x80\xe5\x90\xaf"}})));
        body["children"].push(slider_node("s_alpha", "\xe9\x9d\xa2\xe6\x9d\xbf\xe9\x80\x8f\xe6\x98\x8e\xe5\xba\xa6", alpha_pct(s, "panelAlpha", 75), 0, 100, "%"));
        body["children"].push(slider_node("s_tilealpha", "\xe7\xa3\x81\xe8\xb4\xb4\xe8\x83\x8c\xe6\x99\xaf\xe9\x80\x8f\xe6\x98\x8e\xe5\xba\xa6", alpha_pct(s, "tileAlpha", 92), 0, 100, "%"));
        Json a = jobj();
        a["id"] = Json::string(UI_SETTINGS);
        a["title"] = Json::string("\xe6\x8f\x92\xe4\xbb\xb6\xe8\xae\xbe\xe7\xbd\xae");
        a["body"] = body; a["width"] = Json::number(460); a["height"] = Json::number(700);
        a["resizable"] = Json::boolean(false); a["focus"] = Json::boolean(true);
        a["alwaysOnTop"] = Json::boolean(true); a["activate"] = Json::boolean(true);
        Json footer = footer_actions({
            button_node("settings_save", "\xe4\xbf\x9d\xe5\xad\x98", "primary"),
            button_node("", "\xe5\x8f\x96\xe6\xb6\x88", "subtle", true),
        });
        a["footer"] = footer;
        if (launcher_) launcher_->set_settings_open(true);
        host_->tool("ui_open", a);
        // 宿主首次 ui_open 偶尔未把 alwaysOnTop / 图钉应用到位；窗口建好后补一次
        // 与点加减同构的 ui_update 刷新，确保置顶标记和层级第一次就生效。
        Json refresh = Json::object();
        for (const auto& kv : settings_values_) refresh[kv.first] = Json::string(kv.second);
        refresh["alwaysOnTop"] = Json::boolean(true);
        refresh["activate"] = Json::boolean(true);
        std::thread([this, refresh]() {
            std::this_thread::sleep_for(std::chrono::milliseconds(160));
            if (launcher_ && !launcher_->is_settings_open()) return;
            host_->ui_update(UI_SETTINGS, refresh);
        }).detach();
    }

    void open_manage() {
        Json d = store_->load_data();
        Json tabs = jarr();
        if (d.find("categories") && d["categories"].is_array()) {
            for (const auto& c : d["categories"].arr) {
                if (!c.is_object()) continue;
                std::string cid = c.find("id") ? c["id"].as_string() : "";
                Json grid = node("row", "grid__" + cid);
                grid["wrap"] = Json::boolean(true); grid["spacing"] = Json::number(12); grid["padding"] = Json::number(4);
                grid["children"] = jarr();
                if (c.find("items") && c["items"].is_array()) {
                    for (const auto& it : c["items"].arr) {
                        if (!it.is_object()) continue;
                        std::string iid = it.find("id") ? it["id"].as_string() : "";
                        std::string nm = it.find("name") && !it["name"].as_string().empty() ? it["name"].as_string() : "(\xe6\x9c\xaa\xe5\x91\xbd\xe5\x90\x8d)";
                        std::string k = it.find("kind") ? it["kind"].as_string() : "app";
                        std::string val = it.find("value") ? it["value"].as_string() : "";
                        Json card = node("card");
                        card["title"] = Json::string(nm);
                        card["subtitle"] = Json::string(kind_label(k) + " \xc2\xb7 " + val.substr(0, 60));
                        card["children"] = jarr();
                        card["children"].push(button_node("edit__" + iid, "\xe7\xbc\x96\xe8\xbe\x91", "subtle"));
                        card["children"].push(button_node("del__" + iid, "\xe5\x88\xa0\xe9\x99\xa4", "danger"));
                        grid["children"].push(card);
                    }
                }
                if (!grid["children"].is_array() || grid["children"].arr.empty()) {
                    Json empty = node("empty");
                    empty["text"] = Json::string("\xe8\xbf\x99\xe4\xb8\x80\xe5\x88\x86\xe7\xb1\xbb\xe8\xbf\x98\xe6\xb2\xa1\xe6\x9c\x89\xe6\x9d\xa1\xe7\x9b\xae\xef\xbc\x8c\xe7\x82\xb9\xe4\xb8\x8b\xe6\x96\xb9\xe3\x80\x8c\xe6\x96\xb0\xe5\xbb\xba\xe6\x9d\xa1\xe7\x9b\xae\xe3\x80\x8d\xe6\xb7\xbb\xe5\x8a\xa0\xe3\x80\x82");
                    grid["children"].push(empty);
                }
                Json manage = node("row"); manage["spacing"] = Json::number(8); manage["children"] = jarr();
                manage["children"].push(button_node("newitem__" + cid, "\xef\xbc\x8b \xe6\x96\xb0\xe5\xbb\xba\xe6\x9d\xa1\xe7\x9b\xae", "primary"));
                manage["children"].push(button_node("rcat__" + cid, "\xe9\x87\x8d\xe5\x91\xbd\xe5\x90\x8d\xe5\x88\x86\xe7\xb1\xbb", "subtle"));
                manage["children"].push(button_node("delcat__" + cid, "\xe5\x88\xa0\xe9\x99\xa4\xe5\x88\x86\xe7\xb1\xbb", "danger"));
                Json b = node("column"); b["spacing"] = Json::number(12); b["children"] = jarr();
                b["children"].push(grid); b["children"].push(manage);
                Json t = jobj();
                t["id"] = Json::string(cid);
                t["title"] = Json::string(c.find("name") ? c["name"].as_string() : "\xe5\x88\x86\xe7\xb1\xbb");
                t["body"] = b;
                tabs.push(t);
            }
        }
        Json body = node("column"); body["spacing"] = Json::number(14); body["children"] = jarr();
        Json banner = node("banner"); banner["tone"] = Json::string("info");
        banner["title"] = Json::string("\xe7\xae\xa1\xe7\x90\x86\xe6\x8d\xb7\xe5\xbe\x84");
        banner["text"] = Json::string("\xe8\xbf\x99\xe9\x87\x8c\xe6\x95\xb4\xe7\x90\x86\xe6\x9d\xa1\xe7\x9b\xae\xe4\xb8\x8e\xe5\x88\x86\xe7\xb1\xbb\xe3\x80\x82\xe5\x90\xaf\xe5\x8a\xa8\xe5\x99\xa8\xe4\xb8\x8a\xe5\x8f\xb3\xe9\x94\xae\xe5\x8f\xaf\xe6\xb7\xbb\xe5\x8a\xa0/\xe7\xbd\xae\xe9\xa1\xb6/\xe8\xb4\xb4\xe8\xbe\xb9\xef\xbc\x9b\xe5\x8d\x95\xe5\x87\xbb\xe7\xa3\x81\xe8\xb4\xb4\xe7\x9b\xb4\xe6\x8e\xa5\xe6\x89\x93\xe5\xbc\x80\xe3\x80\x82");
        body["children"].push(banner);
        Json tc = node("tabs", "cats");
        tc["tabs"] = tabs;
        tc["current"] = Json::string(d.find("current") ? d["current"].as_string() : "");
        body["children"].push(tc);
        Json a = jobj();
        a["id"] = Json::string(UI_MANAGE); a["title"] = Json::string("\xe7\xae\xa1\xe7\x90\x86\xe6\x8d\xb7\xe5\xbe\x84");
        a["body"] = body; a["width"] = Json::number(680); a["height"] = Json::number(560);
        a["alwaysOnTop"] = Json::boolean(true); a["activate"] = Json::boolean(true);
        host_->tool("ui_open", a);
    }

    void add_action(const std::string& cat_id = "") {
        std::vector<Json> ch;
        ch.push_back(input_node("aa_name", "\xe5\x90\x8d\xe7\xa7\xb0", "", "\xe7\xa3\x81\xe8\xb4\xb4\xe4\xb8\x8a\xe6\x98\xbe\xe7\xa4\xba\xe7\x9a\x84\xe5\x90\x8d\xe5\xad\x97"));
        ch.push_back(input_node("aa_cmd", "\xe7\xa8\x8b\xe5\xba\x8f\xe8\xb7\xaf\xe5\xbe\x84", "", "\xe7\x82\xb9\xe4\xb8\x8b\xe9\x9d\xa2\xe7\x9a\x84\xe6\x8c\x89\xe9\x92\xae\xe9\x80\x89\xe6\x8b\xa9\xe7\xa8\x8b\xe5\xba\x8f"));
        ch.push_back(button_node("aa_pick", "\xe9\x80\x89\xe6\x8b\xa9\xe7\xa8\x8b\xe5\xba\x8f\xe2\x80\xa6"));
        ch.push_back(text_node("\xe9\x80\x89\xe6\x8b\xa9\xe7\x94\xb5\xe8\x84\x91\xe9\x87\x8c\xe7\x9a\x84\xe7\xa8\x8b\xe5\xba\x8f\xef\xbc\x8c\xe9\x80\x89\xe4\xb8\xad\xe5\x90\x8e\xe8\x87\xaa\xe5\x8a\xa8\xe5\xa1\xab\xe5\xa5\xbd\xe5\x90\x8d\xe7\xa7\xb0\xe5\x92\x8c\xe8\xb7\xaf\xe5\xbe\x84\xe3\x80\x82"));
        std::string token = new_id("f");
        form_state_[token] = jobj(); form_state_[token]["mode"] = Json::string("add_action");
        form_state_[token]["cat"] = Json::string(cat_id);
        Json body = node("column"); body["spacing"] = Json::number(12); body["children"] = jarr();
        for (const auto& c : ch) body["children"].push(c);
        Json a = jobj();
        a["id"] = Json::string(UI_FORM); a["title"] = Json::string("\xe8\xbf\x90\xe8\xa1\x8c\xe7\xa8\x8b\xe5\xba\x8f");
        a["body"] = body; a["width"] = Json::number(520); a["height"] = Json::number(340);
        a["resizable"] = Json::boolean(false); a["focus"] = Json::boolean(true);
        a["footer"] = two_buttons(token);
        host_->tool("ui_open", a);
    }

    void add_search(const std::string& cat_id = "") {
        std::vector<std::pair<std::string, std::string>> opts;
        for (const auto& p : SEARCH_PRESETS) opts.push_back({std::get<0>(p), std::get<1>(p)});
        std::vector<Json> ch;
        ch.push_back(setting_row("\xe5\xb8\xb8\xe7\x94\xa8\xe5\xbc\x95\xe6\x93\x8e", choice_node("as_preset", "bilibili", opts, true)));
        ch.push_back(input_node("as_name", "\xe5\x90\x8d\xe7\xa7\xb0", "\xe6\x90\x9c\xe5\x93\x94\xe9\x87\x8c"));
        ch.push_back(input_node("as_url", "\xe6\x90\x9c\xe7\xb4\xa2\xe7\xbd\x91\xe5\x9d\x80", std::get<2>(SEARCH_PRESETS[0]), "\xe7\xbd\x91\xe5\x9d\x80\xe9\x87\x8c\xe7\x94\xa8 {q} \xe4\xbb\xa3\xe8\xa1\xa8\xe5\x85\xb3\xe9\x94\xae\xe8\xaf\x8d"));
        ch.push_back(text_node("\xe8\xaf\xb4\xe6\x98\x8e\xef\xbc\x9a{q} \xe6\x98\xaf\xe5\x85\xb3\xe9\x94\xae\xe8\xaf\x8d\xe5\x8d\xa0\xe4\xbd\x8d\xe7\xac\xa6\xe3\x80\x82\xe7\x82\xb9\xe5\x87\xbb\xe7\xa3\x81\xe8\xb4\xb4\xe5\x90\x8e\xe8\xbe\x93\xe5\x85\xa5\xe5\x85\xb3\xe9\x94\xae\xe8\xaf\x8d\xef\xbc\x8c\xe6\x8c\x89 Enter \xe5\x8d\xb3\xe5\x8f\xaf\xe6\x90\x9c\xe7\xb4\xa2\xe3\x80\x82"));
        std::string token = new_id("f");
        form_state_[token] = jobj(); form_state_[token]["mode"] = Json::string("add_search");
        form_state_[token]["cat"] = Json::string(cat_id);
        Json body = node("column"); body["spacing"] = Json::number(12); body["children"] = jarr();
        for (const auto& c : ch) body["children"].push(c);
        Json a = jobj();
        a["id"] = Json::string(UI_FORM); a["title"] = Json::string("\xe6\xb7\xbb\xe5\x8a\xa0\xe7\xbd\x91\xe5\x9d\x80\xe6\x90\x9c\xe7\xb4\xa2");
        a["body"] = body; a["width"] = Json::number(520); a["height"] = Json::number(400);
        a["resizable"] = Json::boolean(false); a["focus"] = Json::boolean(true);
        a["footer"] = two_buttons(token);
        host_->tool("ui_open", a);
    }

    void add_shortcut(const std::string& cat_id = "") {
        // 录制在独立线程运行：不阻塞 RPC serve 线程，且用全局 GetAsyncKeyState
        // 边沿检测，不依赖录制窗口的键盘焦点。
        std::thread([this, cat_id]() { record_shortcut_thread(cat_id); }).detach();
    }

    void record_shortcut_thread(const std::string& cat_id) {
        static std::atomic<bool> busy{false};
        if (busy.exchange(true)) return;
        struct BusyGuard { std::atomic<bool>& b; ~BusyGuard() { b = false; } } guard{busy};

        std::wstring combo = record_hotkey_combo();
        if (combo.empty()) return;

        Json it = jobj();
        it["name"] = Json::string(wide_to_utf8(combo));
        it["kind"] = Json::string("hotkey");
        it["value"] = Json::string(wide_to_utf8(combo));
        it["icon"] = Json::string("ph:terminal");
        append_items(*store_, {it}, cat_id);
        reload_ui();
        notice("\xe5\xb7\xb2\xe6\xb7\xbb\xe5\x8a\xa0\xe5\xbf\xab\xe6\x8d\xb7\xe9\x94\xae\xe7\xa3\x81\xe8\xb4\xb4\xef\xbc\x9a" + wide_to_utf8(combo));
    }

    static std::wstring record_hotkey_combo() {
        HotkeyRecState st;
        HDC dc = GetDC(nullptr);
        int sys_dpi = dc ? GetDeviceCaps(dc, LOGPIXELSX) : 96;
        if (dc) ReleaseDC(nullptr, dc);
        st.scale = sys_dpi > 0 ? sys_dpi / 96.0 : 1.0;
        int W = (int)std::lround(360 * st.scale), H = (int)std::lround(150 * st.scale);
        Rect mon, work;
        int x = 100, y = 100;
        if (work_area_point(0, 0, mon, work)) {
            x = (work.l + work.r - W) / 2;
            y = (work.t + work.b - H) / 2;
        }
        st.deadline = GetTickCount() + 15000;
        st.scan_vks = hotkey_scan_vks();
        for (int vk : st.scan_vks) st.prev.push_back(hotkey_down(vk) ? 1 : 0);

        WNDCLASSW wc; ZeroMemory(&wc, sizeof(wc));
        wc.lpfnWndProc = &HotkeyRecState::wndproc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
        wc.lpszClassName = L"LankeRecordHotkeyWin";
        if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return L"";

        HWND hwnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_TOPMOST,
            wc.lpszClassName, utf8_to_wide("\xe5\xbd\x95\xe5\x88\xb6\xe5\xbf\xab\xe6\x8d\xb7\xe9\x94\xae").c_str(),
            WS_POPUP, x, y, W, H, nullptr, nullptr, wc.hInstance, &st);
        if (!hwnd) return L"";
        st.hwnd = hwnd;
        int r = std::max(4, (int)std::lround(8 * st.scale));
        HRGN hrgn = CreateRoundRectRgn(0, 0, W + 1, H + 1, r, r);
        if (hrgn) { SetWindowRgn(hwnd, hrgn, TRUE); DeleteObject(hrgn); }
        SetLayeredWindowAttributes(hwnd, 0, 255, LWA_ALPHA);
        st.font_title = CreateFontW(-(int)std::lround(12.5 * st.scale), 0, 0, 0, 400, 0, 0, 0,
            DEFAULT_CHARSET, 0, 0, 0, 0, L"Microsoft YaHei UI");
        st.font_big = CreateFontW(-(int)std::lround(12.5 * st.scale), 0, 0, 0, 500, 0, 0, 0,
            DEFAULT_CHARSET, 0, 0, 0, 0, L"Microsoft YaHei UI");
        ShowWindow(hwnd, SW_SHOW);
        SetTimer(hwnd, 1, 30, nullptr);

        MSG msg;
        while (!st.done && GetMessageW(&msg, nullptr, 0, 0) > 0) {
            if (msg.message == WM_QUIT) break;
            DispatchMessageW(&msg);
        }
        KillTimer(hwnd, 1);
        DestroyWindow(hwnd);
        if (st.font_title) DeleteObject(st.font_title);
        if (st.font_big) DeleteObject(st.font_big);
        return st.combo;
    }

    void drop_files(const std::vector<std::wstring>& paths) {
        std::vector<Json> fields;
        for (const auto& raw : paths) {
            std::wstring p = raw;
            size_t a = p.find_first_not_of(L" \t\"");
            size_t b = p.find_last_not_of(L" \t\"");
            if (a == std::wstring::npos) continue;
            p = p.substr(a, b - a + 1);
            DWORD attr = GetFileAttributesW(p.c_str());
            if (attr == INVALID_FILE_ATTRIBUTES) continue;
            bool is_dir = (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
            size_t slash = p.find_last_of(L"\\/");
            std::wstring name = (slash == std::wstring::npos) ? p : p.substr(slash + 1);
            if (name.empty()) name = p;
            Json it = jobj();
            it["name"] = Json::string(wide_to_utf8(name));
            it["kind"] = Json::string(is_dir ? "folder" : "app");
            it["value"] = Json::string(wide_to_utf8(p));
            it["icon"] = Json::string(is_dir ? "ph:folder" : "");
            it["iconPath"] = Json::string(wide_to_utf8(p));
            fields.push_back(it);
        }
        if (fields.empty()) return;
        append_items(*store_, fields, target_cat());
        reload_ui();
        notice("\xe5\xb7\xb2\xe6\x8b\x96\xe5\x85\xa5 " + std::to_string(fields.size()) + " \xe9\xa1\xb9");
    }

    void drop_shell(const std::vector<Json>& items) {
        std::vector<Json> fields;
        for (const auto& raw : items) {
            if (!raw.is_object()) continue;
            std::string name = ui_str(raw, "name");
            std::string parsing = ui_str(raw, "value");
            if (parsing.empty()) parsing = ui_str(raw, "shellParsing");
            if (name.empty() || parsing.empty()) continue;
            Json it = jobj();
            it["name"] = Json::string(name);
            it["kind"] = Json::string("shell");
            it["value"] = Json::string(parsing);
            it["icon"] = Json::string(raw.find("icon") ? raw["icon"].as_string() : "ph:folder");
            it["iconPath"] = Json::string(raw.find("iconPath") ? raw["iconPath"].as_string() : parsing);
            it["shellParsing"] = Json::string(parsing);
            fields.push_back(it);
        }
        if (fields.empty()) return;
        append_items(*store_, fields, target_cat());
        reload_ui();
        notice("\xe5\xb7\xb2\xe6\x8b\x96\xe5\x85\xa5 " + std::to_string(fields.size()) + " \xe9\xa1\xb9");
    }

    Json current_settings() const {
        std::lock_guard<std::mutex> lk(settings_mu_);
        return settings_;
    }
    void set_settings(const Json& s) {
        {
            std::lock_guard<std::mutex> lk(settings_mu_);
            settings_ = s;
        }
        // 设置窗已经打开时，右键「置顶」等外部改动要立刻推到窗口上，
        // 否则窗口还停在打开那一刻的旧值，点「保存」会把旧值写回去。
        Json u = Json::object();
        bool push = false;
        if (launcher_ && launcher_->is_settings_open()) {
            std::lock_guard<std::mutex> lk(settings_values_mutex_);
            std::string want_top = launcher_->is_topmost() ? "1" : "0";
            auto it = settings_values_.find("s_top");
            if (it != settings_values_.end() && it->second != want_top) {
                it->second = want_top;
                u["s_top"] = Json::string(want_top);
                push = true;
            }
        }
        if (push) host_->ui_update(UI_SETTINGS, u);
    }
    void set_publish_settings(std::function<void(const Json&)> fn) { publish_settings_ = std::move(fn); }
    void set_plugin_dir(const std::wstring& d) { plugin_dir_ = d; }

private:
    RpcHost* host_;
    Store* store_;
    Launcher* launcher_;
    mutable std::mutex settings_mu_;
    Json settings_;
    std::function<void(const Json&)> publish_settings_;
    std::wstring plugin_dir_;
    std::map<std::string, Json> form_state_;
    std::mutex settings_values_mutex_;
    std::map<std::string, std::string> settings_values_;
    // 宿主 click 的 values 快照可能不带 ui_update 的新值；选择器/文件框在后台线程
    // 写好表单后，用这份缓存兜底，保证点「保存」时落盘的是刚选的图标/路径。
    std::mutex pending_mutex_;
    std::map<std::string, std::string> pending_fields_;

    void apply_pending(Json& values) {
        std::lock_guard<std::mutex> lk(pending_mutex_);
        for (const auto& kv : pending_fields_) values[kv.first] = Json::string(kv.second);
    }
    void clear_pending() {
        std::lock_guard<std::mutex> lk(pending_mutex_);
        pending_fields_.clear();
    }

    void preview_setting(const std::string& id, int val) {
        if (!launcher_) return;
        Json s = current_settings();
        if (id == "s_gap") launcher_->set_style(val, setting_int(s, "iconSize", 46, 16, 96), setting_int(s, "nameSize", 25, 9, 32));
        else if (id == "s_icon") launcher_->set_style(setting_int(s, "iconGap", 42, 42, 160), val, setting_int(s, "nameSize", 25, 9, 32));
        else if (id == "s_name") launcher_->set_style(setting_int(s, "iconGap", 42, 42, 160), setting_int(s, "iconSize", 46, 16, 96), val);
        else if (id == "s_tilealpha") launcher_->set_tile_alpha(val);
        else if (id == "s_corner") launcher_->set_corner(val);
        else if (id == "s_alpha") launcher_->set_alpha((double)val);
    }
    void revert_preview() {
        if (!launcher_) return;
        Json s = current_settings();
        launcher_->set_style(setting_int(s, "iconGap", 42, 42, 160),
                             setting_int(s, "iconSize", 46, 16, 96),
                             setting_int(s, "nameSize", 25, 9, 32));
        launcher_->set_alpha((double)alpha_pct(s, "panelAlpha", 75));
        launcher_->set_tile_alpha(alpha_pct(s, "tileAlpha", 92));
        launcher_->set_corner(setting_int(s, "panelCorner", 22, 4, 160));
    }

    void handle_click(const std::string& cid, const Json& values) {
        if (cid.empty()) return;
        static const std::map<std::string, std::pair<int, int>> STEPPERS = {
            {"s_gap", {42, 160}}, {"s_icon", {16, 96}}, {"s_name", {9, 32}}, {"s_corner", {4, 160}},
        };
        if (cid.size() > 4 && (cid.substr(cid.size() - 4) == "_dec" || cid.substr(cid.size() - 4) == "_inc")) {
            std::string base = cid.substr(0, cid.size() - 4);
            auto it = STEPPERS.find(base);
            if (it != STEPPERS.end()) {
                int step = (base == "s_name") ? 1 : 3;
                int cur = 0;
                {
                    std::lock_guard<std::mutex> lk(settings_values_mutex_);
                    auto sv = settings_values_.find(base);
                    if (sv != settings_values_.end()) { try { cur = std::stoi(sv->second); } catch (...) {} }
                }
                if (cur == 0) cur = ui_int(values, base, 0);
                Json s = current_settings();
                if (cur <= 0) cur = (base == "s_gap") ? setting_int(s, "iconGap", 42, 42, 160)
                                 : (base == "s_icon") ? setting_int(s, "iconSize", 46, 16, 96)
                                 : (base == "s_corner") ? setting_int(s, "panelCorner", 22, 4, 160)
                                 : setting_int(s, "nameSize", 25, 9, 32);
                cur += (cid.substr(cid.size() - 4) == "_inc") ? step : -step;
                cur = std::max(it->second.first, std::min(it->second.second, cur));
                {
                    std::lock_guard<std::mutex> lk(settings_values_mutex_);
                    settings_values_[base] = std::to_string(cur);
                }
                Json u = jobj(); u[base] = Json::string(std::to_string(cur));
                host_->ui_update(UI_SETTINGS, u);
                preview_setting(base, cur);
                return;
            }
        }
        if (cid == "settings_save") {
            Json merged = values.is_object() ? values : Json::object();
            {
                std::lock_guard<std::mutex> lk(settings_values_mutex_);
                for (const auto& kv : settings_values_) merged[kv.first] = Json::string(kv.second);
            }
            save_settings_ui(merged);
            return;
        }
        if (cid == "refresh") { reload_ui(); return; }
        if (cid == "newcat") { open_cat_form("newcat", Json()); return; }
        if (cid == "sc_help") { open_script_help(); return; }
        if (cid == "f_iconpickbtn" || cid == "sc_iconpick") {
            std::string field = (cid == "sc_iconpick") ? "sc_icon" : "f_icon";
            std::string cur = ui_str(values, field);
            // 与 Python 版一致：模态选择器放后台线程，宿主 ui/event 回调立刻返回；
            // 否则宿主还在等回调时会忽略/延迟 ui_update，导致换图标点了保存却不生效。
            std::thread([this, field, cur]() {
                std::string picked = pick_icon_native(*store_, plugin_dir_, cur);
                if (picked.empty()) return;
                {
                    std::lock_guard<std::mutex> lk(pending_mutex_);
                    pending_fields_[field] = picked;
                }
                Json u = jobj();
                u[field] = Json::string(picked);
                if (field == "sc_icon") {
                    Json patch = jobj();
                    patch["sc_icon_preview"] = jobj();
                    patch["sc_icon_preview"]["source"] = Json::string(icon_pick_source(picked));
                    u["patch"] = patch;
                }
                Json r = host_->ui_update(UI_FORM, u);
                RpcHost::debug("[cpp-ui] iconpick field=" + field + " update=" + r.stringify());
            }).detach();
            return;
        }
        if (cid == "f_iconpickfile") {
            std::thread([this]() {
                std::wstring path = pick_file_dialog(L"选择图片",
                    L"图片 (*.png;*.jpg;*.jpeg;*.gif;*.bmp;*.ico)\0*.png;*.jpg;*.jpeg;*.gif;*.bmp;*.ico\0所有文件\0*.*\0\0");
                if (path.empty()) return;
                std::wstring saved = archive_local_icon(path);
                std::wstring use = saved.empty() ? path : saved;
                std::string p = wide_to_utf8(use), icon = "img:" + p;
                {
                    std::lock_guard<std::mutex> lk(pending_mutex_);
                    pending_fields_["f_iconfile"] = p;
                    pending_fields_["f_icon"] = icon;
                }
                Json u = jobj();
                u["f_iconfile"] = Json::string(p);
                u["f_icon"] = Json::string(icon);
                host_->ui_update(UI_FORM, u);
            }).detach();
            return;
        }
        if (cid == "aa_pick") {
            std::thread([this]() {
            std::wstring ud = desktop_path();
            std::wstring pub = join_path(utf8_to_wide(getenv("PUBLIC") ? getenv("PUBLIC") : "C:\\Users\\Public"), L"Desktop");
            static const wchar_t* exts[] = {L".lnk", L".exe", L".bat", L".cmd", L".com", L".msi", L".scr", L".pif"};
            auto count = [&](const std::wstring& d) {
                int c = 0;
                WIN32_FIND_DATAW fd;
                HANDLE h = FindFirstFileW(join_path(d, L"*").c_str(), &fd);
                if (h == INVALID_HANDLE_VALUE) return -1;
                do {
                    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                    std::wstring n = fd.cFileName;
                    std::transform(n.begin(), n.end(), n.begin(), ::towlower);
                    for (const wchar_t* e : exts) if (n.size() >= wcslen(e) && n.compare(n.size() - wcslen(e), wcslen(e), e) == 0) { ++c; break; }
                } while (FindNextFileW(h, &fd));
                FindClose(h);
                return c;
            };
            int uc = count(ud), pc = count(pub);
            std::wstring initial = (pc > uc) ? pub : ud;
            std::wstring prefill;
            WIN32_FIND_DATAW fd;
            HANDLE h = FindFirstFileW(join_path(initial, L"*").c_str(), &fd);
            if (h != INVALID_HANDLE_VALUE) {
                do {
                    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                    std::wstring n = fd.cFileName;
                    std::transform(n.begin(), n.end(), n.begin(), ::towlower);
                    for (const wchar_t* e : exts)
                        if (n.size() >= wcslen(e) && n.compare(n.size() - wcslen(e), wcslen(e), e) == 0) { prefill = join_path(initial, fd.cFileName); break; }
                    if (!prefill.empty()) break;
                } while (FindNextFileW(h, &fd));
                FindClose(h);
            }
            std::wstring path = pick_file_dialog(L"选择程序",
                L"程序 (*.exe;*.bat;*.cmd;*.com;*.msi;*.scr;*.pif;*.lnk)\0*.exe;*.bat;*.cmd;*.com;*.msi;*.scr;*.pif;*.lnk\0快捷方式 (*.lnk)\0*.lnk\0所有文件\0*.*\0\0",
                initial, prefill);
            if (!path.empty()) {
                size_t slash = path.find_last_of(L"\\/");
                std::wstring nm = (slash == std::wstring::npos) ? path : path.substr(slash + 1);
                size_t dot = nm.find_last_of(L'.');
                if (dot != std::wstring::npos) nm = nm.substr(0, dot);
                Json u = jobj();
                u["aa_cmd"] = Json::string(wide_to_utf8(path));
                u["aa_name"] = Json::string(wide_to_utf8(nm));
                {
                    std::lock_guard<std::mutex> lk(pending_mutex_);
                    pending_fields_["aa_cmd"] = wide_to_utf8(path);
                    pending_fields_["aa_name"] = wide_to_utf8(nm);
                }
                host_->ui_update(UI_FORM, u);
            }
            }).detach();
            return;
        }
        if (cid.find("form_save__") == 0) {
            std::string token = cid.substr(11);
            auto it = form_state_.find(token);
            if (it == form_state_.end()) return;
            Json st = it->second;
            form_state_.erase(it);
            Json vals = values.is_object() ? values : Json::object();
            apply_pending(vals);
            save_form(st, vals);
            clear_pending();
            host_->ui_close(UI_FORM);
            reload_ui();
            return;
        }
        if (cid.find("form_cancel__") == 0) {
            form_state_.erase(cid.substr(13));
            clear_pending();
            return;
        }
        Json d = store_->load_data();
        if (cid.find("edit__") == 0) {
            Json item;
            if (find_item(d, cid.substr(6), nullptr, &item)) open_item_form("edititem", "", item);
        } else if (cid.find("del__") == 0) {
            delete_item_by_id(*store_, cid.substr(5));
            reload_ui();
        } else if (cid.find("newitem__") == 0) {
            open_item_form("newitem", cid.substr(9), Json());
        } else if (cid.find("rcat__") == 0) {
            std::string target = cid.substr(6);
            for (const auto& c : d["categories"].arr)
                if (c.is_object() && c.find("id") && c["id"].as_string() == target) { open_cat_form("renamecat", c); break; }
        } else if (cid.find("delcat__") == 0) {
            std::string target = cid.substr(8);
            if (d["categories"].arr.size() <= 1) { notice("\xe8\x87\xb3\xe5\xb0\x91\xe4\xbf\x9d\xe7\x95\x99\xe4\xb8\x80\xe4\xb8\xaa\xe5\x88\x86\xe7\xb1\xbb", "warn"); return; }
            delete_category_by_id(*store_, target);
            reload_ui();
        }
    }

    void save_settings_ui(const Json& values) {
        Json s = current_settings();
        int gap = std::max(42, std::min(160, ui_int(values, "s_gap", setting_int(s, "iconGap", 42, 42, 160))));
        int icon = std::max(16, std::min(96, ui_int(values, "s_icon", setting_int(s, "iconSize", 46, 16, 96))));
        int name = std::max(9, std::min(32, ui_int(values, "s_name", setting_int(s, "nameSize", 25, 9, 32))));
        int alpha = std::max(0, std::min(100, ui_int(values, "s_alpha", alpha_pct(s, "panelAlpha", 75))));
        int tilealpha = std::max(0, std::min(100, ui_int(values, "s_tilealpha", alpha_pct(s, "tileAlpha", 92))));
        int corner = std::max(4, std::min(160, ui_int(values, "s_corner", setting_int(s, "panelCorner", 22, 4, 160))));
        Json style = jobj();
        style["iconGap"] = Json::number(gap);
        style["iconSize"] = Json::number(icon);
        style["nameSize"] = Json::number(name);
        style["panelAlpha"] = Json::number(alpha);
        style["tileAlpha"] = Json::number(tilealpha);
        style["panelCorner"] = Json::number(corner);
        std::string top_fallback;
        {
            std::lock_guard<std::mutex> lk(settings_values_mutex_);
            top_fallback = settings_values_.count("s_top") ? settings_values_["s_top"] : "1";
        }
        Json upd = style;
        // s_top 始终以 settings_values_ 为准：外部右键切换会实时刷新它，
        // 宿主 click 的 values 快照可能仍带着打开窗口那一刻的旧值。
        upd["alwaysOnTop"] = Json::boolean(top_fallback == "1");
        if (publish_settings_) publish_settings_(upd);
        else host_->update_settings(upd);
        host_->ui_close(UI_SETTINGS);
        if (launcher_) launcher_->set_settings_open(false);
    }

    void save_form(const Json& st, const Json& values) {
        std::string mode = st.is_object() && st.find("mode") ? st["mode"].as_string() : "";
        if (mode == "search") {
            std::string q = ui_str(values, "sb_q");
            // 与 Python 版 str(values.get("sb_q", "")).strip() 一致
            size_t b = 0, e = q.size();
            while (b < e && (q[b] == ' ' || q[b] == '\t' || q[b] == '\r' || q[b] == '\n')) ++b;
            while (e > b && (q[e - 1] == ' ' || q[e - 1] == '\t' || q[e - 1] == '\r' || q[e - 1] == '\n')) --e;
            q = q.substr(b, e - b);
            if (!q.empty()) {
                std::string tpl = st.find("template") ? st["template"].as_string() : "";
                std::string enc = url_encode(q);
                std::string url = (tpl.find("{q}") != std::string::npos)
                    ? tpl.replace(tpl.find("{q}"), 3, enc) : tpl + enc;
                // 直接用系统默认浏览器打开，与 Python 版 plugin.tool("open_url")
                // 的最终效果一致；Win顺 Setting.browser 为空时宿主 open_url 会静默不动作。
                shell_exec(utf8_to_wide(url), L"", L"", SW_SHOWNORMAL, L"");
                RpcHost::debug("[cpp-search] open url=" + url);
            }
            return;
        }
        Json d = store_->load_data();
        std::string st_cat = st.is_object() && st.find("cat") ? st["cat"].as_string() : "";
        if (mode == "newitem" || mode == "edititem") {
            std::string name = ui_str(values, "f_name");
            std::string value = ui_str(values, "f_value");
            std::string icon = ui_str(values, "f_icon");
            std::string kind = ui_str(values, "f_kind", "app");
            if (kind != "hotkey" && find_kind(kind) == -1) kind = "app";
            Json fields = jobj();
            fields["name"] = Json::string(name.empty() ? "(\xe6\x9c\xaa\xe5\x91\xbd\xe5\x90\x8d)" : name);
            fields["value"] = Json::string(value);
            fields["kind"] = Json::string(kind);
            fields["icon"] = Json::string(icon);
            if (mode == "edititem") {
                std::string iid = st.find("item") && st["item"].is_object() && st["item"].find("id") ? st["item"]["id"].as_string() : "";
                Json cat;
                for (auto& c : d["categories"].arr) {
                    if (!c.is_object() || !c.find("items") || !c["items"].is_array()) continue;
                    bool found = false;
                    for (auto& it : c["items"].arr) {
                        if (it.is_object() && it.find("id") && it["id"].as_string() == iid) {
                            for (const auto& kv : fields.obj) it[kv.first] = kv.second;
                            if (it.find("iconPath")) it["iconPath"] = Json::string(value);
                            found = true; break;
                        }
                    }
                    if (found) break;
                }
            } else {
                std::string catid = st.find("cat") ? st["cat"].as_string() : "";
                Json* cat = nullptr;
                for (auto& c : d["categories"].arr)
                    if (c.is_object() && c.find("id") && c["id"].as_string() == catid) { cat = &c; break; }
                if (!cat && !d["categories"].arr.empty()) cat = &d["categories"].arr[0];
                if (cat) {
                    if (!cat->find("items") || !(*cat)["items"].is_array()) (*cat)["items"] = jarr();
                    Json it = fields; it["id"] = Json::string(new_id("it"));
                    (*cat)["items"].push(it);
                }
            }
        } else if (mode == "newcat" || mode == "renamecat") {
            std::string name = ui_str(values, "f_catname");
            if (name.empty()) return;
            std::string icon = ui_str(values, "f_icon");
            if (mode == "renamecat") {
                std::string cid = st.find("cat") ? st["cat"].as_string() : "";
                for (auto& c : d["categories"].arr)
                    if (c.is_object() && c.find("id") && c["id"].as_string() == cid) {
                        c["name"] = Json::string(name); c["icon"] = Json::string(icon); break;
                    }
            } else {
                Json c = jobj();
                c["id"] = Json::string(new_id("cat"));
                c["name"] = Json::string(name);
                c["icon"] = Json::string(icon);
                c["items"] = jarr();
                d["categories"].push(c);
            }
        } else if (mode == "renameitem" || mode == "renamecatlight") {
            std::string name = ui_str(values, "rn_name");
            if (name.empty()) return;
            Json ref = st.find("ref") ? st["ref"] : Json();
            rename_apply(*store_, ref, name, mode == "renamecatlight");
            return;
        } else if (mode == "add_action") {
            std::string cmd = ui_str(values, "aa_cmd");
            size_t a = cmd.find_first_not_of(" \t\"");
            size_t b = cmd.find_last_not_of(" \t\"");
            if (a != std::wstring::npos) cmd = cmd.substr(a, b - a + 1); else cmd.clear();
            if (!cmd.empty()) {
                std::string name = ui_str(values, "aa_name");
                if (name.empty()) {
                    size_t slash = cmd.find_last_of("\\/");
                    name = (slash == std::string::npos) ? cmd : cmd.substr(slash + 1);
                    size_t dot = name.find_last_of('.');
                    if (dot != std::string::npos) name = name.substr(0, dot);
                    if (name.empty()) name = cmd.substr(0, 12);
                }
                Json it = jobj();
                it["name"] = Json::string(name); it["kind"] = Json::string("app");
                it["value"] = Json::string(cmd); it["icon"] = Json::string("");
                it["iconPath"] = Json::string(cmd);
                append_items(*store_, {it}, st_cat);
            }
            return;
        } else if (mode == "add_script" || mode == "edit_script") {
            Json fields = jobj();
            fields["kind"] = Json::string("script");
            fields["name"] = Json::string(ui_str(values, "sc_name", "\xe8\x84\x9a\xe6\x9c\xac"));
            fields["desc"] = Json::string(ui_str(values, "sc_desc"));
            fields["script"] = Json::string(ui_str(values, "sc_content"));
            fields["scriptType"] = Json::string(ui_str(values, "sc_type", "CMD_K"));
            fields["encoding"] = Json::string(ui_str(values, "sc_encoding", "default"));
            fields["workdir"] = Json::string(ui_str(values, "sc_workdir"));
            fields["admin"] = Json::boolean(values.is_object() && values.find("sc_admin") ? as_bool(values["sc_admin"]) : false);
            fields["ext"] = Json::string(ui_str(values, "sc_ext", ".txt"));
            fields["runner"] = Json::string(ui_str(values, "sc_runner"));
            fields["argTemplate"] = Json::string(ui_str(values, "sc_argtpl", "%FILE%"));
            fields["params"] = Json::string(ui_str(values, "sc_params"));
            std::string icon = ui_str(values, "sc_icon");
            if (icon.empty() && st.find("item") && st["item"].is_object() && st["item"].find("icon"))
                icon = st["item"]["icon"].as_string();
            if (icon.empty()) icon = "ph:terminal";
            fields["icon"] = Json::string(icon);
            if (mode == "edit_script") {
                std::string iid = st.find("item") && st["item"].is_object() && st["item"].find("id") ? st["item"]["id"].as_string() : "";
                for (auto& c : d["categories"].arr) {
                    if (!c.is_object() || !c.find("items") || !c["items"].is_array()) continue;
                    for (auto& it : c["items"].arr)
                        if (it.is_object() && it.find("id") && it["id"].as_string() == iid) {
                            for (const auto& kv : fields.obj) it[kv.first] = kv.second;
                            break;
                        }
                }
                store_->save_data(d);
            } else {
                append_items(*store_, {fields}, st_cat);
            }
            return;
        } else if (mode == "add_search") {
            std::string url = ui_str(values, "as_url");
            if (!url.empty()) {
                if (url.find("{q}") == std::string::npos) url += "{q}";
                Json it = jobj();
                it["name"] = Json::string(ui_str(values, "as_name", "\xe6\x90\x9c\xe7\xb4\xa2"));
                it["kind"] = Json::string("search");
                it["value"] = Json::string(url);
                it["icon"] = Json::string("ph:search");
                append_items(*store_, {it}, st_cat);
            }
            return;
        }
        store_->save_data(d);
    }

    static int find_kind(const std::string& k) {
        for (int i = 0; i < 6; ++i) if (k == KINDS[i]) return i;
        return -1;
    }

    // ---------------- 本地图标归档 / 图标选择器 ----------------

    std::wstring archive_local_icon(const std::wstring& src) {
        std::wstring dir = store_->user_icons_dir();
        if (!file_exists(src)) return L"";
        std::wstring name = src.substr(src.find_last_of(L"\\/") == std::wstring::npos ? 0 : src.find_last_of(L"\\/") + 1);
        std::wstring dst = join_path(dir, name);
        if (!CopyFileW(src.c_str(), dst.c_str(), FALSE)) {
            std::wstring stem = name, ext = L".png";
            size_t dot = name.find_last_of(L'.');
            if (dot != std::wstring::npos) { stem = name.substr(0, dot); ext = name.substr(dot); }
            dst = join_path(dir, stem + L"_" + utf8_to_wide(new_id("").substr(1, 6)) + ext);
            if (!CopyFileW(src.c_str(), dst.c_str(), FALSE)) return L"";
        }
        return dst;
    }

    std::string pick_icon_dialog(const std::string& cur) {
        return pick_icon_native(*store_, plugin_dir_, cur);
    }

    void open_script_help() {
        Json body = node("column"); body["spacing"] = Json::number(10); body["children"] = jarr();
        body["children"].push(text_node("执行脚本：CMD 类型多行会用 & 拼成一行；BAT/CMD_F/PS/AHK 写入临时文件后执行，统一 CRLF。", "body"));
        body["children"].push(text_node("推荐设置：BAT、UTF8-NOBOM、工作目录留空、不勾管理员，环境变量写在脚本里。", "body"));
        Json a = jobj();
        a["id"] = Json::string(UI_HELP); a["title"] = Json::string("\xe6\x89\xa7\xe8\xa1\x8c\xe8\x84\x9a\xe6\x9c\xac\xe5\xb8\xae\xe5\x8a\xa9");
        a["body"] = body; a["width"] = Json::number(480); a["height"] = Json::number(220);
        host_->tool("ui_open", a);
    }

    // ---------------- 快捷键录制（全局按键边沿检测，不依赖窗口焦点） ----------------
    static bool hotkey_down(int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; }
    static std::vector<int> hotkey_scan_vks() {
        std::vector<int> v;
        for (int k = 0x41; k <= 0x5A; ++k) v.push_back(k);
        for (int k = 0x30; k <= 0x39; ++k) v.push_back(k);
        for (int k = 0x70; k <= 0x7B; ++k) v.push_back(k);
        const int extra[] = {VK_RETURN, VK_TAB, 0x20, VK_LEFT, VK_UP, VK_RIGHT, VK_DOWN,
                             0x08, 0x2E, 0x2D, 0x24, 0x23, 0x21, 0x22,
                             0xBC, 0xBD, 0xBE, 0xBF, 0xBA, 0xDB, 0xDC, 0xDD, 0xC0};
        for (int k : extra) v.push_back(k);
        return v;
    }
    static std::wstring hotkey_mod_prefix() {
        std::wstring s;
        if (hotkey_down(VK_CONTROL)) s += L"Ctrl+";
        if (hotkey_down(VK_MENU)) s += L"Alt+";
        if (hotkey_down(VK_SHIFT)) s += L"Shift+";
        if (hotkey_down(VK_LWIN) || hotkey_down(VK_RWIN)) s += L"Win+";
        return s;
    }
    static std::wstring hotkey_key_name(int vk) {
        if (vk >= 0x41 && vk <= 0x5A) return std::wstring(1, (wchar_t)vk);
        if (vk >= 0x30 && vk <= 0x39) return std::wstring(1, (wchar_t)vk);
        if (vk >= 0x70 && vk <= 0x7B) return L"F" + std::to_wstring(vk - 0x70 + 1);
        switch (vk) {
            case VK_RETURN: return L"Enter";
            case VK_TAB: return L"Tab";
            case 0x20: return L"Space";
            case VK_LEFT: return L"Left";
            case VK_UP: return L"Up";
            case VK_RIGHT: return L"Right";
            case VK_DOWN: return L"Down";
            case 0x08: return L"Backspace";
            case 0x2E: return L"Delete";
            case 0x2D: return L"Insert";
            case 0x24: return L"Home";
            case 0x23: return L"End";
            case 0x21: return L"PgUp";
            case 0x22: return L"PgDn";
            case 0xBC: return L",";
            case 0xBD: return L"-";
            case 0xBE: return L".";
            case 0xBF: return L"/";
            case 0xBA: return L";";
            case 0xDB: return L"[";
            case 0xDC: return L"\\";
            case 0xDD: return L"]";
            case 0xC0: return L"`";
            default: return L"";
        }
    }

    // 宿主 Look.qml 深色主题：menuFill #2F2F35、menuEdge 白 8%、capEdge 白 16%、
    // ink #F2F2F5、ink2 #B6B6BF、ink3 #8C8C96、keyHintRadius 5、menuRadius 8
    static const COLORREF C_HK_BG = RGB(47, 47, 53);
    static const COLORREF C_HK_SHADOW = RGB(20, 20, 23);
    static const COLORREF C_HK_EDGE = RGB(64, 64, 70);
    static const COLORREF C_HK_CAP_EDGE = RGB(80, 80, 86);
    static const COLORREF C_HK_INK = RGB(242, 242, 245);
    static const COLORREF C_HK_INK2 = RGB(182, 182, 191);
    static const COLORREF C_HK_INK3 = RGB(140, 140, 150);

    struct HotkeyRecState {
        HWND hwnd = nullptr;
        std::wstring combo, preview;
        DWORD deadline = 0, lock_at = 0;
        bool done = false;
        double scale = 1.0;
        HFONT font_title = nullptr, font_big = nullptr;
        std::vector<int> scan_vks, prev;

        static HotkeyRecState* from(HWND h) {
            return reinterpret_cast<HotkeyRecState*>(GetWindowLongPtrW(h, GWLP_USERDATA));
        }
        static void finish(HWND h, const std::wstring& result) {
            HotkeyRecState* st = from(h);
            if (!st || st->done) return;
            st->done = true;
            st->combo = result;
            ShowWindow(h, SW_HIDE);
            PostQuitMessage(0);
        }
        static LRESULT CALLBACK wndproc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
            if (msg == WM_NCCREATE) {
                SetWindowLongPtrW(h, GWLP_USERDATA,
                    (LONG_PTR)((CREATESTRUCTW*)lp)->lpCreateParams);
                return DefWindowProcW(h, msg, wp, lp);
            }
            HotkeyRecState* st = from(h);
            if (!st) return DefWindowProcW(h, msg, wp, lp);
            if (msg == WM_ERASEBKGND) return 1;
            if (msg == WM_PAINT) {
                // 宿主 HotkeyRecorder 样式：深色圆角卡片 + 1px 中性描边 + 键帽胶囊
                PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps);
                RECT rc; GetClientRect(h, &rc);
                int W = rc.right, H = rc.bottom;
                HDC mem = CreateCompatibleDC(dc);
                HBITMAP bm = CreateCompatibleBitmap(dc, W, H);
                HGDIOBJ oldbm = bm ? SelectObject(mem, bm) : nullptr;
                HBRUSH bg = CreateSolidBrush(C_HK_BG);
                HBRUSH sh = CreateSolidBrush(C_HK_SHADOW);
                HPEN edge = CreatePen(PS_SOLID, std::max(1, (int)std::lround(st->scale)), C_HK_EDGE);
                HPEN capedge = CreatePen(PS_SOLID, std::max(1, (int)std::lround(st->scale)), C_HK_CAP_EDGE);
                HGDIOBJ oldbr = (HGDIOBJ)GetCurrentObject(mem, OBJ_BRUSH);
                HGDIOBJ oldpn = (HGDIOBJ)GetCurrentObject(mem, OBJ_PEN);
                int rad = std::max(4, (int)std::lround(8 * st->scale));
                int caprad = std::max(2, (int)std::lround(5 * st->scale));
                RECT full = { 0, 0, W, H };
                FillRect(mem, &full, bg);
                // 轻微底部阴影（宿主 menuFrame 的浅阴影）
                HGDIOBJ osh = SelectObject(mem, sh);
                HGDIOBJ open = SelectObject(mem, GetStockObject(NULL_PEN));
                int sy = (int)std::lround(3 * st->scale);
                RoundRect(mem, (int)std::lround(2 * st->scale), sy,
                          W - (int)std::lround(2 * st->scale), H + sy, rad * 2, rad * 2);
                // 卡片主体 + 1px 中性描边
                SelectObject(mem, bg);
                SelectObject(mem, edge);
                RoundRect(mem, 0, 0, W, H, rad * 2, rad * 2);
                SelectObject(mem, osh);
                SelectObject(mem, open);
                SetBkMode(mem, TRANSPARENT);
                HFONT old = (HFONT)SelectObject(mem, st->font_title);
                SetTextColor(mem, C_HK_INK3);
                RECT r = { 0, (int)std::lround(12 * st->scale), W, (int)std::lround(38 * st->scale) };
                DrawTextW(mem, utf8_to_wide("\xe5\xbd\x95\xe5\x88\xb6\xe5\xbf\xab\xe6\x8d\xb7\xe9\x94\xae").c_str(), -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
                bool locked = !st->combo.empty();
                std::wstring shown = locked ? st->combo : st->preview;
                int mid_t = (int)std::lround(46 * st->scale);
                int mid_b = (int)std::lround(98 * st->scale);
                if (shown.empty()) {
                    SelectObject(mem, st->font_title);
                    SetTextColor(mem, C_HK_INK2);
                    r = { (int)std::lround(12 * st->scale), mid_t,
                          W - (int)std::lround(12 * st->scale), mid_b };
                    DrawTextW(mem, utf8_to_wide("\xe8\xaf\xb7\xe6\x8c\x89\xe4\xb8\x8b\xe7\xbb\x84\xe5\x90\x88\xe9\x94\xae\xe2\x80\xa6").c_str(),
                              -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
                } else {
                    // 按 "+" 拆成每个键的键帽，中间用 "+" 连接
                    std::vector<std::wstring> caps;
                    std::wstring cur;
                    for (wchar_t c : shown) {
                        if (c == L'+') { if (!cur.empty()) caps.push_back(cur); cur.clear(); }
                        else cur += c;
                    }
                    if (!cur.empty()) caps.push_back(cur);
                    SelectObject(mem, st->font_big);
                    SIZE sz = { 0, 0 };
                    int cap_h = std::max(18, (int)std::lround(24 * st->scale));
                    int sep_w = std::max(12, (int)std::lround(16 * st->scale));
                    std::vector<int> cw;
                    int total_w = 0;
                    for (size_t i = 0; i < caps.size(); ++i) {
                        GetTextExtentPoint32W(mem, caps[i].c_str(), (int)caps[i].size(), &sz);
                        int w = std::max(cap_h, (int)sz.cx + std::max(12, (int)std::lround(12 * st->scale)));
                        cw.push_back(w);
                        total_w += w + (i ? sep_w : 0);
                    }
                    int x = std::max(8, (W - total_w) / 2);
                    int y = (mid_t + mid_b - cap_h) / 2;
                    HGDIOBJ ob = SelectObject(mem, bg);
                    HGDIOBJ op = SelectObject(mem, capedge);
                    for (size_t i = 0; i < caps.size(); ++i) {
                        if (i) {
                            SetTextColor(mem, C_HK_INK3);
                            RECT pr = { x, y, x + sep_w, y + cap_h };
                            DrawTextW(mem, L"+", -1, &pr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
                            x += sep_w;
                        }
                        RoundRect(mem, x, y, x + cw[i], y + cap_h, caprad * 2, caprad * 2);
                        SetTextColor(mem, C_HK_INK2);
                        RECT tr = { x, y, x + cw[i], y + cap_h };
                        DrawTextW(mem, caps[i].c_str(), -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
                        x += cw[i];
                    }
                    SelectObject(mem, op);
                    SelectObject(mem, ob);
                }
                SelectObject(mem, st->font_title);
                SetTextColor(mem, C_HK_INK3);
                r = { 0, H - (int)std::lround(34 * st->scale), W, H - (int)std::lround(10 * st->scale) };
                std::wstring tip = locked ? utf8_to_wide("\xe6\x9d\xbe\xe5\xbc\x80\xe6\x8c\x89\xe9\x94\xae\xe5\x90\x8e\xe8\x87\xaa\xe5\x8a\xa8\xe6\xb7\xbb\xe5\x8a\xa0")
                                          : utf8_to_wide("Esc / \xe7\x82\xb9\xe6\xad\xa4\xe7\xaa\x97\xe5\x8f\xa3\xe5\x8f\x96\xe6\xb6\x88");
                DrawTextW(mem, tip.c_str(), -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
                SelectObject(mem, old);
                SelectObject(mem, oldpn);
                SelectObject(mem, oldbr);
                BitBlt(dc, 0, 0, W, H, mem, 0, 0, SRCCOPY);
                if (oldbm) SelectObject(mem, oldbm);
                if (bm) DeleteObject(bm);
                DeleteDC(mem);
                DeleteObject(bg); DeleteObject(sh); DeleteObject(edge); DeleteObject(capedge);
                EndPaint(h, &ps); return 0;
            }
            if (msg == WM_TIMER) {
                DWORD now = GetTickCount();
                if (now >= st->deadline || hotkey_down(VK_ESCAPE)) { finish(h, L""); return 0; }
                if (!st->combo.empty()) {
                    if (now - st->lock_at >= 900) finish(h, st->combo);
                    return 0;
                }
                std::wstring mods = hotkey_mod_prefix();
                if (mods != st->preview) { st->preview = mods; InvalidateRect(h, nullptr, TRUE); }
                for (size_t i = 0; i < st->scan_vks.size(); ++i) {
                    int vk = st->scan_vks[i];
                    int now_down = hotkey_down(vk) ? 1 : 0;
                    if (now_down && !st->prev[i]) {
                        std::wstring name = hotkey_key_name(vk);
                        if (!name.empty()) {
                            st->combo = mods + name;
                            st->lock_at = now;
                            InvalidateRect(h, nullptr, TRUE);
                            break;
                        }
                    }
                    st->prev[i] = now_down;
                }
                return 0;
            }
            if (msg == WM_LBUTTONDOWN || msg == WM_CLOSE) { finish(h, L""); return 0; }
            return DefWindowProcW(h, msg, wp, lp);
        }
    };
};

} // namespace sp
