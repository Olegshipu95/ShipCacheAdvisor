#include "dwarf_reader.h"

#include <llvm/Support/CommandLine.h>
#include <llvm/Support/InitLLVM.h>
#include "report.h"
#include <stdexcept>

using namespace llvm;

int main(int argc, char **argv) {
    InitLLVM init(argc, argv);
    cl::SubCommand inspectCommand("inspect", "Read a structure or class layout from ELF/DWARF");
    cl::opt<std::string> input(cl::Positional, cl::Required, cl::desc("<ELF>"),
                               cl::sub(inspectCommand));
    cl::opt<std::string> type("type", cl::Required, cl::value_desc("name"),
                              cl::desc("Short or qualified C++ type name"),
                              cl::sub(inspectCommand));
    cl::opt<bool> json("json", cl::desc("Export the report as JSON"), cl::sub(inspectCommand));
    cl::opt<unsigned> lineSize("line-size", cl::init(64), cl::desc("Cache line size in bytes"),
                               cl::sub(inspectCommand));
    cl::opt<unsigned> baseOffset("base-offset", cl::init(0), cl::desc("Object offset in first line"),
                                 cl::sub(inspectCommand));
    cl::opt<std::string> range("range", cl::desc("Access range in bytes: offset:length"),
                               cl::sub(inspectCommand));
    cl::opt<std::string> order("order", cl::desc("Complete comma-separated field permutation"),
                               cl::sub(inspectCommand));
    cl::opt<std::string> base("base", cl::desc("Qualified direct base type to reorder"),
                              cl::sub(inspectCommand));
    cl::OptionCategory options("ShipCacheAdvisor options");
    cl::HideUnrelatedOptions(options);
    cl::ParseCommandLineOptions(argc, argv, "ShipCacheAdvisor\n");
    if (!inspectCommand || type.empty()) {
        errs() << "Usage: ship-cache-advisor inspect <ELF> --type <name>\n";
        return 2;
    }
    auto result = ship::inspect(input.getValue(), type.getValue());
    if (!result) {
        logAllUnhandledErrors(result.takeError(), errs(), "ship-cache-advisor: ");
        return 1;
    }
    try {
        ship::validate(*result);
        ship::ReportOptions report{{lineSize, baseOffset}, {}, json, order.getNumOccurrences() > 0};
        if (range.getNumOccurrences()) {
            auto [offset, length] = StringRef(range.getValue()).split(':');
            uint64_t start, size;
            if (offset.getAsInteger(10, start) || length.getAsInteger(10, size))
                throw std::invalid_argument("Expected --range offset:length in bytes");
            report.range = {start, size};
        }
        if (base.getNumOccurrences() && (base.empty() || !report.proposed))
            throw std::invalid_argument("--base requires a type name and --order");
        if (report.proposed) {
            SmallVector<StringRef> names;
            StringRef(order.getValue()).split(names, ',');
            std::vector<std::string> fields;
            for (auto name : names)
                fields.push_back(name.trim().str());
            *result = ship::reorder(*result, base.getValue(), fields);
        }
        ship::printReport(*result, report);
    } catch (const std::exception &error) {
        errs() << "ship-cache-advisor: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
