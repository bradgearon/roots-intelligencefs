// SPDX-License-Identifier: MIT
#include <roots/storage_address.hpp>
#include <iostream>
#include <limits>
using namespace roots::storage;
constexpr bool checks() {
    sector_slot s{};
    if (!plan({4224, 8000}, 16384, 4096, 128, 1, 32768, s)) return false;
    if (s.file_start != 4096 || s.prefix != 128 || s.reserved != 8192 ||
        s.valid != 8192 || s.allocation_offset != 4096 ||
        s.tensor_offset != 4224 || s.end != 12288) return false;
    if (!plan({8192, 100}, 8292, 4096, 256, 0, 4096, s) ||
        s.valid != 100 || s.reserved != 4096) return false;
    if (!plan({8192, 4096}, 16384, 4096, 8192, 1, 16384, s) ||
        s.allocation_offset != 8192 || s.tensor_offset != 8192) return false;
    if (plan({4128, 64}, 8192, 4096, 128, 0, 8192, s)) return false;
    if (s.reserved != 0) return false;
    if (plan({8192, 101}, 8292, 4096, 256, 0, 8192, s)) return false;
    if (plan({0, 0}, 8192, 4096, 128, 0, 8192, s)) return false;
    if (plan({0, 1}, 8192, 0, 128, 0, 8192, s)) return false;
    if (plan({0, 1}, 8192, 3072, 128, 0, 8192, s)) return false;
    if (plan({0, 1}, 8192, 4096, 3, 0, 8192, s)) return false;
    if (plan({0, 4097}, 8192, 4096, 128, 0, 4096, s)) return false;
    constexpr auto max = std::numeric_limits<std::uint64_t>::max();
    if (plan({max-10, 11}, max, 4096, 1, 0, max, s)) return false;
    if (plan({0, 4096}, 8192, 4096, 1, max-1, max, s)) return false;
    if (plan({0, 1}, 8192, 4096, 1, max-4095, max, s)) return false;
    if (plan({0, max}, max, 4096, 1, 0, max, s)) return false;
    return true;
}
static_assert(checks(), "storage address invariants");
int main() {
    if (!checks()) return 1;
    std::cout << "Storage address arithmetic: bounds, alignment, EOF and overflow checks passed\n";
}
