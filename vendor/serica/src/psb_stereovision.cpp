// SPDX-License-Identifier: GPL-3.0-or-later
#include "psb_stereovision.hpp"
#include <cmath>

namespace serica::psb {
Stereovision::Stereovision(const PsbModel& model, const Pose& initial) {
    const auto& metadata = model.primary_archive().metadata;
    const auto* format = metadata.find("format");
    const auto* control = metadata.find("stereovisionControl");
    const auto* names = control ? control->find("variableMatchList") : nullptr;
    if (!format || format->kind != PsbValue::Kind::string || format->string != "emote" ||
        !names || names->array.empty())
        return;
    const auto ranges = motion_variable_ranges(model, initial);
    for (const auto& name : names->array) {
        if (name.kind != PsbValue::Kind::string) continue;
        const auto found = ranges.find(name.string.c_str());
        if (found != ranges.end() && found->second[0] < found->second[1])
            bindings_.try_emplace(found->first, Binding{found->second});
    }
    if (const auto* mirror = metadata.find("mirror"))
        mirrored_ = (mirror->kind == PsbValue::Kind::boolean && mirror->boolean) ||
                    (mirror->kind == PsbValue::Kind::integer && mirror->integer != 0) ||
                    (mirror->kind == PsbValue::Kind::real && mirror->real != 0);
}

void Stereovision::assign(Settings value) noexcept {
    settings_ = value;
    dirty_ = true;
}
void Stereovision::set_volume(float value) noexcept {
    if (settings_.volume == value) return;
    settings_.volume = value;
    dirty_ = true;
}
void Stereovision::set_parallax(float value) noexcept {
    if (settings_.parallax == value) return;
    settings_.parallax = value;
    dirty_ = true;
}

void Stereovision::update_parameters() {
    // Rev3294 0x7a046c. Two screens are fixed at Native Init, including the
    // rounded subtract after adding the span to each eye's lower endpoint.
    const float shift = settings_.parallax * settings_.volume;
    for (auto& [name, binding] : bindings_) {
        const auto [lower, upper] = binding.range;
        const float span = upper - lower;
        const float eye_shift = shift * span;
        const float eye_span = (1.f - shift) * span;
        const float reciprocal = 1.f / span;
        for (unsigned i = 0; i < binding.eyes.size(); ++i) {
            const float start = lower + eye_shift * float(1 - i);
            const float width = (start + eye_span) - start;
            const float scale = reciprocal * width;
            const float offset = start - lower * scale;
            if (!std::isfinite(scale) || !std::isfinite(offset))
                throw PsbError(PsbErrorCode::invalid, "E-mote stereovision exceeds finite binary32 range");
            binding.eyes[i] = {scale, offset};
        }
    }
    dirty_ = false;
}

std::optional<Pose> Stereovision::apply(Pose& primary) {
    if (!settings_.enabled || bindings_.empty()) return std::nullopt;
    if (dirty_) update_parameters();
    Pose secondary = primary;
    for (const auto& [name, binding] : bindings_) {
        const auto main = primary.variables.find(name);
        if (main == primary.variables.end()) continue;
        const auto map = [value = main->second](const Affine& eye) {
            const float result = value * eye.scale + eye.offset;
            if (!std::isfinite(result))
                throw PsbError(PsbErrorCode::invalid, "non-finite E-mote stereo variable");
            return result;
        };
        main->second = map(binding.eyes[mirrored_ ? 1 : 0]);
        secondary.variables.at(name) = map(binding.eyes[mirrored_ ? 0 : 1]);
    }
    return secondary;
}
} // namespace serica::psb
