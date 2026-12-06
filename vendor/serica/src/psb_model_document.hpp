// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "serica/psb_document.hpp"

namespace serica::psb {
// The model decoder also needs string-table entry zero when a legacy texture
// descriptor supplies a non-string type. The public DOM retains its wire kind.
PsbDocument read_model_document(const std::vector<std::uint8_t>& bytes,
                                const PsbParseOptions& options, std::string& legacy_type);
}
