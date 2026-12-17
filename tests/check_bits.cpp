#include "layout.h"

#include <iostream>
#include <stdexcept>

int main() {
    ship::Node record{ship::Kind::Record, "Record", "Record", 0, 1, 1};
    record.children.push_back({ship::Kind::Field, "bits", "unsigned", 0, 1, {}});
    auto &field = record.children.front();
    field.bits = ship::BitField{7, 1};
    ship::validate(record);
    if (ship::padding(record).tail != 0)
        return 1;

    for (ship::BitField invalid : {ship::BitField{7, 2}, {0, 0}, {8, 1}, {UINT64_MAX, 2}}) {
        field.bits = invalid;
        try {
            ship::validate(record);
            std::cerr << "Accepted invalid bit range\n";
            return 1;
        } catch (const std::invalid_argument &) {
        }
        try {
            ship::padding(record);
            std::cerr << "Computed padding for invalid bit range\n";
            return 1;
        } catch (const std::invalid_argument &) {
        }
    }
}
