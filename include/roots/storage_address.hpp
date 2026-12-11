// SPDX-License-Identifier: MIT
#pragma once
#include <cstdint>
#include <limits>

namespace roots::storage {
// Pure file-offset arithmetic, independent of OS, GGML, Vulkan and CUDA.
// Offsets are relative to an opened file and a caller-owned allocation;
// they are neither NVMe LBAs nor process/GPU virtual addresses.
struct extent {
    std::uint64_t file_offset{}, bytes{};
};
struct sector_slot {
    std::uint64_t file_start{}, prefix{}, reserved{}, valid{};
    std::uint64_t allocation_offset{}, tensor_offset{}, end{};
};
constexpr bool power_of_two(std::uint64_t n) noexcept {
    return n != 0 && (n & (n - 1)) == 0;
}
constexpr bool checked_add(std::uint64_t a, std::uint64_t b,
                           std::uint64_t& result) noexcept {
    if (b > std::numeric_limits<std::uint64_t>::max() - a) return false;
    result = a + b;
    return true;
}
constexpr bool align_up(std::uint64_t n, std::uint64_t alignment,
                        std::uint64_t& result) noexcept {
    if (!power_of_two(alignment)) return false;
    return checked_add(n, (alignment - n % alignment) % alignment, result);
}
// Mirrors the sector-envelope design in Roots wds-sector-layout.h.
// Caller must prove actual file identity, I/O alignment, exclusive destination
// ownership, exact tensor byte size and allocation lifetime before doing I/O.
// An incomplete final sector requires a safe tail strategy; valid != reserved
// never authorizes reading past EOF or exposing padding as model data.
constexpr bool plan(extent source, std::uint64_t file_size,
                    std::uint64_t sector, std::uint64_t backend_alignment,
                    std::uint64_t cursor, std::uint64_t capacity,
                    sector_slot& result) noexcept {
    result = {};
    if (!power_of_two(sector) || !power_of_two(backend_alignment) ||
        source.bytes == 0 || source.file_offset > file_size ||
        source.bytes > file_size - source.file_offset) return false;
    const auto start = source.file_offset - source.file_offset % sector;
    const auto prefix = source.file_offset - start;
    if (prefix % backend_alignment != 0) return false;
    const auto alignment = sector > backend_alignment ? sector : backend_alignment;
    std::uint64_t need{}, reserved{}, destination{}, end{}, tensor{};
    if (!checked_add(prefix, source.bytes, need) ||
        !align_up(need, sector, reserved) ||
        !align_up(cursor, alignment, destination) ||
        !checked_add(destination, reserved, end) || end > capacity ||
        !checked_add(destination, prefix, tensor)) return false;
    const auto available = file_size - start;
    result = {start, prefix, reserved, available < reserved ? available : reserved,
              destination, tensor, end};
    return true;
}
} // namespace roots::storage
