#pragma once

#include <array>
#include <vector>

namespace pqx {

using JointPositions = std::array<double, 6>;
using EncoderPositions = std::array<int, 6>;
using ActionChunk = std::vector<JointPositions>;

} // namespace pqx
