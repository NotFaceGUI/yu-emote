// SPDX-License-Identifier: GPL-3.0-or-later
#include "serica/runtime_api.hpp"
#ifdef SERICA_RUNTIME_GLES
#include "serica/gles_context.hpp"
#endif

extern "C" const serica::RuntimeApiV1* serica_query_runtime_api(std::uint32_t version) noexcept {
    using namespace serica;
#ifdef SERICA_RUNTIME_GLES
    static const GlesRuntimeApiV1 graphics{&make_psb_gles_context};
    constexpr auto gles = &graphics;
#else
    constexpr const GlesRuntimeApiV1* gles = nullptr;
#endif
    static const RuntimeApiV1 api{
        runtime_abi_v1, sizeof(RuntimeApiV1), &read_psb_model, &psb::has_base_motion,
        &make_psb_surface_producer, &capture_psb_player, &restore_psb_player, &psb_player_supports,
        &emote_player_methods, [](const EmotePlayer& p) { return p.borrowed_handle(); },
        [](const EmotePlayerHandle& h) -> EmotePlayer& { return h.resolve(); }, gles
    };
    return version == api.version ? &api : nullptr;
}
