// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "emote_surface_producer.hpp"
#include <functional>
#include <string_view>

namespace serica {
struct PsbModel;
class EmotePlayer;
class PsbFrameRenderer;
std::string capture_psb_player(const EmotePlayer&);
void restore_psb_player(EmotePlayer&, std::string_view);
bool psb_player_supports(std::string_view name, const PsbFrameRenderer* renderer = nullptr) noexcept;
// Each producer owns independent playback state. Explicit surface clones can
// share immutable decoded atlases, never mutable variables or timeline cursors.
std::unique_ptr<EmoteSurfaceProducer> make_psb_surface_producer(std::shared_ptr<const PsbModel> model,
                                                                std::function<std::uint32_t()> clock_ms,
                                                                std::shared_ptr<PsbFrameRenderer> renderer = {});
} // namespace serica
