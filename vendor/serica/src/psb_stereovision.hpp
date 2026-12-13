// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "psb_compositor.hpp"

namespace serica::psb {
class Stereovision {
public:
    struct Settings {
        bool enabled = false;
        float volume = 1;
        float parallax = 0.2f;
        std::uint32_t screen = 0;
    };

    Stereovision(const PsbModel&, const Pose& initial);
    const Settings& settings() const noexcept { return settings_; }
    void assign(Settings value) noexcept;
    void set_enabled(bool value) noexcept { settings_.enabled = value; }
    void set_screen(std::uint32_t value) noexcept { settings_.screen = value; }
    void set_volume(float value) noexcept;
    void set_parallax(float value) noexcept;
    // When two views are active, transform the main pose in place and return
    // its independently selected second eye.
    std::optional<Pose> apply(Pose& primary);
private:
    struct Affine { float scale, offset; };
    struct Binding {
        std::array<float, 2> range;
        std::array<Affine, 2> eyes{};
    };
    Settings settings_;
    std::map<std::string, Binding, std::less<>> bindings_;
    bool mirrored_ = false;
    bool dirty_ = true;

    void update_parameters();
};
} // namespace serica::psb
