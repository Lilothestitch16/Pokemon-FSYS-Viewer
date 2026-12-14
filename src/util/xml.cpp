#include "util/xml.h"

#include <cstdlib>
#include <fstream>
#include <sstream>

#include "util/binary.h"

namespace fv::xml {

const std::string* Node::attr(const std::string& k) const {
    for (auto& a : attrs) if (a.first == k) return &a.second;
    return nullptr;
}
const Node* Node::child(const std::string& n) const {
    for (auto& c : children) if (c->name == n) return c.get();
    return nullptr;
}
std::vector<const Node*> Node::all(const std::string& n) const {
    std::vector<const Node*> r;
    for (auto& c : children) if (c->name == n) r.push_back(c.get());
    return r;
}
void Node::findAll(const std::string& n, std::vector<const Node*>& out) const {
    for (auto& c : children) {
        if (c->name == n) out.push_back(c.get());
        c->findAll(n, out);
    }
}
const Node* Node::find(const std::string& n) const {
    for (auto& c : children) {
        if (c->name == n) return c.get();
        if (const Node* r = c->find(n)) return r;
    }
    return nullptr;
}

namespace {
std::string unescape(const std::string& s) {
    if (s.find('&') == std::string::npos) return s;
    std::string r;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] != '&') { r += s[i]; continue; }
        size_t e = s.find(';', i);
        if (e == std::string::npos) { r += s[i]; continue; }
        std::string ent = s.substr(i + 1, e - i - 1);
        if (ent == "lt") r += '<';
        else if (ent == "gt") r += '>';
        else if (ent == "amp") r += '&';
        else if (ent == "quot") r += '"';
        else if (ent == "apos") r += '\'';
        else if (!ent.empty() && ent[0] == '#') {
            unsigned long cp = ent.size() > 1 && (ent[1] == 'x' || ent[1] == 'X') ? std::strtoul(ent.c_str() + 2, nullptr, 16)
                                                                                 : std::strtoul(ent.c_str() + 1, nullptr, 10);
            if (cp < 0x80) r += char(cp);
            else if (cp < 0x800) { r += char(0xC0 | (cp >> 6)); r += char(0x80 | (cp & 0x3F)); }
            else if (cp < 0x10000) { r += char(0xE0 | (cp >> 12)); r += char(0x80 | ((cp >> 6) & 0x3F)); r += char(0x80 | (cp & 0x3F)); }
            else { r += char(0xF0 | (cp >> 18)); r += char(0x80 | ((cp >> 12) & 0x3F)); r += char(0x80 | ((cp >> 6) & 0x3F)); r += char(0x80 | (cp & 0x3F)); }
        } else { r += s.substr(i, e - i + 1); }
        i = e;
    }
    return r;
}
bool isSpace(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
}  // namespace

std::unique_ptr<Node> parse(const std::string& s) {
    auto root = std::make_unique<Node>();
    root->name = "#document";
    Node* cur = root.get();
    size_t i = 0, n = s.size();
    if (n >= 3 && uint8_t(s[0]) == 0xEF && uint8_t(s[1]) == 0xBB && uint8_t(s[2]) == 0xBF) i = 3;
    while (i < n) {
        if (s[i] != '<') {
            size_t e = s.find('<', i);
            if (e == std::string::npos) e = n;
            cur->text += unescape(s.substr(i, e - i));
            i = e;
            continue;
        }
        if (s.compare(i, 4, "<!--") == 0) {
            size_t e = s.find("-->", i + 4);
            if (e == std::string::npos) throw FormatError("XML: unterminated comment");
            i = e + 3;
            continue;
        }
        if (s.compare(i, 9, "<![CDATA[") == 0) {
            size_t e = s.find("]]>", i + 9);
            if (e == std::string::npos) throw FormatError("XML: unterminated CDATA");
            cur->text += s.substr(i + 9, e - i - 9);
            i = e + 3;
            continue;
        }
        if (s.compare(i, 2, "<?") == 0 || s.compare(i, 2, "<!") == 0) {
            size_t e = s.find('>', i);
            if (e == std::string::npos) throw FormatError("XML: unterminated declaration");
            i = e + 1;
            continue;
        }
        if (s.compare(i, 2, "</") == 0) {
            size_t e = s.find('>', i);
            if (e == std::string::npos) throw FormatError("XML: unterminated end tag");
            std::string nm = s.substr(i + 2, e - i - 2);
            while (!nm.empty() && isSpace(nm.back())) nm.pop_back();
            if (nm != cur->name || !cur->parent) throw FormatError("XML: mismatched </" + nm + ">");
            cur = cur->parent;
            i = e + 1;
            continue;
        }
        // start tag
        size_t j = i + 1;
        while (j < n && !isSpace(s[j]) && s[j] != '>' && s[j] != '/') ++j;
        auto node = std::make_unique<Node>();
        node->name = s.substr(i + 1, j - i - 1);
        node->parent = cur;
        bool selfClose = false;
        for (;;) {
            while (j < n && isSpace(s[j])) ++j;
            if (j >= n) throw FormatError("XML: unterminated tag <" + node->name + ">");
            if (s[j] == '>') { ++j; break; }
            if (s[j] == '/' && j + 1 < n && s[j + 1] == '>') { selfClose = true; j += 2; break; }
            size_t k = j;
            while (k < n && s[k] != '=' && !isSpace(s[k]) && s[k] != '>') ++k;
            std::string key = s.substr(j, k - j);
            while (k < n && isSpace(s[k])) ++k;
            if (k >= n || s[k] != '=') throw FormatError("XML: attribute without value in <" + node->name + ">");
            ++k;
            while (k < n && isSpace(s[k])) ++k;
            if (k >= n || (s[k] != '"' && s[k] != '\'')) throw FormatError("XML: unquoted attribute in <" + node->name + ">");
            char q = s[k];
            size_t e = s.find(q, k + 1);
            if (e == std::string::npos) throw FormatError("XML: unterminated attribute");
            node->attrs.emplace_back(key, unescape(s.substr(k + 1, e - k - 1)));
            j = e + 1;
        }
        Node* raw = node.get();
        cur->children.push_back(std::move(node));
        if (!selfClose) cur = raw;
        i = j;
    }
    if (cur != root.get()) throw FormatError("XML: unclosed <" + cur->name + ">");
    return root;
}

std::unique_ptr<Node> parseFile(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) throw FormatError("cannot open " + path);
    std::stringstream ss;
    ss << f.rdbuf();
    return parse(ss.str());
}

std::string escape(const std::string& s) {
    std::string r;
    for (char c : s) {
        switch (c) {
            case '<': r += "&lt;"; break;
            case '>': r += "&gt;"; break;
            case '&': r += "&amp;"; break;
            case '"': r += "&quot;"; break;
            default: r += c;
        }
    }
    return r;
}

std::vector<float> floats(const std::string& s) {
    std::vector<float> r;
    const char* p = s.c_str();
    char* e = nullptr;
    for (;;) {
        while (*p && isSpace(*p)) ++p;
        if (!*p) break;
        float v = std::strtof(p, &e);
        if (e == p) { ++p; continue; }
        r.push_back(v);
        p = e;
    }
    return r;
}

}  // namespace fv::xml
