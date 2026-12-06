// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "psb_document.hpp"

#include <array>
#include <memory>
#include <optional>

namespace serica {

struct PsbScreen {
    // Zero denotes an unspecified canvas axis. The host chooses a fallback.
    std::uint32_t width = 0, height = 0;
    double origin_x = 0, origin_y = 0;
};

struct PsbIcon {
    std::uint32_t left = 0, top = 0, width = 0, height = 0;
    double origin_x = 0, origin_y = 0;
    std::optional<double> zorder;
};

struct PsbTexture {
    std::uint32_t width = 0, height = 0, truncated_width = 0, truncated_height = 0;
    std::uint32_t chunk_index = 0;
    std::string type;
    std::vector<std::uint8_t> rgba;
    std::vector<std::uint8_t> bc3;
};

struct PsbAtlas {
    PsbTexture texture;
    std::map<std::string, PsbIcon, std::less<>> icons;
};

struct PsbVariableKey {
    double time = 0;
    int type = 0;
    // A terminal frame in the source can explicitly have null content.
    struct Content { double value, easing; };
    std::optional<Content> content;
};
struct PsbVariableTrack {
    std::string label;
    std::vector<PsbVariableKey> frames;
};
struct PsbTimeline {
    std::string label;
    int diff = 0;
    double last_time = 0, loop_begin = 0, loop_end = 0;
    std::vector<PsbVariableTrack> variables;
};

struct PsbModel {
    PsbScreen screen;
    double scale = 1;
    std::array<std::uint8_t, 4> clear_color{};
    std::string base_chara, base_motion;
    // src and icon form a pair: labels alone need not identify an atlas.
    std::map<std::string, PsbAtlas, std::less<>> sources;
    std::vector<PsbTimeline> timelines;
    // Preserve the structured metadata and full motion trees, including
    // parameter mappings, coordinate modes, sparse frame content and mesh.
    PsbValue metadata, object;
    // Optional root easing table. A mesh's cc selects an entry by index.
    std::vector<PsbValue> easing;
    std::vector<std::vector<std::uint8_t>> extra_chunks;
    PsbValue source_icon_renames;
    std::size_t archive_structure_bytes = 0;

    // A composed player retains the registered archives in input order.
    // Its last archive supplies player metadata. Each archive owns its own
    // motion trees, easing table and atlas storage.
    std::vector<std::shared_ptr<const PsbModel>> archives;
    const PsbModel& primary_archive() const noexcept {
        return archives.empty() ? *this : *archives.back();
    }
};

// BC3 blocks are in row-major order. Returns straight, top-left RGBA8 pixels.
std::vector<std::uint8_t> decode_psb_bc3(std::uint32_t width, std::uint32_t height,
                                        const std::vector<std::uint8_t>& blocks);
// Decode the full atlas storage rectangle. For uncompressed textures the
// root PSB spec selects the serialized channel layout independently of the host.
std::vector<std::uint8_t> decode_psb_texture(std::uint32_t width, std::uint32_t height,
    std::string_view type, std::string_view spec, const std::vector<std::uint8_t>& bytes);
// Convert a decoded split-alpha atlas in place. Both halves use the original
// RGBA row pitch. The right half and any unpaired final column are preserved.
void convert_psb_ast_rgba8(std::uint32_t width, std::uint32_t height, std::vector<std::uint8_t>& rgba);
enum class PsbAtlasStorage { decoded, retain_bc3 };
enum class PsbArchiveRole { standalone, primary, library };
std::size_t psb_texture_rgba_bytes(const PsbTexture& texture);
namespace psb { bool has_base_motion(const PsbModel&); }
// An integer texture type resolves through string-table entry zero.
PsbModel read_psb_model(const std::vector<std::uint8_t>& bytes, const PsbParseOptions& options = {},
                        PsbAtlasStorage storage = PsbAtlasStorage::decoded,
                        PsbArchiveRole role = PsbArchiveRole::standalone);

} // namespace serica
