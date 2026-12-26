#pragma once
#include <string>
#include <vector>
#include <map>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>

namespace sp {

struct Json {
    enum Type { Null, Bool, Number, String, Array, Object };
    Type type = Null;
    bool b = false;
    double num = 0;
    std::string str;
    std::vector<Json> arr;
    std::map<std::string, Json> obj;

    Json() = default;
    static Json null() { return Json(); }
    static Json boolean(bool v) { Json j; j.type = Bool; j.b = v; return j; }
    static Json number(double v) { Json j; j.type = Number; j.num = v; return j; }
    static Json string(const std::string& v) { Json j; j.type = String; j.str = v; return j; }
    static Json array() { Json j; j.type = Array; return j; }
    static Json object() { Json j; j.type = Object; return j; }

    bool is_null() const { return type == Null; }
    bool is_bool() const { return type == Bool; }
    bool is_number() const { return type == Number; }
    bool is_string() const { return type == String; }
    bool is_array() const { return type == Array; }
    bool is_object() const { return type == Object; }

    const Json* find(const std::string& k) const {
        if (type != Object) return nullptr;
        auto it = obj.find(k);
        return it == obj.end() ? nullptr : &it->second;
    }
    Json& operator[](const std::string& k) {
        if (type != Object) { type = Object; obj.clear(); }
        return obj[k];
    }
    const Json& operator[](const std::string& k) const {
        static const Json null_json;
        if (type != Object) return null_json;
        auto it = obj.find(k);
        return it == obj.end() ? null_json : it->second;
    }
    void push(const Json& v) {
        if (type != Array) { type = Array; arr.clear(); }
        arr.push_back(v);
    }

    std::string as_string(const std::string& def = "") const {
        return type == String ? str : def;
    }
    bool as_bool(bool def = false) const {
        return type == Bool ? b : def;
    }
    int as_int(int def = 0) const {
        return type == Number ? (int)num : def;
    }
    double as_double(double def = 0) const {
        return type == Number ? num : def;
    }

    void write_to(std::string& out) const {
        switch (type) {
        case Null: out += "null"; break;
        case Bool: out += b ? "true" : "false"; break;
        case Number: {
            char buf[64];
            if (num == (double)(int64_t)num) snprintf(buf, sizeof(buf), "%lld", (long long)(int64_t)num);
            else snprintf(buf, sizeof(buf), "%.17g", num);
            out += buf;
            break;
        }
        case String: {
            out += '"';
            for (unsigned char c : str) {
                switch (c) {
                case '"': out += "\\\""; break;
                case '\\': out += "\\\\"; break;
                case '\n': out += "\\n"; break;
                case '\r': out += "\\r"; break;
                case '\t': out += "\\t"; break;
                case '\b': out += "\\b"; break;
                case '\f': out += "\\f"; break;
                default:
                    if (c < 0x20) {
                        char buf[8]; snprintf(buf, sizeof(buf), "\\u%04x", c);
                        out += buf;
                    } else out += (char)c;
                }
            }
            out += '"';
            break;
        }
        case Array: {
            out += '[';
            for (size_t i = 0; i < arr.size(); ++i) {
                if (i) out += ',';
                arr[i].write_to(out);
            }
            out += ']';
            break;
        }
        case Object: {
            out += '{';
            bool first = true;
            for (const auto& kv : obj) {
                if (!first) out += ',';
                first = false;
                Json key = Json::string(kv.first);
                key.write_to(out);
                out += ':';
                kv.second.write_to(out);
            }
            out += '}';
            break;
        }
        }
    }
    std::string stringify() const {
        std::string out; out.reserve(256); write_to(out); return out;
    }

    static void append_utf8(std::string& out, uint32_t cp) {
        if (cp <= 0x7F) out += (char)cp;
        else if (cp <= 0x7FF) {
            out += (char)(0xC0 | (cp >> 6));
            out += (char)(0x80 | (cp & 0x3F));
        } else if (cp <= 0xFFFF) {
            out += (char)(0xE0 | (cp >> 12));
            out += (char)(0x80 | ((cp >> 6) & 0x3F));
            out += (char)(0x80 | (cp & 0x3F));
        } else {
            out += (char)(0xF0 | (cp >> 18));
            out += (char)(0x80 | ((cp >> 12) & 0x3F));
            out += (char)(0x80 | ((cp >> 6) & 0x3F));
            out += (char)(0x80 | (cp & 0x3F));
        }
    }

    struct Parser {
        const std::string& s;
        size_t i = 0;
        bool ok = true;
        explicit Parser(const std::string& text) : s(text) {}
        void ws() { while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n')) ++i; }
        uint32_t hex4() {
            uint32_t v = 0;
            if (i + 4 > s.size()) { ok = false; return 0; }
            for (int k = 0; k < 4; ++k) {
                char c = s[i++];
                v <<= 4;
                if (c >= '0' && c <= '9') v |= (uint32_t)(c - '0');
                else if (c >= 'a' && c <= 'f') v |= (uint32_t)(c - 'a' + 10);
                else if (c >= 'A' && c <= 'F') v |= (uint32_t)(c - 'A' + 10);
                else { ok = false; return 0; }
            }
            return v;
        }
        std::string parse_string() {
            std::string out;
            if (i >= s.size() || s[i] != '"') { ok = false; return out; }
            ++i;
            while (i < s.size() && ok) {
                unsigned char c = (unsigned char)s[i++];
                if (c == '"') return out;
                if (c < 0x20) { ok = false; return out; }
                if (c != '\\') { out += (char)c; continue; }
                if (i >= s.size()) { ok = false; return out; }
                char e = s[i++];
                switch (e) {
                case '"': out += '"'; break;
                case '\\': out += '\\'; break;
                case '/': out += '/'; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case 'n': out += '\n'; break;
                case 'r': out += '\r'; break;
                case 't': out += '\t'; break;
                case 'u': {
                    uint32_t cp = hex4();
                    if (!ok) break;
                    if (cp >= 0xD800 && cp <= 0xDBFF && i + 6 <= s.size() && s[i] == '\\' && s[i+1] == 'u') {
                        i += 2;
                        uint32_t lo = hex4();
                        if (ok && lo >= 0xDC00 && lo <= 0xDFFF)
                            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                        else ok = false;
                    }
                    if (ok) append_utf8(out, cp);
                    break;
                }
                default: ok = false; break;
                }
            }
            ok = false;
            return out;
        }
        Json value() {
            ws();
            if (i >= s.size() || !ok) { ok = false; return Json(); }
            char c = s[i];
            if (c == '"') return Json::string(parse_string());
            if (c == '{') {
                ++i; Json j = Json::object(); ws();
                if (i < s.size() && s[i] == '}') { ++i; return j; }
                while (ok) {
                    ws();
                    std::string k = parse_string();
                    if (!ok) break;
                    ws();
                    if (i >= s.size() || s[i] != ':') { ok = false; break; }
                    ++i;
                    j.obj[k] = value();
                    ws();
                    if (i >= s.size()) { ok = false; break; }
                    if (s[i] == '}') { ++i; break; }
                    if (s[i] != ',') { ok = false; break; }
                    ++i;
                }
                return j;
            }
            if (c == '[') {
                ++i; Json j = Json::array(); ws();
                if (i < s.size() && s[i] == ']') { ++i; return j; }
                while (ok) {
                    j.arr.push_back(value());
                    ws();
                    if (i >= s.size()) { ok = false; break; }
                    if (s[i] == ']') { ++i; break; }
                    if (s[i] != ',') { ok = false; break; }
                    ++i;
                }
                return j;
            }
            if (s.compare(i, 4, "true") == 0) { i += 4; return Json::boolean(true); }
            if (s.compare(i, 5, "false") == 0) { i += 5; return Json::boolean(false); }
            if (s.compare(i, 4, "null") == 0) { i += 4; return Json(); }
            size_t start = i;
            if (c == '-' || (c >= '0' && c <= '9')) {
                if (c == '-') ++i;
                while (i < s.size() && s[i] >= '0' && s[i] <= '9') ++i;
                if (i < s.size() && s[i] == '.') {
                    ++i;
                    while (i < s.size() && s[i] >= '0' && s[i] <= '9') ++i;
                }
                if (i < s.size() && (s[i] == 'e' || s[i] == 'E')) {
                    ++i;
                    if (i < s.size() && (s[i] == '+' || s[i] == '-')) ++i;
                    while (i < s.size() && s[i] >= '0' && s[i] <= '9') ++i;
                }
                std::string num = s.substr(start, i - start);
                double d = strtod(num.c_str(), nullptr);
                if (!std::isfinite(d)) { ok = false; return Json(); }
                return Json::number(d);
            }
            ok = false;
            return Json();
        }
    };

    static Json parse(const std::string& text, bool* ok_out = nullptr) {
        Parser p(text);
        Json j = p.value();
        p.ws();
        if (p.i != text.size()) p.ok = false;
        if (ok_out) *ok_out = p.ok;
        return p.ok ? j : Json();
    }
};

// 宿主设置可能以 JSON 布尔、数字或字符串（ini 读出的 "true"/"false"）传入，
// 统一按显式否值判定，未识别时回退到 def。
inline bool json_bool(const Json& j, bool def = true) {
    if (j.is_bool()) return j.as_bool();
    if (j.is_number()) return j.as_double() != 0;
    if (j.is_string()) {
        std::string s = j.str;
        for (char& c : s) if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
        if (s == "1" || s == "true" || s == "yes" || s == "on") return true;
        if (s == "0" || s == "false" || s == "no" || s == "off") return false;
    }
    return def;
}

} // namespace sp
