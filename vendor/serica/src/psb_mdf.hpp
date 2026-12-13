// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

namespace serica::psb {
std::vector<std::uint8_t> inflate_mdf(const std::vector<std::uint8_t>& bytes, std::size_t limit);
}
