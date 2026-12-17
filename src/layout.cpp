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

static void validateBits(const Node &field) {
    if (!field.bits)
        return;
    auto [start, width] = *field.bits;
    if (!width || start > UINT64_MAX - width || field.offset != start / 8 ||
        field.size != (start + width - 1) / 8 - start / 8 + 1)
        throw std::invalid_argument("Invalid bit range for " + field.name);
}

void validate(const Node &node) {
    validateBits(node);
    if (!node.size)
        throw std::invalid_argument("Unsupported zero-sized member: " + node.name);
    if (node.alignment && !std::has_single_bit(*node.alignment))
        throw std::invalid_argument("Invalid alignment for " + node.name);
    if (hasBitFields(node) && node.size > UINT64_MAX / 8)
        throw std::overflow_error("Record too large for bit offsets");
    if (!node.arrayElement.empty()) {
        if (node.arrayElement.size() != 1 || node.identity.dimensions.empty())
            throw std::invalid_argument("Invalid array element metadata: " + node.name);
        const auto &element = node.arrayElement.front();
        validate(element);
        uint64_t bytes = element.size;
        for (auto count : node.identity.dimensions) {
            if (!count || count > UINT64_MAX / bytes)
                throw std::invalid_argument("Invalid array dimensions: " + node.name);
            bytes *= count;
        }
        if (bytes != node.size)
            throw std::invalid_argument("Array extent mismatch: " + node.name);
    }
    for (const Node &child : node.children) {
        if (add(child.offset, child.size) > node.size)
            throw std::invalid_argument("Member outside its parent: " + child.name);
        validate(child);
    }
}

bool hasBitFields(const Node &node) {
    return std::any_of(node.children.begin(), node.children.end(),
                       [](const Node &field) { return field.bits.has_value(); });
}

// Use bit units for records with bit-fields. Sharing a byte is not overlap.
Padding padding(const Node &node) {
    uint64_t scale = hasBitFields(node) ? 8 : 1;
    if (node.size > UINT64_MAX / scale)
        throw std::overflow_error("Record too large for bit offsets");
    std::vector<std::pair<uint64_t, uint64_t>> intervals;
    for (const auto &field : node.children) {
        validateBits(field);
        if (field.offset > node.size || field.size > node.size - field.offset)
            throw std::invalid_argument("Member outside its parent: " + field.name);
        uint64_t start = field.bits ? field.bits->offset : field.offset * scale;
        uint64_t width = field.bits ? field.bits->width : field.size * scale;
        intervals.emplace_back(start, add(start, width));
    }
    std::sort(intervals.begin(), intervals.end());
    Padding result;
    uint64_t end = 0;
    for (auto [start, limit] : intervals) {
        if (start < end)
            result.overlap = true;
        else
            result.internal += start - end;
        end = std::max(end, limit);
    }
    result.tail = node.size * scale - end;
    return result;
}

static void checkSupported(const Node &node) {
    if (node.arrayHasBits)
        throw std::invalid_argument("Cannot reorder array containing bit-fields: " + node.name);
    if (node.bits)
        throw std::invalid_argument("Cannot reorder bit-field: " + node.name);
    if (node.suspectedPacking)
        throw std::invalid_argument("Possible packed layout: alignment conflict in " + node.type);
    for (const auto &child : node.children)
        checkSupported(child);
}

// A pragma may cap even an explicit member alignment. A packed attribute
// can instead affect a single member or its nested type.
static void pack(Node &record, uint64_t limit = UINT64_MAX, bool capExplicit = false,
                 const std::string *only = nullptr) {
    uint64_t end = 0;
    uint64_t maximum = 1;
    for (auto &field : record.children) {
        uint64_t alignment = *field.alignment;
        if ((!only || field.name == *only) &&
            (capExplicit || field.source != AlignmentSource::DwarfMember))
            alignment = std::min(alignment, limit);
        maximum = std::max(maximum, alignment);
        field.offset = alignUp(end, alignment);
        end = add(field.offset, field.size);
    }
    record.size = alignUp(end, record.inferred() ? maximum : *record.alignment);
}

// A base or [[no_unique_address]] member may itself end in another
// potentially overlapping subobject. Arrays retain the full element stride.
static uint64_t occupiedEnd(const Node &node) {
    if (node.children.empty() || node.isUnion)
        return node.size;
    uint64_t end = 0;
    for (const auto &child : node.children)
        end = std::max(end, add(child.offset, occupiedEnd(child)));
    return end;
}

static std::string checkPacking(const Node &original, const Node &candidate, ModelMode mode) {
    if (original == candidate)
        return {};
    auto changesLayout = [&](uint64_t limit, bool capExplicit, const std::string *only = nullptr) {
        Node alternative = original;
        pack(alternative, limit, capExplicit, only);
        if (alternative != original)
            return false;
        alternative = candidate;
        pack(alternative, limit, capExplicit, only);
        return alternative != candidate;
    };
    // These constraints apply to every mode, even during exploratory search.
    for (uint64_t limit = 1; limit < *original.alignment; limit *= 2) {
        if (changesLayout(limit, false) || changesLayout(limit, true))
            throw std::invalid_argument("Ambiguous packing: field offsets or size depend on packing. "
                                        "Check with --verify-with <ELF>");
    }
    if (mode == ModelMode::Ordinary)
        return "Ordinary member placement explicitly assumed";
    for (uint64_t limit = 1; limit < *original.alignment; limit *= 2) {
        for (const auto &field : original.children)
            if (limit < *field.alignment && changesLayout(limit, true, &field.name))
                return "Ambiguous packing of member " + field.name;
    }
    // A final unnamed :0 can round the extent beyond the last visible member.
    const auto &newLast = candidate.children.back();
    for (uint64_t boundary : {2, 4, 8, 16}) {
        if (original.size % boundary == 0 && candidate.size % boundary != 0 &&
            alignUp(newLast.offset + newLast.size, boundary) > candidate.size)
            return "Ambiguous trailing zero-width bit-field";
    }
    for (size_t i = 1; i < original.children.size(); ++i) {
        const auto &previous = candidate.children[i - 1];
        // An omitted [[no_unique_address]] can make tail padding reusable.
        const auto end = occupiedEnd(previous);
        if (end < previous.size && alignUp(add(previous.offset, end),
                                           *candidate.children[i].alignment) < candidate.children[i].offset)
            return "Ambiguous reusable member tail padding: " + previous.name;
        // Unnamed zero-width bit-fields may leave no DIE. Test barriers at
        // each declaration boundary that were invisible in the old layout.
        const auto &old = original.children[i - 1];
        // An unnamed nonzero bit-field can occupy any apparent gap.
        if (original.children[i].offset - old.offset - old.size >
            candidate.children[i].offset - previous.offset - previous.size)
            return "Ambiguous hidden bit-field before " + candidate.children[i].name;
        for (uint64_t boundary : {2, 4, 8, 16}) {
            if (alignUp(old.offset + old.size, boundary) <= original.children[i].offset &&
                alignUp(previous.offset + previous.size, boundary) > candidate.children[i].offset)
                return "Ambiguous zero-width bit-field boundary before " + candidate.children[i].name;
        }
    }
    const auto &oldLast = original.children.back();
    if (original.size - oldLast.offset - oldLast.size >
        candidate.size - newLast.offset - newLast.size)
        return "Ambiguous hidden trailing bit-field";
    return {};
}

static bool containsType(const Node &node, const std::string &name) {
    if ((node.recordType.empty() ? node.type : node.recordType) == name)
        return true;
    if (!node.arrayElement.empty() && containsType(node.arrayElement.front(), name))
        return true;
    return std::any_of(node.children.begin(), node.children.end(),
                       [&](const Node &child) { return containsType(child, name); });
}

Prediction predict(const Node &root, const std::string &baseType,
                   const std::vector<std::string> &order, ModelMode mode) {
    validate(root);
    checkSupported(root);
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
        const auto &name = target->recordType.empty() ? target->type : target->recordType;
        for (const auto &child : result.children) {
            if (&child != target && containsType(child, name))
                throw std::invalid_argument("Repeated base type in object: " + name);
        }
    }
    if (target->isUnion)
        throw std::invalid_argument("Cannot model a union as sequential fields");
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
    if (target != &result) {
        if (candidate.size != target->size)
            throw std::invalid_argument("Reordering a base must preserve its size");
        if (padding(candidate).tail != padding(*target).tail)
            throw std::invalid_argument("Reordering a base changes reusable tail padding");
    }
    auto assumption = checkPacking(*target, candidate, mode);
    if (target != &result && occupiedEnd(*target) != occupiedEnd(candidate))
        throw std::invalid_argument("Reordering a base changes nested reusable tail padding");
    if (mode == ModelMode::Strict && !assumption.empty())
        throw std::invalid_argument(assumption + ". Check with --verify-with <ELF>");
    *target = std::move(candidate);
    validate(result);
    return {std::move(result), std::move(assumption)};
}

// Compare declaration trees, allowing the selected fields to move. Geometry
// comes from the second ELF, including any ABI-dependent changes in parents.
void verifyOrder(const Node &original, const Node &compiled, const std::string &base,
                 const std::vector<std::string> &order) {
    validate(original);
    validate(compiled);
    Node expected = original;
    Node *target = &expected;
    if (!base.empty()) {
        target = nullptr;
        for (auto &child : expected.children)
            if (child.kind == Kind::Base && child.type == base)
                target = &child;
        if (!target)
            throw std::invalid_argument("Missing direct base: " + base);
    }
    if (order.size() != target->children.size())
        throw std::invalid_argument("Expected a complete field order");
    std::map<std::string, Node> fields;
    for (const auto &child : target->children)
        if (child.kind != Kind::Field || !fields.emplace(child.name, child).second)
            throw std::invalid_argument("Expected unique direct fields");
    target->children.clear();
    for (const auto &name : order) {
        auto field = fields.extract(name);
        if (!field)
            throw std::invalid_argument("Unknown or repeated field: " + name);
        target->children.push_back(std::move(field.mapped()));
    }
    // A changed base may also appear by value inside another member.
    auto compare = [target](auto &self, const Node &a, const Node &b) -> void {
        if (a.kind != b.kind || a.isUnion != b.isUnion || a.type != b.type || a.name != b.name ||
            a.recordType != b.recordType || a.children.size() != b.children.size() ||
            a.identity != b.identity || a.arrayElement.size() != b.arrayElement.size() ||
            (a.children.empty() && a.arrayElement.empty() && a.size != b.size && !a.bits) ||
            a.bits.has_value() != b.bits.has_value() || (a.bits && a.bits->width != b.bits->width))
            throw std::invalid_argument("Rebuilt ELF does not match requested declaration: " + a.name);
        if (!a.arrayElement.empty())
            self(self, a.arrayElement.front(), b.arrayElement.front());
        const auto &children = !target->recordType.empty() && a.recordType == target->recordType
                                   ? target->children : a.children;
        if (children.size() != b.children.size())
            throw std::invalid_argument("Inconsistent repeated type: " + a.name);
        for (size_t i = 0; i < children.size(); ++i)
            self(self, children[i], b.children[i]);
    };
    compare(compare, expected, compiled);
}

} // namespace ship
