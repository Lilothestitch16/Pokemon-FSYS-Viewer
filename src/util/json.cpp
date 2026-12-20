#include "util/json.h"

#include <cstdlib>

#include "util/binary.h"

namespace fv::json {

static const Value kNull;

const Value& Value::operator[](const std::string& k) const {
    if (type != Object) return kNull;
    auto it = o.find(k);
    return it == o.end() ? kNull : it->second;
}
const Value& Value::operator[](size_t i) const { return type == Array && i < a.size() ? a[i] : kNull; }

namespace {

struct P {
    const std::string& t;
    size_t i = 0;
    int depth = 0;
    [[noreturn]] void fail(const char* what) { throw FormatError(std::string("JSON: ") + what + " at byte " + std::to_string(i)); }
    void ws() { while (i < t.size() && (t[i] == ' ' || t[i] == '\t' || t[i] == '\n' || t[i] == '\r')) ++i; }
    void utf8(std::string& o, unsigned cp) {
        if (cp < 0x80) o += char(cp);
        else if (cp < 0x800) { o += char(0xC0 | (cp >> 6)); o += char(0x80 | (cp & 0x3F)); }
        else if (cp < 0x10000) { o += char(0xE0 | (cp >> 12)); o += char(0x80 | ((cp >> 6) & 0x3F)); o += char(0x80 | (cp & 0x3F)); }
        else { o += char(0xF0 | (cp >> 18)); o += char(0x80 | ((cp >> 12) & 0x3F)); o += char(0x80 | ((cp >> 6) & 0x3F)); o += char(0x80 | (cp & 0x3F)); }
    }
    unsigned hex4() {
        if (i + 4 > t.size()) fail("bad \\u escape");
        unsigned v = unsigned(std::strtoul(t.substr(i, 4).c_str(), nullptr, 16));
        i += 4;
        return v;
    }
    std::string string() {
        if (t[i] != '"') fail("expected string");
        ++i;
        std::string o;
        while (i < t.size() && t[i] != '"') {
            char c = t[i++];
            if (c != '\\') { o += c; continue; }
            if (i >= t.size()) fail("bad escape");
            char e = t[i++];
            switch (e) {
                case 'n': o += '\n'; break;
                case 't': o += '\t'; break;
                case 'r': o += '\r'; break;
                case 'b': o += '\b'; break;
                case 'f': o += '\f'; break;
                case 'u': {
                    unsigned cp = hex4();
                    if (cp >= 0xD800 && cp < 0xDC00 && i + 6 <= t.size() && t[i] == '\\' && t[i + 1] == 'u') {
                        i += 2;
                        unsigned lo = hex4();
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    }
                    utf8(o, cp);
                    break;
                }
                default: o += e;
            }
        }
        if (i >= t.size()) fail("unterminated string");
        ++i;
        return o;
    }
    Value value() {
        if (++depth > 512) fail("nesting too deep");
        ws();
        if (i >= t.size()) fail("unexpected end");
        Value v;
        char c = t[i];
        if (c == '{') {
            v.type = Value::Object;
            ++i;
            ws();
            if (i < t.size() && t[i] == '}') { ++i; --depth; return v; }
            for (;;) {
                ws();
                std::string k = string();
                ws();
                if (i >= t.size() || t[i] != ':') fail("expected ':'");
                ++i;
                v.o[k] = value();
                ws();
                if (i < t.size() && t[i] == ',') { ++i; continue; }
                if (i < t.size() && t[i] == '}') { ++i; break; }
                fail("expected ',' or '}'");
            }
        } else if (c == '[') {
            v.type = Value::Array;
            ++i;
            ws();
            if (i < t.size() && t[i] == ']') { ++i; --depth; return v; }
            for (;;) {
                v.a.push_back(value());
                ws();
                if (i < t.size() && t[i] == ',') { ++i; continue; }
                if (i < t.size() && t[i] == ']') { ++i; break; }
                fail("expected ',' or ']'");
            }
        } else if (c == '"') {
            v.type = Value::String;
            v.s = string();
        } else if (t.compare(i, 4, "true") == 0) { v.type = Value::Bool; v.b = true; i += 4; }
        else if (t.compare(i, 5, "false") == 0) { v.type = Value::Bool; i += 5; }
        else if (t.compare(i, 4, "null") == 0) { i += 4; }
        else {
            const char* s = t.c_str() + i;
            char* e = nullptr;
            v.n = std::strtod(s, &e);
            if (e == s) fail("unexpected character");
            v.type = Value::Number;
            i += size_t(e - s);
        }
        --depth;
        return v;
    }
};

}  // namespace

Value parse(const std::string& text) {
    P p{text};
    if (text.size() >= 3 && uint8_t(text[0]) == 0xEF && uint8_t(text[1]) == 0xBB && uint8_t(text[2]) == 0xBF) p.i = 3;
    Value v = p.value();
    p.ws();
    if (p.i != text.size()) p.fail("trailing data");
    return v;
}

}  // namespace fv::json
