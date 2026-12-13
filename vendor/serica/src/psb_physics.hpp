// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "serica/psb_document.hpp"
#include <array>
#include <map>
#include <memory>
#include <string_view>
#include <vector>

namespace serica::psb {
using PhysicsPoints = std::map<std::string, std::array<float, 2>, std::less<>>;
using PhysicsValues = std::map<std::string, float, std::less<>>;

// Each Player owns its controllers, including the authored initial positions
// and velocities. A copied Player gets independent first-tick and solver state.
class Physics {
public:
    explicit Physics(const PsbValue& metadata);
    ~Physics();
    Physics(const Physics&);
    Physics(Physics&&) noexcept;
    Physics& operator=(Physics&&) noexcept;
    Physics& operator=(const Physics&);
    bool empty() const noexcept;
    void reset(); // Step and Skip restore the loaded controller snapshots.
    void start_wind(float start, float goal, float speed, float low, float high);
    void stop_wind() noexcept;
    void assign_controls(const Physics& source);
    void set_outer_force(std::string_view group, float x, float y, float duration, float easing, bool append = false);
    std::array<float, 2> outer_force(std::string_view group) const noexcept;
    void advance(float frames, const PhysicsPoints& points, float player_x, float player_y,
                 float hair_scale, float bust_scale, float player_scale = 1.f,
                 float parts_scale = 1.f, float rotation = 0.f, float outer_rotation = 0.f);
    // Unique point labels referenced by the ordered controls.
    std::vector<std::string> point_labels() const;
    const PhysicsValues& variables() const noexcept;
    PsbValue state() const;
    void restore(const PsbValue&);
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace serica::psb
