#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace ship {

enum class Kind { Record, Base, Field };

enum class AlignmentSource { Unknown, DwarfType, DwarfMember, Natural, Members };

struct BitField {
    uint64_t offset; // Relative to the parent in bits.
    uint64_t width;
    bool operator==(const BitField &) const = default;
};

// A reference chain ends at a named record, without expanding its members.
struct TypeLink {
    unsigned tag;
    std::string name;
    uint64_t encoding;
    uint64_t byteSize;
    bool operator==(const TypeLink &) const = default;
};

// Separate the resolved declaration from its display spelling (e.g. typedef).
struct TypeIdentity {
    std::string name;
    uint64_t encoding = 0;
    unsigned tag = 0;
    std::vector<unsigned> qualifiers;
    std::vector<TypeLink> references;
    std::vector<uint64_t> dimensions;
    std::optional<uint64_t> vectorLanes;
    bool operator==(const TypeIdentity &) const = default;
};

// All byte offsets are relative to the immediate parent. Nodes own their data.
struct Node {
    Kind kind;
    std::string name;
    std::string type;
    uint64_t offset;
    uint64_t size;
    std::optional<uint64_t> alignment;
    AlignmentSource source = AlignmentSource::Unknown;
    std::optional<BitField> bits;
    bool suspectedPacking = false;
    bool fixed = false;
    std::vector<Node> children;
    // Canonical record name survives typedefs. Arrays keep their element type.
    std::string recordType;
    bool arrayHasBits = false;
    bool isUnion = false;
    TypeIdentity identity;
    // At most one representative record, independent of the array length.
    std::vector<Node> arrayElement;

    bool inferred() const {
        return source == AlignmentSource::Natural || source == AlignmentSource::Members;
    }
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
bool hasBitFields(const Node &node);
enum class ModelMode { Strict, Ordinary, Explore };

struct Prediction {
    Node layout;
    // Empty when strict checks passed. A conditional candidate needs verification.
    std::string assumption;
};

Prediction predict(const Node &root, const std::string &baseType,
                   const std::vector<std::string> &order, ModelMode mode = ModelMode::Strict);
void verifyOrder(const Node &original, const Node &compiled, const std::string &base,
                 const std::vector<std::string> &order);

} // namespace ship
