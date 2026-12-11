#pragma once

#include <cstdint>
#include <stdexcept>
#include <time.h>

namespace pqx {

inline std::uint64_t monotonic_ns()
{
    timespec now{};
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) {
        throw std::runtime_error("Cannot read monotonic clock");
    }
    return static_cast<std::uint64_t>(now.tv_sec) * 1000000000ULL +
        static_cast<std::uint64_t>(now.tv_nsec);
}

} // namespace pqx
