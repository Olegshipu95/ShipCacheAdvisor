#include "layout.h"

#include <algorithm>
#include <bit>
#include <limits>
#include <map>
#include <stdexcept>

namespace ship {

static uint64_t add(uint64_t a, uint64_t b) {
    if (b > std::numeric_limits<uint64_t>::max() - a)
        throw std::overflow_error("Layout exceeds the address space");
    return a + b;
}

static uint64_t alignUp(uint64_t offset, uint64_t alignment) {
    return add(offset, (alignment - offset % alignment) % alignment);
}

Lines Cache::lines(uint64_t offset, uint64_t size) const {
    if (!std::has_single_bit(lineSize) || baseOffset >= lineSize || !size)
        throw std::invalid_argument("Expected a power-of-two line size, base offset within the line and nonempty range");
    uint64_t start = add(baseOffset, offset);
    return {start / lineSize, add(start, size - 1) / lineSize};
}

void validate(const Node &node) {
    if (!node.size)
        throw std::invalid_argument("Unsupported zero-sized member: " + node.name);
    if (node.alignment && !std::has_single_bit(*node.alignment))
        throw std::invalid_argument("Invalid alignment for " + node.name);
    for (const Node &child : node.children) {
        if (add(child.offset, child.size) > node.size)
            throw std::invalid_argument("Member outside its parent: " + child.name);
        validate(child);
    }
}

Padding padding(const Node &node) {
    Padding result;
    std::vector<const Node *> fields;
    for (const auto &child : node.children)
        fields.push_back(&child);
    std::sort(fields.begin(), fields.end(), [](auto a, auto b) {
        return a->offset < b->offset;
    });
    uint64_t end = 0;
    for (auto field : fields) {
        if (field->offset < end)
            result.overlap = true;
        else
            result.internal += field->offset - end;
        end = std::max(end, add(field->offset, field->size));
    }
    result.tail = node.size - end;
    return result;
}

static void pack(Node &record) {
    uint64_t end = 0;
    for (auto &field : record.children) {
        field.offset = alignUp(end, *field.alignment);
        end = add(field.offset, field.size);
    }
    record.size = alignUp(end, *record.alignment);
}

Node reorder(const Node &root, const std::string &baseType,
             const std::vector<std::string> &order) {
    validate(root);
    Node result = root;
    Node *target = &result;
    if (!baseType.empty()) {
        target = nullptr;
        for (auto &child : result.children) {
            if (child.kind == Kind::Base && child.type == baseType)
                target = &child;
        }
        if (!target || padding(root).overlap)
            throw std::invalid_argument("Expected a non-overlapping direct base: " + baseType);
    }
    if (!target->alignment || target->children.empty() || padding(*target).overlap)
        throw std::invalid_argument("Cannot model alignment or overlapping members of " + target->type);

    std::map<std::string, const Node *> fields;
    for (const Node &field : target->children) {
        if (field.fixed || !field.alignment || *field.alignment > *target->alignment)
            throw std::invalid_argument("Fixed member or uncertain alignment: " + field.name);
        if (!fields.emplace(field.name, &field).second)
            throw std::invalid_argument("Ambiguous member: " + field.name);
    }

    // Reject packed or ABI-specific records unless ordinary placement reproduces them.
    Node candidate = *target;
    pack(candidate);
    if (candidate != *target)
        throw std::invalid_argument("Natural alignment does not reproduce the original layout");

    candidate.children.clear();
    for (const auto &name : order) {
        auto it = fields.find(name);
        if (it == fields.end())
            throw std::invalid_argument("Unknown or repeated field: " + name);
        candidate.children.push_back(*it->second);
        fields.erase(it);
    }
    if (!fields.empty())
        throw std::invalid_argument("Missing field: " + fields.begin()->first);
    pack(candidate);
    if (target != &result && candidate.size != target->size)
        throw std::invalid_argument("Reordering a base must preserve its size");
    *target = std::move(candidate);
    validate(result);
    return result;
}

} // namespace ship
