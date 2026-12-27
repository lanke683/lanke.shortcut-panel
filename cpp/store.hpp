#pragma once
#include "json.hpp"
#include <windows.h>
#include <string>
#include <vector>
#include <mutex>
#include <cstdio>
#include <ctime>

namespace sp {

inline std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
    return w;
}
inline std::string wide_to_utf8(const std::wstring& w) {
    if (w.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}
inline std::string env_utf8(const char* name) {
    const char* v = getenv(name);
    return v ? std::string(v) : std::string();
}

inline bool file_exists(const std::wstring& p) {
    return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES;
}
inline bool ensure_dir(const std::wstring& p) {
    return CreateDirectoryW(p.c_str(), nullptr) != 0 || GetLastError() == ERROR_ALREADY_EXISTS;
}
inline std::wstring join_path(const std::wstring& a, const std::wstring& b) {
    if (a.empty()) return b;
    if (b.empty()) return a;
    wchar_t sep = (a.back() == L'\\' || a.back() == L'/') ? 0 : L'\\';
    return a + (sep ? std::wstring(1, sep) : std::wstring()) + b;
}
// Windows 的 Segoe UI Emoji 使用 COLR/CPAL 矢量彩色字形，GDI DrawTextW
// 只回退单色 glyf 轮廓（如 U+1F4C4 会丢掉白纸填充、只剩空线框）。
// 为这类 emoji 提供彩色 PNG 资源时按首码点命名：system_icons/emoji_<hex>.png。
inline std::wstring emoji_png_path(const std::wstring& plugin_dir, const std::wstring& ch) {
    if (ch.empty()) return std::wstring();
    unsigned int cp = 0;
    if (ch.size() >= 2 && (ch[0] & 0xFC00) == 0xD800 && (ch[1] & 0xFC00) == 0xDC00)
        cp = 0x10000u + (((unsigned int)(ch[0] - 0xD800)) << 10) + (unsigned int)(ch[1] - 0xDC00);
    else
        cp = (unsigned int)ch[0];
    wchar_t name[64];
    swprintf(name, 64, L"system_icons\\emoji_%x.png", cp);
    std::wstring p = join_path(plugin_dir, name);
    return file_exists(p) ? p : std::wstring();
}

inline bool read_text_file(const std::wstring& p, std::string& out) {
    HANDLE h = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size;
    if (!GetFileSizeEx(h, &size) || size.QuadPart > 64LL * 1024 * 1024) { CloseHandle(h); return false; }
    out.resize((size_t)size.QuadPart);
    if (out.empty()) { CloseHandle(h); return true; }
    DWORD n = 0;
    BOOL ok = ReadFile(h, &out[0], (DWORD)out.size(), &n, nullptr);
    CloseHandle(h);
    if (!ok) return false;
    out.resize(n);
    if (out.size() >= 3 && (unsigned char)out[0] == 0xEF && (unsigned char)out[1] == 0xBB && (unsigned char)out[2] == 0xBF)
        out.erase(0, 3);
    return true;
}
inline bool write_text_file_atomic(const std::wstring& p, const std::string& text) {
    std::wstring tmp = p + L".tmp";
    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD wrote = 0;
    BOOL ok = WriteFile(h, text.data(), (DWORD)text.size(), &wrote, nullptr);
    CloseHandle(h);
    if (!ok || wrote != text.size()) return false;
    return MoveFileExW(tmp.c_str(), p.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
}

inline Json load_json_file(const std::wstring& p, bool* ok_out = nullptr) {
    std::string text;
    if (!read_text_file(p, text)) { if (ok_out) *ok_out = false; return Json(); }
    bool ok = false;
    Json j = Json::parse(text, &ok);
    if (ok_out) *ok_out = ok;
    return ok ? j : Json();
}
inline bool save_json_file(const std::wstring& p, const Json& j) {
    return write_text_file_atomic(p, j.stringify());
}

struct Store {
    std::wstring data_dir;
    std::mutex mtx;

    explicit Store(const std::wstring& dir) : data_dir(dir) { ensure_dir(data_dir); }

    std::wstring path(const std::wstring& name) const { return join_path(data_dir, name); }
    std::wstring scripts_dir() const { std::wstring p = path(L"scripts"); ensure_dir(p); return p; }
    std::wstring user_icons_dir() const { std::wstring p = path(L"user_icons"); ensure_dir(p); return p; }

    static Json default_data() {
        Json d = Json::object();
        d["current"] = Json::string("cat_default");
        Json cats = Json::array();
        Json cat = Json::object();
        cat["id"] = Json::string("cat_default");
        cat["name"] = Json::string("初始面板");
        Json items = Json::array();
        auto mk = [](const char* id, const char* name, const char* kind, const char* value, const char* icon) {
            Json it = Json::object();
            it["id"] = Json::string(id);
            it["name"] = Json::string(name);
            it["kind"] = Json::string(kind);
            it["value"] = Json::string(value);
            it["icon"] = Json::string(icon);
            return it;
        };
        // 新机初始面板固定使用彩色 Emoji 图标（与图标选择器 ic: 项一致）
        items.push(mk("it_notepad", "记事本", "app", "notepad.exe", "ic:\xf0\x9f\x93\x84"));
        items.push(mk("it_explorer", "此电脑", "folder", "shell:MyComputerFolder", "ic:\xf0\x9f\x96\xa5\xef\xb8\x8f"));
        items.push(mk("it_bing", "必应搜索", "url", "https://www.bing.com", "ic:\xf0\x9f\x8c\x90"));
        cat["items"] = items;
        cats.push(cat);
        d["categories"] = cats;
        return d;
    }

    Json load_data() {
        std::lock_guard<std::mutex> lk(mtx);
        std::wstring p = path(L"shortcuts.json");
        bool ok = false;
        Json j = load_json_file(p, &ok);
        bool good = ok && j.is_object() && j.find("categories") && j.find("categories")->is_array()
                    && !j.find("categories")->arr.empty();
        if (good) {
            for (auto& c : j["categories"].arr) {
                if (!c.is_object()) { good = false; break; }
                if (!c.find("items") || !c["items"].is_array()) c["items"] = Json::array();
            }
        }
        if (good) return j;
        if (file_exists(p)) {
            time_t t = time(nullptr);
            struct tm tm;
            localtime_s(&tm, &t);
            wchar_t stamp[64];
            swprintf(stamp, 64, L".bad-%04d%02d%02d-%02d%02d%02d",
                     tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
            MoveFileW(p.c_str(), (p + stamp).c_str());
        }
        Json d = default_data();
        save_json_file(p, d);
        return d;
    }
    bool save_data(const Json& d) {
        std::lock_guard<std::mutex> lk(mtx);
        return save_json_file(path(L"shortcuts.json"), d);
    }

    Json load_json(const std::wstring& name) {
        std::lock_guard<std::mutex> lk(mtx);
        bool ok = false;
        Json j = load_json_file(path(name), &ok);
        return ok ? j : Json();
    }
    bool save_json(const std::wstring& name, const Json& j) {
        std::lock_guard<std::mutex> lk(mtx);
        return save_json_file(path(name), j);
    }
};

} // namespace sp
