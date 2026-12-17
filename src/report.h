#pragma once

#include "layout.h"
#include <utility>

namespace ship {

struct ReportOptions {
    Cache cache;
    std::optional<std::pair<uint64_t, uint64_t>> range;
    bool json;
    bool proposed;
    bool assumed = false;
    bool verified = false;
    std::optional<std::string> exploration;
};

void printReport(const Node &root, const ReportOptions &options);

} // namespace ship
