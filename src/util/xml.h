// Small XML reader (elements, attributes, text) for COLLADA files.
// No DTDs, no namespaces handling beyond keeping the prefix in the name.
#pragma once
#include <memory>
#include <string>
#include <vector>

namespace fv::xml {

struct Node {
    std::string name;
    std::vector<std::pair<std::string, std::string>> attrs;
    std::string text;
    std::vector<std::unique_ptr<Node>> children;
    Node* parent = nullptr;

    const std::string* attr(const std::string& k) const;
    std::string get(const std::string& k) const { auto* a = attr(k); return a ? *a : std::string(); }
    const Node* child(const std::string& n) const;
    std::vector<const Node*> all(const std::string& n) const;  // direct children
    void findAll(const std::string& n, std::vector<const Node*>& out) const;  // recursive
    const Node* find(const std::string& n) const;  // first descendant
};

// Throws fv::FormatError on malformed input.
std::unique_ptr<Node> parse(const std::string& text);
std::unique_ptr<Node> parseFile(const std::string& path);

std::string escape(const std::string& s);
std::vector<float> floats(const std::string& s);

}  // namespace fv::xml
