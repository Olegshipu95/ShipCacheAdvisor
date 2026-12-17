#include "dwarf_reader.h"

#include <llvm/DebugInfo/DWARF/DWARFContext.h>
#include <llvm/Object/ELFObjectFile.h>
#include <map>

using namespace llvm;
using namespace llvm::dwarf;

namespace {

std::string spelling(DWARFDie die) {
    std::string name;
    raw_string_ostream stream(name);
    dumpTypeQualifiedName(die, stream);
    return name;
}

bool aliasOrQualifier(Tag tag) {
    return tag == DW_TAG_typedef || tag == DW_TAG_const_type ||
           tag == DW_TAG_volatile_type || tag == DW_TAG_restrict_type;
}

bool indirect(Tag tag) {
    return tag == DW_TAG_pointer_type || tag == DW_TAG_reference_type ||
           tag == DW_TAG_rvalue_reference_type;
}

// LLVM prints a type-unit definition outside its namespace even when the
// declaration is qualified. Preserve declarator syntax and typedef spelling.
std::string qualifiedName(DWARFDie die) {
    auto leaf = die;
    for (unsigned i = 0; leaf && i < 64; ++i) {
        auto tag = leaf.getTag();
        if (tag == DW_TAG_typedef || (!aliasOrQualifier(tag) && !indirect(tag) &&
                                     tag != DW_TAG_array_type))
            break;
        leaf = leaf.resolveReferencedType(DW_AT_type);
    }
    auto name = spelling(die);
    if (!leaf)
        return name;
    auto decl = leaf.getAttributeValueAsReferencedDie(DW_AT_specification);
    if (!decl)
        return name;
    auto qualified = spelling(decl);
    if (leaf == die)
        return qualified;
    auto shortName = spelling(leaf);
    auto pos = name.find(shortName);
    if (!shortName.empty() && pos != std::string::npos && name.find(qualified) == std::string::npos)
        name.replace(pos, shortName.size(), qualified);
    return name;
}

// Follow only type edges. A self-referential Node* stops at Node, and even
// malformed alias cycles cannot cause unbounded traversal.
Error readReferences(DWARFDie type, ship::TypeIdentity &id) {
    for (unsigned depth = 0; depth < 64; ++depth) {
        auto next = type.resolveReferencedType(DW_AT_type);
        if (!next) {
            if (type.find(DW_AT_type))
                return createStringError("Unresolved referenced type");
            return Error::success(); // void* or an enum without DW_AT_type
        }
        type = next;
        auto tag = type.getTag();
        if (tag == DW_TAG_typedef)
            continue;
        bool wrapper = indirect(tag) || aliasOrQualifier(tag);
        id.references.push_back({tag, wrapper ? std::string{} : qualifiedName(type),
                                 toUnsigned(type.find(DW_AT_encoding), 0),
                                 tag == DW_TAG_base_type || tag == DW_TAG_enumeration_type
                                     ? toUnsigned(type.find(DW_AT_byte_size), 0) : 0});
        if (!wrapper && tag != DW_TAG_enumeration_type && tag != DW_TAG_array_type)
            return Error::success();
    }
    return createStringError("Recursive or excessively deep referenced type");
}

bool localType(DWARFDie die) {
    for (unsigned depth = 0; die && depth < 128; ++depth) {
        if (auto decl = die.getAttributeValueAsReferencedDie(DW_AT_specification)) {
            die = decl;
            continue;
        }
        switch (die.getTag()) {
        case DW_TAG_subprogram:
        case DW_TAG_inlined_subroutine:
        case DW_TAG_lexical_block:
            return true;
        default:
            die = die.getParent();
        }
    }
    return bool(die);
}

// Fixed-width DWARF constants such as data1(199) must not be sign-extended.
std::optional<__int128> bound(DWARFDie range, Attribute attr) {
    auto value = range.find(attr);
    if (!value)
        return {};
    if (value->getForm() == DW_FORM_sdata || value->getForm() == DW_FORM_implicit_const)
        return value->getAsSignedConstant();
    return value->getAsUnsignedConstant();
}

Expected<uint64_t> storageSize(DWARFDie type, StringRef name, ship::TypeIdentity &id,
                               unsigned depth = 0) {
    if (!type || depth >= 64)
        return createStringError("Unresolved or recursive type for " + name);
    switch (type.getTag()) {
    case DW_TAG_typedef:
    case DW_TAG_const_type:
    case DW_TAG_volatile_type:
    case DW_TAG_restrict_type:
        if (type.getTag() != DW_TAG_typedef)
            id.qualifiers.push_back(type.getTag());
        return storageSize(type.resolveReferencedType(DW_AT_type), name, id, depth + 1);
    case DW_TAG_array_type: {
        const bool vector = type.find(DW_AT_GNU_vector).has_value();
        uint64_t countProduct = 1;
        bool found = false;
        for (auto range : type.children()) {
            if (range.getTag() != DW_TAG_subrange_type)
                continue;

            auto count = bound(range, DW_AT_count);
            if (!range.find(DW_AT_count)) {
                auto upper = bound(range, DW_AT_upper_bound);
                auto lower = bound(range, DW_AT_lower_bound);
                // GCC may encode the upper bound of a zero-length array as UINT64_MAX.
                if (upper && *upper != UINT64_MAX && (lower || !range.find(DW_AT_lower_bound)))
                    count = *upper - lower.value_or(0) + 1;
            }
            if (!count || *count <= 0)
                return createStringError("Unknown or zero array bound for " + name);
            if (*count > UINT64_MAX / countProduct)
                return createStringError("Array size overflow for " + name);
            auto length = static_cast<uint64_t>(*count);
            if (vector) {
                if (id.vectorLanes)
                    return createStringError("Unexpected vector dimensions for " + name);
                id.vectorLanes = length;
            } else {
                id.dimensions.push_back(length);
            }
            countProduct *= length;
            found = true;
        }
        if (!found)
            return createStringError("Missing array dimensions for " + name);
        auto element = storageSize(type.resolveReferencedType(DW_AT_type), name, id, depth + 1);
        if (!element)
            return element.takeError();
        if (*element > UINT64_MAX / countProduct)
            return createStringError("Array size overflow for " + name);
        uint64_t bytes = countProduct * *element;
        if (auto size = toUnsigned(type.find(DW_AT_byte_size))) {
            // Clang can store three vector lanes in four lanes of storage.
            if (*size < bytes || (!vector && *size != bytes))
                return createStringError("Inconsistent array size for " + name);
            return *size;
        }
        return bytes;
    }
    default:
        if (indirect(type.getTag()) || type.getTag() == DW_TAG_enumeration_type) {
            if (Error error = readReferences(type, id))
                return error;
        }
        if (!indirect(type.getTag()))
            id.name = qualifiedName(type);
        id.tag = type.getTag();
        id.encoding = toUnsigned(type.find(DW_AT_encoding), 0);
        if (auto size = type.getTypeSize(type.getDwarfUnit()->getAddressByteSize()))
            return *size;
        return createStringError("Missing or dynamic size for " + name);
    }
}

// A byte size alone does not determine alignment. Limit the fallback to
// ordinary x86-64 scalar types, following aliases and array element types.
std::optional<uint64_t> naturalAlignment(DWARFDie type) {
    for (unsigned depth = 0; type && depth < 64; ++depth) {
        if (auto alignment = toUnsigned(type.find(DW_AT_alignment)))
            return alignment;
        switch (type.getTag()) {
        case DW_TAG_array_type:
            if (type.find(DW_AT_GNU_vector))
                return {};
            [[fallthrough]];
        case DW_TAG_typedef:
        case DW_TAG_const_type:
        case DW_TAG_volatile_type:
        case DW_TAG_restrict_type:
            type = type.resolveReferencedType(DW_AT_type);
            break;
        case DW_TAG_base_type:
        case DW_TAG_enumeration_type:
        case DW_TAG_pointer_type:
        case DW_TAG_reference_type:
        case DW_TAG_rvalue_reference_type: {
            auto size = type.getTypeSize(type.getDwarfUnit()->getAddressByteSize());
            if (type.getTag() == DW_TAG_base_type) {
                switch (toUnsigned(type.find(DW_AT_encoding), 0)) {
                case DW_ATE_complex_float:
                    if (size == 8 || size == 16 || size == 32)
                        return *size / 2;
                    return {};
                case DW_ATE_float:
                case DW_ATE_signed:
                case DW_ATE_unsigned:
                case DW_ATE_signed_char:
                case DW_ATE_unsigned_char:
                case DW_ATE_boolean:
                case DW_ATE_UTF:
                    break;
                default:
                    return {};
                }
            }
            if (size && (*size == 1 || *size == 2 || *size == 4 || *size == 8))
                return size;
            return {};
        }
        default:
            return {};
        }
    }
    return {};
}

Expected<ship::BitField> readBits(DWARFDie member, uint64_t typeSize) {
    auto width = toUnsigned(member.find(DW_AT_bit_size));
    if (!width || !*width || *width > UINT64_MAX - 14)
        return createStringError("Invalid bit-field width");
    if (auto start = toUnsigned(member.find(DW_AT_data_bit_offset)))
        return ship::BitField{*start, *width};

    // DW_AT_bit_offset counts from the high-order end of the storage unit.
    auto location = toUnsigned(member.find(DW_AT_data_member_location));
    if (!location && member.getParent().getTag() == DW_TAG_union_type)
        location = 0;
    auto legacy = member.find(DW_AT_bit_offset);
    uint64_t bytes = toUnsigned(member.find(DW_AT_byte_size), typeSize);
    if (!location || !legacy || !bytes)
        return createStringError("Unsupported legacy bit-field location");

    // GCC uses signed offsets for packed fields spanning a storage unit.
    // Keep unsigned fixed-width forms positive, even when their high bit is set.
    __int128 displacement;
    if (legacy->getForm() == DW_FORM_sdata)
        displacement = *legacy->getAsSignedConstant();
    else if (auto offset = legacy->getAsUnsignedConstant())
        displacement = *offset;
    else
        return createStringError("Invalid DW_AT_bit_offset");
    __int128 start = static_cast<__int128>(*location) * 8;
    if (member.getDwarfUnit()->isLittleEndian())
        start += static_cast<__int128>(bytes) * 8 - displacement - *width;
    else
        start += displacement;
    if (start < 0 || start > UINT64_MAX - *width)
        return createStringError("Legacy bit-field outside the address space");
    return ship::BitField{static_cast<uint64_t>(start), *width};
}

void checkAlignment(ship::Node &parent, bool x86) {
    uint64_t maximum = 1;
    bool complete = !parent.children.empty();
    for (const auto &child : parent.children) {
        if (!child.alignment || !*child.alignment || child.bits) {
            complete = false;
            continue;
        }
        maximum = std::max(maximum, *child.alignment);
        if (child.offset % *child.alignment || parent.size % *child.alignment ||
            (parent.alignment && *parent.alignment < *child.alignment))
            parent.suspectedPacking = true;
    }
    if (x86 && !parent.alignment && complete && !parent.suspectedPacking) {
        parent.alignment = maximum;
        parent.source = ship::AlignmentSource::Members;
    }
}

void collectArrayConstraints(const ship::Node &element, ship::Node &array) {
    array.arrayHasBits |= element.bits.has_value() || element.arrayHasBits;
    array.suspectedPacking |= element.suspectedPacking;
    for (const auto &child : element.children)
        collectArrayConstraints(child, array);
}

Error readEntries(DWARFDie record, ship::Node &parent, bool x86, unsigned depth);

Error readArray(DWARFDie type, ship::Node &child, bool x86, unsigned depth) {
    // Resolve multidimensional arrays and aliases without materializing
    // every element. Retain one declaration tree for verification.
    DWARFDie element = type;
    for (unsigned i = 0; i < 64 && element; ++i) {
        auto tag = element.getTag();
        if (tag != DW_TAG_array_type && tag != DW_TAG_typedef &&
            tag != DW_TAG_const_type && tag != DW_TAG_volatile_type &&
            tag != DW_TAG_restrict_type)
            break;
        element = element.resolveReferencedType(DW_AT_type);
    }
    if (!element)
        return createStringError("Unresolved array element for " + Twine(child.name));
    if (element.getTag() == DW_TAG_structure_type || element.getTag() == DW_TAG_class_type ||
        element.getTag() == DW_TAG_union_type) {
        auto elementSize = toUnsigned(element.find(DW_AT_byte_size));
        if (!elementSize)
            return createStringError("Incomplete array element: " + Twine(child.name));
        auto elementName = qualifiedName(element);
        ship::Node item{ship::Kind::Record, elementName, elementName, 0,
                        *elementSize, toUnsigned(element.find(DW_AT_alignment))};
        item.recordType = elementName;
        if (Error error = readEntries(element, item, x86, depth + 1))
            return error;
        collectArrayConstraints(item, child);
        child.fixed |= child.arrayHasBits;
        if (!child.alignment && item.alignment) {
            child.alignment = item.alignment;
            child.source = item.inferred() ? ship::AlignmentSource::Members
                                           : ship::AlignmentSource::DwarfType;
        }
        child.arrayElement.push_back(std::move(item));
    }
    return Error::success();
}

Error readEntries(DWARFDie record, ship::Node &parent, bool x86, unsigned depth) {
    parent.isUnion = record.getTag() == DW_TAG_union_type;
    if (depth > 64)
        return createStringError("Excessive nesting in " + Twine(parent.type));

    for (DWARFDie member : record.children()) {
        bool isBase = member.getTag() == DW_TAG_inheritance;
        if (!isBase && member.getTag() != DW_TAG_member)
            continue;
        if (toUnsigned(member.find(DW_AT_declaration), 0))
            continue; // Static data members have no storage in an instance.

        const char *memberName = member.getShortName();
        std::string name = isBase ? "<base>" : (memberName ? memberName : "<anonymous>");

        DWARFDie type = member.resolveReferencedType(DW_AT_type);
        if (!type)
            return createStringError("Missing type for " + Twine(name));
        auto offset = toUnsigned(member.find(DW_AT_data_member_location));
        if (record.getTag() == DW_TAG_union_type && !member.find(DW_AT_data_member_location))
            offset = 0;
        ship::TypeIdentity identity;
        auto storage = storageSize(type, name, identity);
        if (!storage)
            return storage.takeError();
        uint64_t size = *storage;
        std::optional<ship::BitField> bits;
        if (member.find(DW_AT_bit_size) || member.find(DW_AT_data_bit_offset) ||
            member.find(DW_AT_bit_offset)) {
            auto field = readBits(member, size);
            if (!field)
                return field.takeError();
            bits = *field;
            offset = bits->offset / 8;
            size = (bits->offset % 8 + bits->width + 7) / 8;
        }
        if (!offset || !size)
            return createStringError("Missing or dynamic offset/size for " + Twine(name));
        auto alignment = toUnsigned(member.find(DW_AT_alignment));
        ship::Node child{isBase ? ship::Kind::Base : ship::Kind::Field,
                         name, qualifiedName(type), *offset, size, alignment};
        child.identity = std::move(identity);
        child.bits = bits;
        child.fixed = isBase || bits || !memberName || member.find(DW_AT_artificial).has_value();
        if (alignment) {
            child.source = ship::AlignmentSource::DwarfMember;
        } else if (!bits) {
            child.alignment = toUnsigned(type.find(DW_AT_alignment));
            if (child.alignment)
                child.source = ship::AlignmentSource::DwarfType;
        }
        // Preserve the displayed typedef while inspecting its underlying record.
        for (unsigned i = 0; i < 64 && !bits; ++i) {
            auto tag = type.getTag();
            if (tag != DW_TAG_typedef && tag != DW_TAG_const_type &&
                tag != DW_TAG_volatile_type && tag != DW_TAG_restrict_type)
                break;
            type = type.resolveReferencedType(DW_AT_type);
            if (!type)
                return createStringError("Unresolved alias for " + Twine(name));
            if (!child.alignment) {
                child.alignment = toUnsigned(type.find(DW_AT_alignment));
                if (child.alignment)
                    child.source = ship::AlignmentSource::DwarfType;
            }
        }
        if (type.getTag() == DW_TAG_array_type) {
            if (Error error = readArray(type, child, x86, depth))
                return error;
        }
        if (type.getTag() == DW_TAG_structure_type || type.getTag() == DW_TAG_class_type ||
            type.getTag() == DW_TAG_union_type) {
            child.recordType = qualifiedName(type);
            if (Error error = readEntries(type, child, x86, depth + 1))
                return error;
        } else if (x86 && !child.alignment && !bits) {
            child.alignment = naturalAlignment(type);
            if (child.alignment)
                child.source = ship::AlignmentSource::Natural;
        }
        parent.children.push_back(std::move(child));
    }
    checkAlignment(parent, x86);
    return Error::success();
}

} // namespace

Expected<ship::Node> ship::inspect(StringRef path, StringRef typeName) {
    auto binary = object::ObjectFile::createObjectFile(path);
    if (!binary)
        return createFileError(path, binary.takeError());
    auto *elf = dyn_cast<object::ELFObjectFileBase>(binary->getBinary());
    if (!elf)
        return createStringError("Expected an ELF object: " + path);

    auto context = DWARFContext::create(*elf);
    if (context->normal_units().empty())
        return createStringError("No embedded DWARF compilation units. Rebuild with -g.");

    // Headers can emit the same definition in several translation units.
    std::map<std::string, std::vector<DWARFDie>> matches;
    std::vector<DWARFDie> locals;
    bool exact = typeName.consume_front("::");
    for (const auto &unit : context->normal_units()) {
        for (const auto &entry : unit->dies()) {
            if (entry.getTag() != DW_TAG_structure_type && entry.getTag() != DW_TAG_class_type &&
                entry.getTag() != DW_TAG_union_type && entry.getTag() != DW_TAG_typedef)
                continue;
            DWARFDie die(unit.get(), &entry);
            const char *name = die.getShortName();
            if (!name || !typeName.ends_with(name) || toUnsigned(die.find(DW_AT_declaration), 0))
                continue;
            auto record = die;
            for (unsigned i = 0; i < 64 && record && aliasOrQualifier(record.getTag()); ++i)
                record = record.resolveReferencedType(DW_AT_type);
            if (!record || (record.getTag() != DW_TAG_structure_type &&
                            record.getTag() != DW_TAG_class_type && record.getTag() != DW_TAG_union_type) ||
                toUnsigned(record.find(DW_AT_declaration), 0))
                continue;
            if (localType(die)) {
                if (!exact && typeName == name)
                    locals.push_back(record);
                continue;
            }
            std::string fullName = qualifiedName(die);
            if ((!exact && typeName == name) || typeName == fullName)
                matches[fullName].push_back(record);
        }
    }
    if (matches.empty()) {
        if (locals.empty())
            return createStringError("No structure, class or union definition found for " + typeName);
        if (locals.size() > 1)
            return createStringError("Ambiguous local type: " + typeName);
        matches[typeName.str()].push_back(locals.front());
    } else if (matches.size() > 1 || !locals.empty()) {
        std::string message = "Ambiguous type. Specify a qualified name:";
        for (const auto &match : matches)
            message += "\n  ::" + match.first;
        if (!locals.empty())
            message += "\n  A local type also matches and has no global selector.";
        return createStringError(message);
    }

    const auto &[name, definitions] = *matches.begin();
    std::optional<Node> result;
    for (DWARFDie die : definitions) {
        auto size = toUnsigned(die.find(DW_AT_byte_size));
        if (!size)
            return createStringError("Missing byte size for " + Twine(name));
        Node current{Kind::Record, name, name, 0, *size, toUnsigned(die.find(DW_AT_alignment))};
        // Keep the requested alias for display but compare the actual root declaration.
        current.recordType = qualifiedName(die);
        if (current.alignment)
            current.source = AlignmentSource::DwarfType;
        if (Error error = readEntries(die, current, elf->getArch() == Triple::x86_64, 0))
            return error;
        if (result && *result != current)
            return createStringError("Conflicting DWARF definitions for " + Twine(name));
        result = std::move(current);
    }
    return std::move(*result);
}
