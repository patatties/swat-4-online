#pragma once
// A small JSON reader for GitHub's answers and CoD2's manifest. Everything is kept as it comes; strings are UTF-8.
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace swat_channel::json {

struct J {
    enum T { Null, Bool, Num, Str, Arr, Obj } t = Null;
    double n = 0;
    std::string s;
    std::vector<J> a;
    std::vector<std::pair<std::string, J>> o;
    const J* Get(const char* k) const {
        if (t != Obj) return nullptr;
        for (const auto& kv : o)
            if (kv.first == k) return &kv.second;
        return nullptr;
    }
    std::string GetStr(const char* k) const {
        const J* v = Get(k);
        return v && v->t == Str ? v->s : std::string();
    }
};

struct JParser {
    const char *p, *e;
    int depth = 0;
    void Ws() {
        while (p < e && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) ++p;
    }
    bool String(std::string& out) {
        if (p >= e || *p != '"') return false;
        ++p;
        while (p < e && *p != '"') {
            char c = *p++;
            if (c != '\\') {
                out.push_back(c);
                continue;
            }
            if (p >= e) return false;
            c = *p++;
            switch (c) {
                case 'n': out.push_back('\n'); break;
                case 't': out.push_back('\t'); break;
                case 'r': out.push_back('\r'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'u': {
                    if (e - p < 4) return false;
                    unsigned v = (unsigned)strtoul(std::string(p, 4).c_str(), nullptr, 16);
                    p += 4;
                    if (v >= 0xD800 && v < 0xDC00 && e - p >= 6 && p[0] == '\\' && p[1] == 'u') {  // an emoji: two halves
                        const unsigned lo = (unsigned)strtoul(std::string(p + 2, 4).c_str(), nullptr, 16);
                        if (lo >= 0xDC00 && lo < 0xE000) v = 0x10000 + ((v - 0xD800) << 10) + (lo - 0xDC00), p += 6;
                    }
                    if (v < 0x80) out.push_back((char)v);
                    else if (v < 0x800) out += {(char)(0xC0 | (v >> 6)), (char)(0x80 | (v & 0x3F))};
                    else if (v >= 0x10000) out += {(char)(0xF0 | (v >> 18)), (char)(0x80 | ((v >> 12) & 0x3F)), (char)(0x80 | ((v >> 6) & 0x3F)), (char)(0x80 | (v & 0x3F))};
                    else out += {(char)(0xE0 | (v >> 12)), (char)(0x80 | ((v >> 6) & 0x3F)), (char)(0x80 | (v & 0x3F))};
                    break;
                }
                default: out.push_back(c);
            }
        }
        if (p >= e) return false;
        ++p;
        return true;
    }
    bool Value(J& v) {
        if (++depth > 16) return false;
        Ws();
        if (p >= e) return false;
        bool ok = true;
        if (*p == '{') {
            v.t = J::Obj;
            ++p;
            Ws();
            if (p < e && *p == '}') ++p;
            else
                for (;;) {
                    std::string k;
                    Ws();
                    if (!String(k)) return false;
                    Ws();
                    if (p >= e || *p != ':') return false;
                    ++p;
                    v.o.emplace_back(k, J());
                    if (!Value(v.o.back().second)) return false;
                    Ws();
                    if (p < e && *p == ',') { ++p; continue; }
                    if (p < e && *p == '}') { ++p; break; }
                    return false;
                }
        } else if (*p == '[') {
            v.t = J::Arr;
            ++p;
            Ws();
            if (p < e && *p == ']') ++p;
            else
                for (;;) {
                    v.a.emplace_back();
                    if (!Value(v.a.back())) return false;
                    Ws();
                    if (p < e && *p == ',') { ++p; continue; }
                    if (p < e && *p == ']') { ++p; break; }
                    return false;
                }
        } else if (*p == '"') {
            v.t = J::Str;
            ok = String(v.s);
        } else if (e - p >= 4 && !strncmp(p, "true", 4)) {
            v.t = J::Bool, v.n = 1, p += 4;
        } else if (e - p >= 5 && !strncmp(p, "false", 5)) {
            v.t = J::Bool, p += 5;
        } else if (e - p >= 4 && !strncmp(p, "null", 4)) {
            p += 4;
        } else {
            const char* st = p;
            while (p < e && (isdigit((unsigned char)*p) || *p == '-' || *p == '+' || *p == '.' || *p == 'e' || *p == 'E')) ++p;
            if (p == st) return false;
            v.t = J::Num;
            v.n = atof(std::string(st, p).c_str());
        }
        --depth;
        return ok;
    }
};

inline bool ParseJson(const std::string& text, J* out) {
    JParser jp{text.data(), text.data() + text.size()};
    *out = J();
    return jp.Value(*out);
}

}  // namespace swat_channel::json