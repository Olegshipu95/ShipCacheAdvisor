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

static json::Object lineInfo(Lines lines) {
    return json::Object{{"first", lines.first}, {"last", lines.last}, {"count", lines.count()}};
}

static json::Object exportNode(const Node &node, const Cache &cache, uint64_t parent) {
    uint64_t start = parent + node.offset;
    json::Object object{{"kind", kindName(node.kind)}, {"name", node.name},
                        {"type", node.type}, {"size", node.size}, {"offset", start},
                        {"relative_offset", node.offset}, {"alignment", node.alignment},
                        {"alignment_inferred", node.inferred}, {"fixed", node.fixed},
                        {"lines", lineInfo(cache.lines(start, node.size))}};
    if (!node.children.empty()) {
        auto gaps = padding(node);
        object["padding"] = json::Object{{"internal", gaps.internal}, {"tail", gaps.tail}};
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
    outs() << format_decimal(start, 8) << format_decimal(node.size, 8) << "  ";
    outs().indent(depth * 2) << node.name << " : " << node.type
                            << "  [lines " << lines.first << ".." << lines.last << "]";
    if (!node.children.empty()) {
        auto gaps = padding(node);
        outs() << "  padding: internal=" << gaps.internal << ", tail=" << gaps.tail;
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
        if (rangeLines)
            report["range"] = json::Object{{"offset", options.range->first},
                                           {"size", options.range->second},
                                           {"lines", lineInfo(*rangeLines)}};
        outs() << formatv("{0:2}", json::Value(std::move(report))) << '\n';
        return;
    }
    outs() << "Type: " << root.type << "\nSize: " << root.size << " bytes\nAlignment: ";
    if (root.alignment)
        outs() << *root.alignment << (root.inferred ? " bytes (inferred)" : " bytes");
    else
        outs() << "unknown";
    outs() << "\nLayout: " << (options.proposed ? "proposed" : "DWARF")
           << "\nCache lines: " << lines.count() << " (line size " << cache.lineSize
           << ", base offset " << cache.baseOffset << ")\n";
    if (rangeLines)
        outs() << "Range: " << options.range->first << ":" << options.range->second
               << " touches " << rangeLines->count() << " cache line(s)\n";
    outs() << "\n  Offset    Size  Member (offsets and sizes in bytes)\n";
    printNode(root, cache, 0, 0);
}

} // namespace ship
