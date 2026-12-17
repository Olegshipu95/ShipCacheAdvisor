#include "report.h"

#include <llvm/Support/Format.h>
#include <llvm/Support/JSON.h>
#include <stdexcept>

using namespace llvm;

namespace ship {

static StringRef kindName(Kind kind) {
    switch (kind) {
    case Kind::Base: return "base";
    case Kind::Record: return "record";
    case Kind::Field: return "field";
    }
    throw std::logic_error("Invalid member kind");
}

static StringRef alignmentSource(AlignmentSource source) {
    switch (source) {
    case AlignmentSource::DwarfType: return "dwarf_type";
    case AlignmentSource::DwarfMember: return "dwarf_member";
    case AlignmentSource::Natural: return "inferred_x86_64";
    case AlignmentSource::Members: return "inferred_members";
    case AlignmentSource::Unknown: return "unknown";
    }
    throw std::logic_error("Invalid alignment source");
}

static uint64_t absoluteBitOffset(const Node &node, uint64_t parent) {
    if (parent > (UINT64_MAX - node.bits->offset) / 8)
        throw std::overflow_error("Bit offset exceeds 64 bits");
    return parent * 8 + node.bits->offset;
}

static json::Object lineInfo(Lines lines) {
    return json::Object{{"first", lines.first}, {"last", lines.last}, {"count", lines.count()}};
}

static json::Object exportNode(const Node &node, const Cache &cache, uint64_t parent) {
    uint64_t start = parent + node.offset;
    json::Object object{{"kind", kindName(node.kind)}, {"name", node.name},
                        {"type", node.type}, {"size", node.size}, {"offset", start},
                        {"relative_offset", node.offset}, {"alignment", node.alignment},
                        {"alignment_source", alignmentSource(node.source)},
                        {"alignment_inferred", node.inferred()}, {"fixed", node.fixed},
                        {"lines", lineInfo(cache.lines(start, node.size))}};
    if (node.identity.vectorLanes)
        object["vector_lanes"] = *node.identity.vectorLanes;
    if (node.isUnion)
        object["union"] = true;
    if (node.bits) {
        object["bit_offset"] = absoluteBitOffset(node, parent);
        object["relative_bit_offset"] = node.bits->offset;
        object["bit_size"] = node.bits->width;
    }
    if (!node.children.empty()) {
        object["packing"] = node.suspectedPacking ? "suspected" : "undetermined";
        auto gaps = padding(node);
        object[hasBitFields(node) ? "padding_bits" : "padding"] = json::Object{{"internal", gaps.internal}, {"tail", gaps.tail}};
        object["overlap"] = gaps.overlap;
        json::Array children;
        for (const auto &child : node.children)
            children.push_back(exportNode(child, cache, start));
        object["children"] = std::move(children);
    }
    return object;
}

static void printNode(const Node &node, const Cache &cache, uint64_t parent, unsigned depth) {
    uint64_t start = parent + node.offset;
    auto lines = cache.lines(start, node.size);
    outs() << format_decimal(start, 8) << " " << format_decimal(node.size, 8) << "  ";
    outs().indent(depth * 2) << node.name << " : " << node.type
                            << "  [lines " << lines.first << ".." << lines.last << "]";
    if (node.identity.vectorLanes)
        outs() << "  vector_lanes=" << *node.identity.vectorLanes;
    outs() << "  align=";
    if (node.alignment)
        outs() << *node.alignment;
    else
        outs() << "?";
    outs() << " (" << alignmentSource(node.source) << ")";
    if (node.bits)
        outs() << "  bit_offset=" << absoluteBitOffset(node, parent)
               << " bit_size=" << node.bits->width;
    if (!node.children.empty()) {
        outs() << (node.suspectedPacking ? "  packing=suspected (alignment conflict)"
                                        : "  packing=undetermined");
        auto gaps = padding(node);
        outs() << (hasBitFields(node) ? "  padding (bits): " : "  padding: ") << "internal=" << gaps.internal << ", tail=" << gaps.tail;
        if (gaps.overlap)
            outs() << " (overlap)";
    }
    outs() << '\n';
    for (const auto &child : node.children)
        printNode(child, cache, start, depth + 1);
}

void printReport(const Node &root, const ReportOptions &options) {
    const auto &cache = options.cache;
    auto lines = cache.lines(0, root.size);
    std::optional<Lines> rangeLines;
    if (options.range) {
        auto [offset, length] = *options.range;
        if (!length || offset >= root.size || length > root.size - offset)
            throw std::invalid_argument("Range must be nonempty and inside the object");
        rangeLines = cache.lines(offset, length);
    }
    if (options.json) {
        auto report = exportNode(root, cache, 0);
        report["line_size"] = cache.lineSize;
        report["base_offset"] = cache.baseOffset;
        report["proposed"] = options.proposed;
        if (options.assumed)
            report["assumed_ordinary_members"] = true;
        if (options.exploration) {
            report["model_mode"] = "explore";
            report["requires_verification"] = options.assumed;
            if (options.assumed)
                report["assumption_reason"] = *options.exploration;
        }
        if (options.verified)
            report["verified_order"] = true;
        if (rangeLines)
            report["range"] = json::Object{{"offset", options.range->first},
                                           {"size", options.range->second},
                                           {"lines", lineInfo(*rangeLines)}};
        outs() << formatv("{0:2}", json::Value(std::move(report))) << '\n';
        return;
    }
    outs() << "Type: " << root.type << "\nSize: " << root.size << " bytes\nAlignment: ";
    if (root.alignment)
        outs() << *root.alignment << (root.inferred() ? " bytes (inferred)" : " bytes");
    else
        outs() << "unknown";
    outs() << "\nLayout: " << (options.verified ? "DWARF (verified order)" :
                                options.assumed ? "proposed (ordinary members assumed)" :
                                options.proposed ? "proposed" : "DWARF")
           << "\nCache lines: " << lines.count() << " (line size " << cache.lineSize
           << ", base offset " << cache.baseOffset << ")\n";
    if (options.exploration) {
        if (options.assumed)
            outs() << "Exploration: verification required (" << *options.exploration << ")\n";
        else
            outs() << "Exploration: strict checks passed\n";
    }
    if (rangeLines)
        outs() << "Range: " << options.range->first << ":" << options.range->second
               << " touches " << rangeLines->count() << " cache line(s)\n";
    outs() << "\n  Offset     Size  Member (offsets and sizes in bytes)\n";
    printNode(root, cache, 0, 0);
}

} // namespace ship
