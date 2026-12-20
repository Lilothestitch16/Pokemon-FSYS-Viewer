// Small JSON reader (for glTF).
#pragma once
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace fv::json {

struct Value {
    enum Type { Null, Bool, Number, String, Array, Object } type = Null;
    bool b = false;
    double n = 0;
    std::string s;
    std::vector<Value> a;
    std::map<std::string, Value> o;

    bool has(const std::string& k) const { return type == Object && o.count(k); }
    const Value& operator[](const std::string& k) const;
    const Value& operator[](size_t i) const;
    size_t size() const { return type == Array ? a.size() : type == Object ? o.size() : 0; }
    double num(double def = 0) const { return type == Number ? n : type == Bool ? (b ? 1 : 0) : def; }
    int integer(int def = -1) const { return type == Number ? int(n) : def; }
    const std::string& str() const { return s; }
    // convenience: member k as number / int / string with a default
    double num(const std::string& k, double def) const { return has(k) ? (*this)[k].num(def) : def; }
    int integer(const std::string& k, int def) const { return has(k) ? (*this)[k].integer(def) : def; }
    std::string str(const std::string& k, const std::string& def = "") const { return has(k) && (*this)[k].type == String ? (*this)[k].s : def; }
};

// Throws fv::FormatError on malformed input.
Value parse(const std::string& text);

}  // namespace fv::json
