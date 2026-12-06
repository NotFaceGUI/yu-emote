// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "serica/psb_model.h"

namespace serica::psb {
using CombinedPatch = std::array<float, 32>;
// The null publication at all neutral indices clears the dynamic override.
std::optional<CombinedPatch> combined_patch(
    const PsbModel& model, const PsbValue& layer,
    const std::map<std::string, float, std::less<>>& variables);
bool mesh_samples_changed(const PsbValue& layer,
    const std::map<std::string, float, std::less<>>& before,
    const std::map<std::string, float, std::less<>>& after);
} // namespace serica::psb
