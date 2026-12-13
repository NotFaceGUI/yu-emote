// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "serica/emote_player.hpp"
#include "serica/psb_model.h"
#include "serica/psb_player.hpp"
#include <cstdint>

namespace serica {
struct GlesRuntimeApiV1;
// Consumers and provider use the same public SDK, C++ ABI and shared runtime.
// The ABI discovery symbol itself uses C linkage. Tables live for the module lifetime.
inline constexpr std::uint32_t runtime_abi_v1 = 1;
struct RuntimeApiV1 {
    std::uint32_t version;
    std::uint32_t size;
    decltype(&read_psb_model) read_model;
    decltype(&psb::has_base_motion) has_base_motion;
    decltype(&make_psb_surface_producer) make_producer;
    decltype(&capture_psb_player) capture;
    decltype(&restore_psb_player) restore;
    decltype(&psb_player_supports) supports;
    decltype(&emote_player_methods) methods;
    EmotePlayerHandle (*borrow)(const EmotePlayer&);
    EmotePlayer& (*resolve)(const EmotePlayerHandle&);
    const GlesRuntimeApiV1* gles;
};
}
extern "C" const serica::RuntimeApiV1* serica_query_runtime_api(std::uint32_t version) noexcept;
