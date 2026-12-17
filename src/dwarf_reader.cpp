#include "dwarf_reader.h"

#include <llvm/DebugInfo/DWARF/DWARFContext.h>
#include <llvm/Object/ELFObjectFile.h>
#include <map>

using namespace llvm;
using namespace llvm::dwarf;

namespace {

std::string qualifiedName(DWARFDie die) {
    std::string name;
    raw_string_ostream stream(name);
    dumpTypeQualifiedName(die, stream);
    return name;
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
            type = type.getAttributeValueAsReferencedDie(DW_AT_type);
            break;
        case DW_TAG_base_type:
        case DW_TAG_enumeration_type:
        case DW_TAG_pointer_type:
        case DW_TAG_reference_type:
        case DW_TAG_rvalue_reference_type: {
            auto size = type.getTypeSize(type.getDwarfUnit()->getAddressByteSize());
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

Error readEntries(DWARFDie record, ship::Node &parent, bool x86, unsigned depth) {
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
        if (member.find(DW_AT_bit_size) || member.find(DW_AT_data_bit_offset))
            return createStringError("Unsupported bit-field: " + Twine(name));

        DWARFDie type = member.getAttributeValueAsReferencedDie(DW_AT_type);
        if (!type)
            return createStringError("Missing type for " + Twine(name));
        auto offset = toUnsigned(member.find(DW_AT_data_member_location));
        auto size = type.getTypeSize(member.getDwarfUnit()->getAddressByteSize());
        if (!offset || !size)
            return createStringError("Missing or dynamic offset/size for " + Twine(name));
        auto alignment = toUnsigned(member.find(DW_AT_alignment));
        if (!alignment)
            alignment = toUnsigned(type.find(DW_AT_alignment));
        ship::Node child{isBase ? ship::Kind::Base : ship::Kind::Field,
                         name, qualifiedName(type), *offset, *size, alignment};
        child.fixed = isBase || !memberName || member.find(DW_AT_artificial).has_value();
        if (type.getTag() == DW_TAG_structure_type || type.getTag() == DW_TAG_class_type) {
            if (Error error = readEntries(type, child, x86, depth + 1))
                return error;
        } else if (x86 && !alignment) {
            child.alignment = naturalAlignment(type);
            child.inferred = child.alignment.has_value();
        }
        parent.children.push_back(std::move(child));
    }
    if (x86 && !parent.alignment && !parent.children.empty()) {
        uint64_t maximum = 1;
        for (const auto &child : parent.children) {
            if (!child.alignment || !*child.alignment || child.offset % *child.alignment)
                return Error::success();
            maximum = std::max(maximum, *child.alignment);
        }
        if (parent.size % maximum == 0) {
            parent.alignment = maximum;
            parent.inferred = true;
        }
    }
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
    if (context->getNumCompileUnits() == 0)
        return createStringError("No embedded DWARF compilation units. Rebuild with -g.");

    // Headers can emit the same definition in several translation units.
    std::map<std::string, std::vector<DWARFDie>> matches;
    typeName.consume_front("::");
    for (const auto &unit : context->compile_units()) {
        for (const auto &entry : unit->dies()) {
            if (entry.getTag() != DW_TAG_structure_type && entry.getTag() != DW_TAG_class_type)
                continue;
            DWARFDie die(unit.get(), &entry);
            const char *name = die.getShortName();
            if (!name || !typeName.ends_with(name) || toUnsigned(die.find(DW_AT_declaration), 0))
                continue;
            std::string fullName = qualifiedName(die);
            if (typeName == name || typeName == fullName)
                matches[fullName].push_back(die);
        }
    }
    if (matches.empty())
        return createStringError("No structure or class definition found for " + typeName);
    if (matches.size() > 1) {
        std::string message = "Ambiguous type. Specify a qualified name:";
        for (const auto &match : matches)
            message += "\n  " + match.first;
        return createStringError(message);
    }

    const auto &[name, definitions] = *matches.begin();
    std::optional<Node> result;
    for (DWARFDie die : definitions) {
        auto size = toUnsigned(die.find(DW_AT_byte_size));
        if (!size)
            return createStringError("Missing byte size for " + Twine(name));
        Node current{Kind::Record, name, name, 0, *size, toUnsigned(die.find(DW_AT_alignment))};
        if (Error error = readEntries(die, current, elf->getArch() == Triple::x86_64, 0))
            return error;
        if (result && *result != current)
            return createStringError("Conflicting DWARF definitions for " + Twine(name));
        result = std::move(current);
    }
    return std::move(*result);
}
