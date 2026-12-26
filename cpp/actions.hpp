#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "store.hpp"
#include "icons.hpp"
#include <windows.h>
#include <shellapi.h>
#include <commdlg.h>
#include <algorithm>
#include <functional>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <map>
#include <string>
#include <vector>

namespace sp {

inline std::string new_id(const char* prefix) {
    static unsigned long long seed = (unsigned long long)time(nullptr) ^ (unsigned long long)GetTickCount64();
    seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
    unsigned int r = (unsigned int)(seed >> 32);
    char buf[64];
    snprintf(buf, sizeof(buf), "%s_%08x", prefix, r);
    return std::string(buf);
}

inline bool as_bool(const Json& v) {
    return json_bool(v, false);   // 布尔/数字/字符串统一判断，认不出的按 false
}

inline const Json* find_cat(const Json& data, const std::string& cid) {
    if (!data.is_object() || !data.find("categories") || !data["categories"].is_array()) return nullptr;
    for (const auto& c : data["categories"].arr)
        if (c.is_object() && c.find("id") && c["id"].as_string() == cid) return &c;
    return nullptr;
}

inline bool find_item(const Json& data, const std::string& iid, Json* cat_out, Json* item_out) {
    if (!data.is_object() || !data.find("categories") || !data["categories"].is_array()) return false;
    for (const auto& c : data["categories"].arr) {
        if (!c.is_object() || !c.find("items") || !c["items"].is_array()) continue;
        for (const auto& it : c["items"].arr) {
            if (it.is_object() && it.find("id") && it["id"].as_string() == iid) {
                if (cat_out) *cat_out = c;
                if (item_out) *item_out = it;
                return true;
            }
        }
    }
    return false;
}

inline void append_items(Store& store, const std::vector<Json>& fields_list,
                         const std::string& target_cat = "") {
    Json d = store.load_data();
    Json* cat = nullptr;
    std::string cid = target_cat.empty()
        ? (d.find("current") && d["current"].is_string() ? d["current"].str : "")
        : target_cat;
    if (!cid.empty()) {
        for (auto& c : d["categories"].arr)
            if (c.is_object() && c.find("id") && c["id"].as_string() == cid) { cat = &c; break; }
    }
    if (!cat && target_cat.empty() && d.find("current") && d["current"].is_string()) {
        for (auto& c : d["categories"].arr)
            if (c.is_object() && c.find("id") && c["id"].as_string() == d["current"].str) { cat = &c; break; }
    }
    if (!cat && !d["categories"].arr.empty()) cat = &d["categories"].arr[0];
    if (!cat) return;
    if (!cat->find("items") || !(*cat)["items"].is_array()) (*cat)["items"] = Json::array();
    for (const auto& fields : fields_list) {
        Json it = fields.is_object() ? fields : Json::object();
        it["id"] = Json::string(new_id("it"));
        (*cat)["items"].push(it);
    }
    store.save_data(d);
}

inline void delete_item_by_id(Store& store, const std::string& iid) {
    Json d = store.load_data();
    for (auto& c : d["categories"].arr) {
        if (!c.is_object() || !c.find("items") || !c["items"].is_array()) continue;
        std::vector<Json> keep;
        for (const auto& it : c["items"].arr)
            if (!it.is_object() || !it.find("id") || it["id"].as_string() != iid) keep.push_back(it);
        c["items"] = Json::array();
        for (const auto& it : keep) c["items"].push(it);
    }
    store.save_data(d);
}

inline void rename_apply(Store& store, const Json& ref, const std::string& name, bool is_cat) {
    if (name.empty() || !ref.is_object()) return;
    Json d = store.load_data();
    if (is_cat) {
        std::string cid = ref.find("_cat") && ref["_cat"].is_string() ? ref["_cat"].str
                          : (ref.find("id") ? ref["id"].as_string() : "");
        for (auto& c : d["categories"].arr)
            if (c.is_object() && c.find("id") && c["id"].as_string() == cid) { c["name"] = Json::string(name); break; }
    } else {
        std::string iid = ref.find("id") ? ref["id"].as_string() : "";
        for (auto& c : d["categories"].arr) {
            if (!c.is_object() || !c.find("items") || !c["items"].is_array()) continue;
            for (auto& it : c["items"].arr)
                if (it.is_object() && it.find("id") && it["id"].as_string() == iid) { it["name"] = Json::string(name); break; }
        }
    }
    store.save_data(d);
}

inline void delete_category_by_id(Store& store, const std::string& cid) {
    if (cid.empty()) return;
    Json d = store.load_data();
    auto& cats = d["categories"].arr;
    if (cats.size() <= 1) return;
    std::vector<Json> keep;
    for (const auto& c : cats)
        if (!c.is_object() || !c.find("id") || c["id"].as_string() != cid) keep.push_back(c);
    d["categories"] = Json::array();
    for (const auto& c : keep) d["categories"].push(c);
    if (d.find("current") && d["current"].as_string() == cid && !d["categories"].arr.empty() &&
        d["categories"].arr[0].is_object() && d["categories"].arr[0].find("id"))
        d["current"] = d["categories"].arr[0]["id"];
    store.save_data(d);
}

// ---------------- 脚本执行 ----------------

inline std::string normalize_crlf(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 16);
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\r') {
            if (i + 1 < s.size() && s[i + 1] == '\n') ++i;
            out += "\r\n";
        } else if (s[i] == '\n') out += "\r\n";
        else out += s[i];
    }
    return out;
}

inline std::string quote_win_arg(const std::string& s) {
    if (s.empty()) return "";
    if (s.size() >= 2 && s.front() == '"' && s.back() == '"') return s;
    if (s.find(' ') != std::string::npos || s.find('\t') != std::string::npos) return "\"" + s + "\"";
    return s;
}
inline std::wstring quote_win_arg(const std::wstring& s) {
    if (s.empty()) return L"";
    if (s.size() >= 2 && s.front() == L'"' && s.back() == L'"') return s;
    if (s.find(L' ') != std::wstring::npos || s.find(L'\t') != std::wstring::npos) return L"\"" + s + L"\"";
    return s;
}

inline std::string encode_text(const std::wstring& text, const std::string& enc) {
    std::string key = enc;
    std::transform(key.begin(), key.end(), key.begin(), ::tolower);
    UINT cp = CP_ACP;
    bool bom = false;
    const UINT CP_UTF16_LE = 1200, CP_UTF16_BE = 1201, CP_UTF32_LE = 12000;
    if (key == "utf-8" || key == "utf-8-sig" || key == "utf8") { cp = CP_UTF8; bom = true; }
    else if (key == "utf8-nobom" || key == "utf-8-nobom") { cp = CP_UTF8; bom = false; }
    else if (key == "utf-16" || key == "utf-16le") { cp = CP_UTF16_LE; bom = true; }
    else if (key == "utf-16be") { cp = CP_UTF16_BE; bom = true; }
    else if (key == "us-ascii" || key == "ascii") { cp = 20127; bom = false; }
    else if (key == "utf-7") { cp = CP_UTF7; bom = false; }
    else if (key == "utf-32") { cp = CP_UTF32_LE; bom = true; }
    else { cp = CP_ACP; bom = false; }
    int n = WideCharToMultiByte(cp, 0, text.c_str(), (int)text.size(), nullptr, 0, nullptr, nullptr);
    std::string out(bom ? 3 : 0, '\0');
    if (bom) {
        if (cp == CP_UTF8) { out[0] = (char)0xEF; out[1] = (char)0xBB; out[2] = (char)0xBF; }
        else if (cp == CP_UTF16_LE) { out[0] = (char)0xFF; out[1] = (char)0xFE; out.resize(2); }
        else if (cp == CP_UTF16_BE) { out[0] = (char)0xFE; out[1] = (char)0xFF; out.resize(2); }
        else if (cp == CP_UTF32_LE) { out[0] = (char)0xFF; out[1] = (char)0xFE; out[2] = (char)0x00; out[3] = (char)0x00; out.resize(4); }
    }
    if (n > 0) {
        size_t start = out.size();
        out.resize(start + n);
        WideCharToMultiByte(cp, 0, text.c_str(), (int)text.size(), &out[start], n, nullptr, nullptr);
    }
    return out;
}

inline std::wstring desktop_dir() {
    wchar_t buf[MAX_PATH];
    if (SHGetFolderPathW(nullptr, CSIDL_DESKTOPDIRECTORY, nullptr, 0, buf) == S_OK && buf[0])
        return std::wstring(buf);
    const char* up = getenv("USERPROFILE");
    return up ? join_path(utf8_to_wide(up), L"Desktop") : L"C:\\";
}

inline void cleanup_old_scripts(const Store& store, DWORD max_age_sec = 86400) {
    std::wstring dir = store.scripts_dir();
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(join_path(dir, L"shortcut_script_*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    FILETIME now_ft;
    GetSystemTimeAsFileTime(&now_ft);
    ULARGE_INTEGER cur;
    cur.HighPart = now_ft.dwHighDateTime;
    cur.LowPart = now_ft.dwLowDateTime;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        ULARGE_INTEGER wr;
        wr.HighPart = fd.ftLastWriteTime.dwHighDateTime;
        wr.LowPart = fd.ftLastWriteTime.dwLowDateTime;
        if (cur.QuadPart > wr.QuadPart &&
            (cur.QuadPart - wr.QuadPart) / 10000000ULL > max_age_sec)
            DeleteFileW(join_path(dir, fd.cFileName).c_str());
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

inline void shell_exec(const std::wstring& file, const std::wstring& params,
                       const std::wstring& workdir, int show, const std::wstring& verb) {
    if (file.empty()) return;
    HINSTANCE r = ShellExecuteW(nullptr, verb.empty() ? nullptr : verb.c_str(), file.c_str(),
                                params.empty() ? nullptr : params.c_str(),
                                workdir.empty() ? nullptr : workdir.c_str(), show);
    if ((INT_PTR)r <= 32)
        RpcHost::debug("[cpp-script] ShellExecute failed code=" + std::to_string((INT_PTR)r) +
                       " file=" + wide_to_utf8(file.substr(0, 120)));
}

inline void run_script_item(Store& store, const Json& item) {
    std::string content = item.find("script") ? item["script"].as_string() : "";
    if (content.find_first_not_of(" \t\r\n") == std::string::npos) return;
    std::string stype = item.find("scriptType") && item["scriptType"].is_string() ? item["scriptType"].str : "CMD_K";
    std::wstring workdir = utf8_to_wide(item.find("workdir") ? item["workdir"].as_string() : "");
    if (workdir.empty()) workdir = desktop_dir();
    bool admin = item.find("admin") ? as_bool(item["admin"]) : false;
    std::wstring params = utf8_to_wide(item.find("params") ? item["params"].as_string() : "");
    int show = (stype == "CMD_H") ? SW_HIDE : SW_SHOWNORMAL;
    // 「隐藏窗口」只决定显示方式，不覆盖「以管理员运行」的提权请求
    std::wstring verb = admin ? L"runas" : L"open";

    if (stype == "CMD_K" || stype == "CMD_C" || stype == "CMD_H") {
        std::vector<std::wstring> lines;
        std::wstring wcontent = utf8_to_wide(content);
        size_t i = 0;
        while (i < wcontent.size()) {
            size_t j = wcontent.find_first_of(L"\r\n", i);
            if (j == std::wstring::npos) j = wcontent.size();
            std::wstring line = wcontent.substr(i, j - i);
            size_t a = line.find_first_not_of(L" \t");
            size_t b = line.find_last_not_of(L" \t");
            if (a != std::wstring::npos) lines.push_back(line.substr(a, b - a + 1));
            i = j + 1;
            while (i < wcontent.size() && (wcontent[i] == L'\r' || wcontent[i] == L'\n')) ++i;
        }
        std::wstring joined;
        for (size_t k = 0; k < lines.size(); ++k) { if (k) joined += L" & "; joined += lines[k]; }
        std::wstring sw = (stype == "CMD_K") ? L"/K" : (stype == "CMD_C" ? L"/C" : L"/c");
        shell_exec(L"cmd.exe", sw + L" " + joined, workdir, show, verb);
        return;
    }

    std::string ext = ".txt";
    if (stype == "BAT") ext = ".bat";
    else if (stype == "CMD_F") ext = ".cmd";
    else if (stype == "PS") ext = ".ps1";
    else if (stype == "AHK") ext = ".ahk";
    else if (item.find("ext") && item["ext"].is_string()) ext = item["ext"].str;
    if (ext.empty()) ext = ".txt";
    if (ext[0] != '.') ext = "." + ext;

    std::wstring dir = store.scripts_dir();
    std::wstring path = join_path(dir, utf8_to_wide("shortcut_script_" + new_id("") .substr(1, 8) + ext));
    std::string enc = item.find("encoding") ? item["encoding"].as_string() : "default";
    std::string bytes = encode_text(utf8_to_wide(normalize_crlf(content)), enc);
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        RpcHost::debug("[cpp-script] write failed: " + wide_to_utf8(path));
        return;
    }
    DWORD wrote = 0;
    WriteFile(h, bytes.data(), (DWORD)bytes.size(), &wrote, nullptr);
    CloseHandle(h);

    std::wstring qpath = quote_win_arg(path);
    std::wstring runner = utf8_to_wide(item.find("runner") ? item["runner"].as_string() : "");
    std::wstring argtpl = utf8_to_wide(item.find("argTemplate") && item["argTemplate"].is_string()
                                       ? item["argTemplate"].str : "%FILE%");
    if (argtpl.empty()) argtpl = L"%FILE%";
    if (stype == "PS" && runner.empty()) {
        std::wstring line = L"-NoProfile -ExecutionPolicy Unrestricted -File " + qpath;
        if (!params.empty()) line += L" " + params;
        shell_exec(L"powershell.exe", line, workdir, show, verb);
        return;
    }
    if (!runner.empty()) {
        std::wstring line = argtpl;
        size_t pos;
        while ((pos = line.find(L"%FILE%")) != std::wstring::npos) line.replace(pos, 6, qpath);
        if (!params.empty()) line += L" " + params;
        shell_exec(runner, line, workdir, show, verb);
        return;
    }
    shell_exec(path, params, workdir, show, verb);
}

inline void send_hotkey(const std::string& combo) {
    static const struct { const wchar_t* name; BYTE vk; } KEYS[] = {
        {L"CTRL", VK_CONTROL}, {L"ALT", VK_MENU}, {L"SHIFT", VK_SHIFT}, {L"WIN", VK_LWIN},
        {L"ESC", VK_ESCAPE}, {L"ENTER", VK_RETURN}, {L"TAB", VK_TAB}, {L"SPACE", VK_SPACE},
        {L"BACKSPACE", VK_BACK}, {L"DELETE", VK_DELETE}, {L"INSERT", VK_INSERT},
        {L"HOME", VK_HOME}, {L"END", VK_END}, {L"PAGEUP", VK_PRIOR}, {L"PAGEDOWN", VK_NEXT},
        {L"PGUP", VK_PRIOR}, {L"PGDN", VK_NEXT},
        {L"UP", VK_UP}, {L"DOWN", VK_DOWN}, {L"LEFT", VK_LEFT}, {L"RIGHT", VK_RIGHT},
        {L"F1", VK_F1}, {L"F2", VK_F2}, {L"F3", VK_F3}, {L"F4", VK_F4},
        {L"F5", VK_F5}, {L"F6", VK_F6}, {L"F7", VK_F7}, {L"F8", VK_F8},
        {L"F9", VK_F9}, {L"F10", VK_F10}, {L"F11", VK_F11}, {L"F12", VK_F12},
        {L"~", VK_OEM_3}, {L"`", VK_OEM_3},
        {L",", VK_OEM_COMMA}, {L"-", VK_OEM_MINUS}, {L".", VK_OEM_PERIOD},
        {L"/", VK_OEM_2}, {L";", VK_OEM_1}, {L"[", VK_OEM_4},
        {L"\\", VK_OEM_5}, {L"]", VK_OEM_6},
    };
    std::wstring w = utf8_to_wide(combo);
    std::vector<BYTE> mods, keys;
    size_t i = 0;
    while (i < w.size()) {
        size_t j = w.find_first_of(L"+ ", i);
        if (j == std::wstring::npos) j = w.size();
        std::wstring tok = w.substr(i, j - i);
        std::wstring up = tok;
        std::transform(up.begin(), up.end(), up.begin(), ::towupper);
        BYTE vk = 0;
        for (const auto& k : KEYS) if (up == k.name) { vk = k.vk; break; }
        if (!vk && tok.size() == 1) {
            wchar_t c = tok[0];
            if (c >= L'a' && c <= L'z') vk = (BYTE)(c - L'a' + L'A');
            else if (c >= L'A' && c <= L'Z') vk = (BYTE)c;
            else if (c >= L'0' && c <= L'9') vk = (BYTE)c;
            else vk = (BYTE)MapVirtualKeyW(c, MAPVK_VK_TO_VSC) ? (BYTE)c : 0;
        }
        if (vk) {
            if (vk == VK_CONTROL || vk == VK_MENU || vk == VK_SHIFT || vk == VK_LWIN) mods.push_back(vk);
            else keys.push_back(vk);
        }
        i = j + 1;
        while (i < w.size() && (w[i] == L'+' || w[i] == L' ')) ++i;
    }
    if (keys.empty()) return;
    for (BYTE vk : mods) keybd_event(vk, 0, 0, 0);
    for (BYTE vk : keys) { keybd_event(vk, 0, 0, 0); keybd_event(vk, 0, KEYEVENTF_KEYUP, 0); }
    for (auto it = mods.rbegin(); it != mods.rend(); ++it) keybd_event(*it, 0, KEYEVENTF_KEYUP, 0);
}

inline std::string url_encode(const std::string& s) {
    std::string bytes = encode_text(utf8_to_wide(s), "utf8-nobom");
    std::string out;
    const char* hex = "0123456789ABCDEF";
    for (unsigned char c : bytes) {
        // 与 Python 版 urllib.parse.quote(q) 一致：默认 safe='/'，不转义斜杠
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~' || c == '/') out += (char)c;
        else { out += '%'; out += hex[c >> 4]; out += hex[c & 0xF]; }
    }
    return out;
}

inline void open_shell(const std::string& parsing) {
    if (parsing.empty()) return;
    shell_exec(utf8_to_wide(parsing), L"", L"", SW_SHOWNORMAL, L"open");
}

inline void run_item(RpcHost* host, Store& store, const Json& item,
                     const std::function<void(const Json&)>& open_search) {
    if (!item.is_object()) return;
    std::string kind = item.find("kind") ? item["kind"].as_string() : "app";
    std::string val = item.find("value") ? item["value"].as_string() : "";
    if (kind != "script" && val.empty()) return;
    if (kind == "script") { run_script_item(store, item); return; }
    if (kind == "shell") { open_shell(val); return; }
    if (kind == "app" || kind == "folder" || kind == "action") {
        Json a = Json::object(); a["line"] = Json::string(val);
        host->tool("run_line", a);
        return;
    }
    if (kind == "url") {
        if (val.find("http://") != 0 && val.find("https://") != 0 && val.find("mailto:") != 0)
            val = "https://" + val;
        Json a = Json::object(); a["url"] = Json::string(val);
        host->tool("open_url", a);
        return;
    }
    if (kind == "search") { if (open_search) open_search(item); return; }
    if (kind == "hotkey") { send_hotkey(val); return; }
}

inline std::string icon_pick_source(const std::string& icon) {
    // 与 Python 版 _icon_preview_source 一致：小图片内嵌 data URI，其余用默认脚本图
    if (icon.find("img:") == 0) {
        std::string p = icon.substr(4);
        size_t dot = p.find_last_of('.');
        std::string ext = dot == std::string::npos ? "" : p.substr(dot);
        std::transform(ext.begin(), ext.end(), ext.begin(), ::tolower);
        const char* mime = nullptr;
        if (ext == ".png") mime = "image/png";
        else if (ext == ".jpg" || ext == ".jpeg") mime = "image/jpeg";
        else if (ext == ".gif") mime = "image/gif";
        else if (ext == ".webp") mime = "image/webp";
        if (mime && file_exists(utf8_to_wide(p))) {
            HANDLE h = CreateFileW(utf8_to_wide(p).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                   OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (h != INVALID_HANDLE_VALUE) {
                LARGE_INTEGER sz;
                if (GetFileSizeEx(h, &sz) && sz.QuadPart > 0 && sz.QuadPart <= 512 * 1024) {
                    std::string buf((size_t)sz.QuadPart, '\0');
                    DWORD n = 0;
                    if (ReadFile(h, &buf[0], (DWORD)buf.size(), &n, nullptr) && n == buf.size()) {
                        std::string b64;
                        const char* tbl = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
                        for (size_t i = 0; i < buf.size(); i += 3) {
                            unsigned int v = (unsigned char)buf[i] << 16;
                            if (i + 1 < buf.size()) v |= (unsigned char)buf[i + 1] << 8;
                            if (i + 2 < buf.size()) v |= (unsigned char)buf[i + 2];
                            b64 += tbl[(v >> 18) & 63]; b64 += tbl[(v >> 12) & 63];
                            b64 += (i + 1 < buf.size()) ? tbl[(v >> 6) & 63] : '=';
                            b64 += (i + 2 < buf.size()) ? tbl[v & 63] : '=';
                        }
                        CloseHandle(h);
                        return std::string("data:") + mime + ";base64," + b64;
                    }
                }
                CloseHandle(h);
            }
        }
    }
    return "script_icon.png";
}

} // namespace sp
