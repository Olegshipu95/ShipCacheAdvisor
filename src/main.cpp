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
    cl::opt<std::string> lineSize("line-size", cl::init("64"), cl::desc("Cache line size in bytes"),
                               cl::sub(inspectCommand));
    cl::opt<std::string> baseOffset("base-offset", cl::init("0"), cl::desc("Object offset in first line"),
                                 cl::sub(inspectCommand));
    cl::opt<std::string> range("range", cl::desc("Access range in bytes: offset:length"),
                               cl::sub(inspectCommand));
    cl::opt<std::string> order("order", cl::desc("Complete comma-separated field permutation"),
                               cl::sub(inspectCommand));
    cl::opt<std::string> base("base", cl::desc("Qualified direct base type to reorder"),
                              cl::sub(inspectCommand));
    cl::opt<bool> explore("explore", cl::desc("Evaluate conditional candidates and report assumptions"),
                          cl::sub(inspectCommand));
    cl::opt<bool> ordinary("assume-ordinary-members", cl::desc("Assume ordinary member placement"),
                           cl::sub(inspectCommand));
    cl::opt<std::string> rebuilt("verify-with", cl::desc("Read the requested order from a rebuilt ELF"),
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
        uint64_t line, offsetBytes;
        if (StringRef(lineSize.getValue()).getAsInteger(10, line) ||
            StringRef(baseOffset.getValue()).getAsInteger(10, offsetBytes))
            throw std::invalid_argument("Expected decimal --line-size and --base-offset");
        ship::ReportOptions report{{line, offsetBytes}, {}, json, order.getNumOccurrences() > 0};
        if ((explore || ordinary || rebuilt.getNumOccurrences()) && !report.proposed)
            throw std::invalid_argument("--explore, --assume-ordinary-members and --verify-with require --order");
        if ((explore && ordinary) || ((explore || ordinary) && rebuilt.getNumOccurrences()))
            throw std::invalid_argument("Choose only one of --explore, --assume-ordinary-members and --verify-with");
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
            if (rebuilt.getNumOccurrences()) {
                auto compiled = ship::inspect(rebuilt.getValue(), type.getValue());
                if (!compiled) {
                    logAllUnhandledErrors(compiled.takeError(), errs(), "ship-cache-advisor: ");
                    return 1;
                }
                ship::verifyOrder(*result, *compiled, base.getValue(), fields);
                *result = std::move(*compiled);
                report.proposed = false;
                report.verified = true;
            } else {
                auto mode = explore ? ship::ModelMode::Explore :
                            ordinary ? ship::ModelMode::Ordinary : ship::ModelMode::Strict;
                auto prediction = ship::predict(*result, base.getValue(), fields, mode);
                *result = std::move(prediction.layout);
                report.assumed = ordinary || !prediction.assumption.empty();
                if (explore)
                    report.exploration = std::move(prediction.assumption);
            }
        }
        ship::printReport(*result, report);
    } catch (const std::exception &error) {
        errs() << "ship-cache-advisor: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
