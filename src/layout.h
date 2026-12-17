#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace ship {

enum class Kind { Record, Base, Field };

// All offsets are relative to the immediate parent. Nodes own their data.
struct Node {
    Kind kind;
    std::string name;
    std::string type;
    uint64_t offset;
    uint64_t size;
    std::optional<uint64_t> alignment;
    bool inferred = false;
    bool fixed = false;
    std::vector<Node> children;

    bool operator==(const Node &) const = default;
};

struct Padding {
    uint64_t internal = 0;
    uint64_t tail = 0;
    bool overlap = false;
};

struct Lines {
    uint64_t first;
    uint64_t last;
    uint64_t count() const { return last - first + 1; }
};

struct Cache {
    uint64_t lineSize;
    uint64_t baseOffset;
    Lines lines(uint64_t offset, uint64_t size) const;
};

void validate(const Node &node);
Padding padding(const Node &node);
Node reorder(const Node &root, const std::string &baseType,
             const std::vector<std::string> &order);

} // namespace ship
