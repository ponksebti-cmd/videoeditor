/* Minimal JSON value, parser and serializer for the LUMEN API layer. */
#ifndef VE_JSON_HPP
#define VE_JSON_HPP

#include <string>
#include <vector>
#include <map>
#include <memory>
#include <sstream>
#include <cstdlib>
#include <cstring>
#include <cmath>

namespace ve {

class Json {
public:
    enum Type { Null, Bool, Number, String, Array, Object };
    Type type = Null;
    bool b = false;
    double num = 0;
    std::string str;
    std::vector<Json> arr;
    std::map<std::string, Json> obj;

    Json() = default;
    Json(std::nullptr_t) {}
    Json(bool v) : type(Bool), b(v) {}
    Json(int v) : type(Number), num(v) {}
    Json(long v) : type(Number), num((double)v) {}
    Json(uint64_t v) : type(Number), num((double)v) {}
    Json(double v) : type(Number), num(v) {}
    Json(const char *v) : type(String), str(v ? v : "") {}
    Json(std::string v) : type(String), str(std::move(v)) {}

    static Json array() { Json j; j.type = Array; return j; }
    static Json object() { Json j; j.type = Object; return j; }

    bool is_null() const { return type == Null; }
    bool is_num() const { return type == Number; }
    bool is_str() const { return type == String; }
    bool is_arr() const { return type == Array; }
    bool is_obj() const { return type == Object; }

    Json &operator[](const std::string &k) {
        if (type != Object) { type = Object; obj.clear(); }
        return obj[k];
    }
    const Json &operator[](const std::string &k) const {
        static const Json nullv;
        if (type != Object) return nullv;
        auto it = obj.find(k);
        return it == obj.end() ? nullv : it->second;
    }
    Json &operator[](size_t i) {
        if (type != Array) { type = Array; arr.clear(); }
        if (i >= arr.size()) arr.resize(i + 1);
        return arr[i];
    }
    const Json &operator[](size_t i) const {
        static const Json nullv;
        return (type == Array && i < arr.size()) ? arr[i] : nullv;
    }
    void push(const Json &v) {
        if (type != Array) { type = Array; arr.clear(); }
        arr.push_back(v);
    }
    double as_num(double def = 0) const { return type == Number ? num : def; }
    bool as_bool(bool def = false) const { return type == Bool ? b : def; }
    std::string as_str(const std::string &def = "") const { return type == String ? str : def; }
    int as_int(int def = 0) const { return type == Number ? (int)num : def; }
    size_t size() const { return type == Array ? arr.size() : (type == Object ? obj.size() : 0); }
    bool has(const std::string &k) const { return type == Object && obj.count(k) > 0; }

    std::string dump(int indent = -1) const {
        std::ostringstream o;
        write(o, indent, 0);
        return o.str();
    }

    static bool parse(const std::string &s, Json &out, std::string *err = nullptr) {
        size_t i = 0;
        // Skip UTF-8 BOM if present
        if (s.size() >= 3 && (unsigned char)s[0] == 0xEF && (unsigned char)s[1] == 0xBB &&
            (unsigned char)s[2] == 0xBF) i = 3;
        skip_ws(s, i);
        if (!parse_value(s, i, out, err)) return false;
        skip_ws(s, i);
        if (i != s.size()) { if (err) *err = "trailing characters"; return false; }
        return true;
    }

private:
    static void skip_ws(const std::string &s, size_t &i) {
        while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) ++i;
    }
    static void esc(std::ostringstream &o, const std::string &s) {
        o << '"';
        for (unsigned char c : s) {
            switch (c) {
                case '"': o << "\\\""; break;
                case '\\': o << "\\\\"; break;
                case '\n': o << "\\n"; break;
                case '\r': o << "\\r"; break;
                case '\t': o << "\\t"; break;
                case '\b': o << "\\b"; break;
                case '\f': o << "\\f"; break;
                default:
                    if (c < 0x20) {
                        char buf[8]; snprintf(buf, sizeof(buf), "\\u%04x", c); o << buf;
                    } else o << (char)c;
            }
        }
        o << '"';
    }
    void write(std::ostringstream &o, int indent, int depth) const {
        switch (type) {
            case Null: o << "null"; break;
            case Bool: o << (b ? "true" : "false"); break;
            case Number: {
                char buf[64];
                if (std::isfinite(num)) snprintf(buf, sizeof(buf), "%.10g", num);
                else snprintf(buf, sizeof(buf), "null");
                o << buf;
                break;
            }
            case String: esc(o, str); break;
            case Array: {
                o << '[';
                for (size_t i = 0; i < arr.size(); ++i) {
                    if (i) o << ',';
                    if (indent >= 0) o << '\n' << std::string((depth + 1) * indent, ' ');
                    arr[i].write(o, indent, depth + 1);
                }
                if (indent >= 0 && !arr.empty()) o << '\n' << std::string(depth * indent, ' ');
                o << ']';
                break;
            }
            case Object: {
                o << '{';
                size_t k = 0;
                for (const auto &kv : obj) {
                    if (k++) o << ',';
                    if (indent >= 0) o << '\n' << std::string((depth + 1) * indent, ' ');
                    esc(o, kv.first); o << ':';
                    if (indent >= 0) o << ' ';
                    kv.second.write(o, indent, depth + 1);
                }
                if (indent >= 0 && !obj.empty()) o << '\n' << std::string(depth * indent, ' ');
                o << '}';
                break;
            }
        }
    }
    static bool parse_value(const std::string &s, size_t &i, Json &out, std::string *err) {
        skip_ws(s, i);
        if (i >= s.size()) { if (err) *err = "unexpected end"; return false; }
        char c = s[i];
        if (c == '"') {
            out.type = String; out.str.clear();
            ++i;
            while (i < s.size() && s[i] != '"') {
                if (s[i] == '\\') {
                    ++i;
                    if (i >= s.size()) break;
                    char e = s[i++];
                    switch (e) {
                        case '"': out.str += '"'; break;
                        case '\\': out.str += '\\'; break;
                        case '/': out.str += '/'; break;
                        case 'n': out.str += '\n'; break;
                        case 'r': out.str += '\r'; break;
                        case 't': out.str += '\t'; break;
                        case 'b': out.str += '\b'; break;
                        case 'f': out.str += '\f'; break;
                        case 'u': {
                            if (i + 4 > s.size()) return false;
                            unsigned int cp = (unsigned int)strtoul(s.substr(i, 4).c_str(), nullptr, 16);
                            i += 4;
                            if (cp < 0x80) out.str += (char)cp;
                            else if (cp < 0x800) {
                                out.str += (char)(0xC0 | (cp >> 6));
                                out.str += (char)(0x80 | (cp & 0x3F));
                            } else {
                                out.str += (char)(0xE0 | (cp >> 12));
                                out.str += (char)(0x80 | ((cp >> 6) & 0x3F));
                                out.str += (char)(0x80 | (cp & 0x3F));
                            }
                            break;
                        }
                        default: out.str += e; break;
                    }
                } else out.str += s[i++];
            }
            if (i >= s.size()) { if (err) *err = "unterminated string"; return false; }
            ++i;
            return true;
        }
        if (c == '[') {
            out = array(); ++i;
            skip_ws(s, i);
            if (i < s.size() && s[i] == ']') { ++i; return true; }
            while (i < s.size()) {
                Json v;
                if (!parse_value(s, i, v, err)) return false;
                out.arr.push_back(std::move(v));
                skip_ws(s, i);
                if (i < s.size() && s[i] == ',') { ++i; continue; }
                if (i < s.size() && s[i] == ']') { ++i; return true; }
                if (err) *err = "expected ',' or ']'";
                return false;
            }
            if (err) *err = "unterminated array";
            return false;
        }
        if (c == '{') {
            out = object(); ++i;
            skip_ws(s, i);
            if (i < s.size() && s[i] == '}') { ++i; return true; }
            while (i < s.size()) {
                Json key;
                if (!parse_value(s, i, key, err) || !key.is_str()) {
                    if (err) *err = "expected object key";
                    return false;
                }
                skip_ws(s, i);
                if (i >= s.size() || s[i] != ':') { if (err) *err = "expected ':'"; return false; }
                ++i;
                Json v;
                if (!parse_value(s, i, v, err)) return false;
                out.obj[key.str] = std::move(v);
                skip_ws(s, i);
                if (i < s.size() && s[i] == ',') { ++i; continue; }
                if (i < s.size() && s[i] == '}') { ++i; return true; }
                if (err) *err = "expected ',' or '}'";
                return false;
            }
            if (err) *err = "unterminated object";
            return false;
        }
        if (s.compare(i, 4, "true") == 0) { out = Json(true); i += 4; return true; }
        if (s.compare(i, 5, "false") == 0) { out = Json(false); i += 5; return true; }
        if (s.compare(i, 4, "null") == 0) { out = Json(nullptr); i += 4; return true; }
        size_t start = i;
        if (s[i] == '-' || s[i] == '+') ++i;
        bool digits = false;
        while (i < s.size() && (isdigit((unsigned char)s[i]) || s[i] == '.' || s[i] == 'e' ||
                                s[i] == 'E' || s[i] == '+' || s[i] == '-')) {
            if (isdigit((unsigned char)s[i])) digits = true;
            ++i;
        }
        if (!digits) { if (err) *err = "invalid value"; return false; }
        out = Json(strtod(s.substr(start, i - start).c_str(), nullptr));
        out.type = Number;
        return true;
    }
};

} // namespace ve
#endif
