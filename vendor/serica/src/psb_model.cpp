// SPDX-License-Identifier: GPL-3.0-or-later
#include "serica/psb_model.h"
#include "serica/images.hpp"
#include "psb_model_document.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace serica {
namespace {
using Kind = PsbValue::Kind;
using Pixel = std::array<std::uint8_t, 4>;
constexpr std::size_t max_model_rgba_bytes = 256u * 1024u * 1024u;

[[noreturn]] void invalid(const std::string& message) {
    throw PsbError(PsbErrorCode::invalid, message.c_str());
}

const PsbValue& expect_kind(const PsbValue& value, Kind kind, const char* name) {
    if (value.kind != kind) invalid(std::string("PSB model: invalid ") + name);
    return value;
}

const PsbValue& field(const PsbValue& owner, const char* key) {
    const auto* value = owner.find(key);
    if (!value) invalid(std::string("PSB model: missing ") + key);
    return *value;
}

const auto& list(const PsbValue& owner, const char* key) {
    return expect_kind(field(owner, key), Kind::array, key).array;
}

const std::string& label(const PsbValue& owner, const char* key) {
    return expect_kind(field(owner, key), Kind::string, key).string;
}

double number(const PsbValue& value, const char* name) {
    if (value.kind == Kind::integer) return static_cast<double>(value.integer);
    if (value.kind == Kind::real && std::isfinite(value.real)) return value.real;
    invalid(std::string("PSB model: expected finite ") + name);
}

double scalar(const PsbValue& owner, const char* key) {
    return number(field(owner, key), key);
}

template<class T> T whole(const PsbValue& owner, const char* key) {
    const double n = scalar(owner, key);
    if (n < std::numeric_limits<T>::lowest() || n > std::numeric_limits<T>::max() ||
        std::trunc(n) != n) invalid(std::string("PSB model: invalid integral ") + key);
    return static_cast<T>(n);
}

std::size_t rgba_size(std::uint32_t width, std::uint32_t height) {
    const ImageLimits limits;
    if (!width || !height) invalid("PSB model: empty atlas texture");
    if (width > limits.max_dimension || height > limits.max_dimension ||
        std::uint64_t(width) * height * 4 > limits.max_rgba_bytes)
        throw PsbError(PsbErrorCode::limit, "PSB model: image budget exceeded");
    return std::size_t(width) * height * 4;
}

std::size_t bc3_size(std::uint32_t width, std::uint32_t height) {
    return std::size_t((width + 3) / 4) * ((height + 3) / 4) * 16;
}

unsigned le16(const std::uint8_t* p) { return unsigned(p[0]) | (unsigned(p[1]) << 8); }

Pixel rgb565(unsigned bits) {
    const unsigned r = bits >> 11, g = (bits >> 5) & 63u, b = bits & 31u;
    return {static_cast<std::uint8_t>((r << 3) | (r >> 2)),
            static_cast<std::uint8_t>((g << 2) | (g >> 4)),
            static_cast<std::uint8_t>((b << 3) | (b >> 2)), 255};
}

void decode_block(const std::uint8_t* block, std::uint8_t* dest, unsigned row_bytes,
                  unsigned columns, unsigned rows) {
    std::array<unsigned, 8> alpha{block[0], block[1]};
    if (alpha[0] > alpha[1]) {
        for (unsigned i = 1; i < 7; ++i)
            alpha[i + 1] = ((7 - i) * alpha[0] + i * alpha[1]) / 7;
    } else {
        for (unsigned i = 1; i < 5; ++i)
            alpha[i + 1] = ((5 - i) * alpha[0] + i * alpha[1]) / 5;
        alpha[6] = 0;
        alpha[7] = 255;
    }
    std::uint64_t alpha_index = 0;
    for (unsigned i = 0; i < 6; ++i)
        alpha_index |= std::uint64_t(block[2 + i]) << (8 * i);

    // BC3 always has four color entries, regardless of endpoint ordering.
    std::array<Pixel, 4> rgb{rgb565(le16(block + 8)), rgb565(le16(block + 10))};
    for (unsigned channel = 0; channel < 3; ++channel) {
        rgb[2][channel] = static_cast<std::uint8_t>((2 * rgb[0][channel] + rgb[1][channel]) / 3);
        rgb[3][channel] = static_cast<std::uint8_t>((rgb[0][channel] + 2 * rgb[1][channel]) / 3);
    }
    for (unsigned y = 0; y < rows; ++y) {
        for (unsigned x = 0; x < columns; ++x) {
            const unsigned pixel = y * 4 + x;
            auto color = rgb[(block[12 + y] >> (x * 2)) & 3];
            color[3] = static_cast<std::uint8_t>(alpha[(alpha_index >> (3 * pixel)) & 7]);
            std::copy(color.begin(), color.end(), dest + y * row_bytes + x * 4);
        }
    }
}

PsbTimeline timeline(const PsbValue& entry) {
    PsbTimeline result;
    result.label = label(entry, "label");
    // PSB v2 writers omit "diff" for ordinary (non-differential) timelines;
    // Rev3294 treats a missing value as 0.
    result.diff = entry.find("diff") ? whole<int>(entry, "diff") : 0;
    result.last_time = scalar(entry, "lastTime");
    result.loop_begin = scalar(entry, "loopBegin");
    result.loop_end = scalar(entry, "loopEnd");
    for (const auto& variable : list(entry, "variableList")) {
        PsbVariableTrack track;
        track.label = label(variable, "label");
        for (const auto& key : list(variable, "frameList")) {
            PsbVariableKey frame;
            frame.time = scalar(key, "time");
            frame.type = whole<int>(key, "type");
            if (!track.frames.empty() && frame.time < track.frames.back().time)
                invalid("PSB model: unordered variable keyframes");
            const auto& content = field(key, "content");
            if (content.kind != Kind::null)
                frame.content = PsbVariableKey::Content{scalar(content, "value"), scalar(content, "easing")};
            track.frames.push_back(frame);
        }
        result.variables.push_back(std::move(track));
    }
    return result;
}

void validate_layers(const std::vector<PsbValue>& layers, std::size_t easing_count) {
    for (const auto& layer : layers) {
        whole<int>(layer, "type");
        whole<int>(layer, "coordinate");
        for (const auto& frame : list(layer, "frameList")) {
            scalar(frame, "time");
            whole<int>(frame, "type");
            const auto* content = frame.find("content");
            if (!content || content->kind == Kind::null) continue;
            expect_kind(*content, Kind::object, "layer frame content");
            const auto* mesh = content->find("mesh");
            if (!mesh || mesh->kind == Kind::null) continue;
            const auto& points = field(*mesh, "bp");
            if (points.kind != Kind::null)
                for (const auto& n : expect_kind(points, Kind::array, "bp").array) number(n, "bp");
            const auto& curve = field(*mesh, "cc");
            if (curve.kind != Kind::null && (curve.kind != Kind::integer || curve.integer < 0 ||
                                            static_cast<std::uint64_t>(curve.integer) >= easing_count))
                invalid("PSB model: invalid mesh easing index");
        }
        validate_layers(list(layer, "children"), easing_count);
    }
}

void validate_objects(const PsbModel& model, bool standalone) {
    const auto& characters = expect_kind(model.object, Kind::object, "object").object;
    for (const auto& character : characters) {
        const auto& motions = expect_kind(field(character.second, "motion"), Kind::object, "motion");
        for (const auto& item : motions.object) {
            const auto& motion = item.second;
            for (const auto& parameter : list(motion, "parameter")) {
                label(parameter, "id");
                scalar(parameter, "rangeBegin");
                scalar(parameter, "rangeEnd");
                scalar(parameter, "division");
            }
            validate_layers(list(motion, "layer"), model.easing.size());
        }
    }
    if (standalone) {
        const auto* base = model.object.find(model.base_chara);
        if (!base || !field(*base, "motion").find(model.base_motion))
            invalid("PSB model: base motion is unavailable");
    }
}

PsbAtlas atlas(const PsbValue& source, PsbDocument& doc, std::size_t& total_rgba,
               PsbAtlasStorage storage, const std::vector<std::uint8_t>& chunk_uses,
               std::size_t atlas_budget, const std::string& first_string) {
    const auto& descriptor = field(source, "texture");
    PsbAtlas atlas;
    auto& texture = atlas.texture;
    // Rev3294 calls PSBValue::asString for this field. Every integer selects
    // string-table index zero, irrespective of the integer's numeric value.
    if (field(descriptor, "type").kind == Kind::integer) {
        texture.type = first_string;
    } else {
        texture.type = label(descriptor, "type");
    }
    texture.width = whole<std::uint32_t>(descriptor, "width");
    texture.height = whole<std::uint32_t>(descriptor, "height");
    texture.truncated_width = descriptor.find("truncated_width")
        ? whole<std::uint32_t>(descriptor, "truncated_width") : texture.width;
    texture.truncated_height = descriptor.find("truncated_height")
        ? whole<std::uint32_t>(descriptor, "truncated_height") : texture.height;
    if (texture.truncated_width > texture.width || texture.truncated_height > texture.height)
        invalid("PSB model: truncated texture exceeds storage");
    const auto size = rgba_size(texture.width, texture.height);
    if (size > atlas_budget - total_rgba)
        throw PsbError(PsbErrorCode::limit, "PSB model: total atlas budget exceeded");
    total_rgba += size;
    texture.chunk_index = expect_kind(field(descriptor, "pixel"), Kind::chunk, "texture pixel").chunk;
    if (texture.chunk_index >= doc.chunks.size()) invalid("PSB model: missing texture chunk");
    for (const auto& entry : expect_kind(field(source, "icon"), Kind::object, "icon").object) {
        const auto& v = entry.second;
        PsbIcon icon;
        icon.left = whole<std::uint32_t>(v, "left");
        icon.top = whole<std::uint32_t>(v, "top");
        icon.width = whole<std::uint32_t>(v, "width");
        icon.height = whole<std::uint32_t>(v, "height");
        icon.origin_x = scalar(v, "originX");
        icon.origin_y = scalar(v, "originY");
        if (const auto* md = v.find("metadata"); md && md->kind != Kind::null) {
            expect_kind(*md, Kind::object, "icon metadata");
            if (const auto* z = md->find("zorder")) icon.zorder = number(*z, "zorder");
        }
        if (icon.left > texture.width || icon.width > texture.width - icon.left ||
            icon.top > texture.height || icon.height > texture.height - icon.top)
            invalid("PSB model: icon lies outside atlas");
        atlas.icons.emplace(entry.first, icon);
    }
    const auto* spec = doc.root.find("spec");
    const std::string_view platform = spec && spec->kind == Kind::string ? spec->string : std::string_view{};
    auto& pixels = doc.chunks[texture.chunk_index];
    if (storage == PsbAtlasStorage::retain_bc3 && texture.type == "DXT5") {
        if (pixels.size() != bc3_size(texture.width, texture.height))
            invalid("PSB model: BC3 chunk length mismatch");
        const bool unique = chunk_uses.empty() || chunk_uses[texture.chunk_index] == 1;
        if (unique && pixels.capacity() == pixels.size()) texture.bc3 = std::move(pixels);
        else texture.bc3 = pixels;
    } else {
        texture.rgba = decode_psb_texture(texture.width, texture.height, texture.type, platform, pixels);
    }
    return atlas;
}

std::uint32_t canvas_axis(const PsbValue& screen, const char* key) {
    const auto* axis = screen.find(key);
    if (!axis || number(*axis, key) <= 0) return 0;
    const auto result = whole<std::uint32_t>(screen, key);
    if (result > ImageLimits{}.max_dimension)
        throw PsbError(PsbErrorCode::limit, "PSB model: canvas dimension exceeds limit");
    return result;
}
} // namespace

std::size_t psb_texture_rgba_bytes(const PsbTexture& texture) {
    const auto bytes = rgba_size(texture.width, texture.height);
    if (texture.bc3.empty() ? texture.rgba.size() != bytes
                            : !texture.rgba.empty() || texture.type != "DXT5"
                              || texture.bc3.size() != bc3_size(texture.width, texture.height))
        invalid("PSB model: invalid atlas storage");
    return bytes;
}

std::vector<std::uint8_t> decode_psb_bc3(std::uint32_t width, std::uint32_t height,
                                        const std::vector<std::uint8_t>& blocks) {
    const auto size = rgba_size(width, height);
    const unsigned block_width = (width + 3) / 4;
    if (blocks.size() != bc3_size(width, height))
        invalid("PSB model: BC3 chunk length mismatch");
    std::vector<std::uint8_t> rgba(size);
    for (unsigned y = 0; y < height; y += 4) {
        for (unsigned x = 0; x < width; x += 4) {
            const auto index = std::size_t(y / 4) * block_width + x / 4;
            auto* dest = rgba.data() + (std::size_t(y) * width + x) * 4;
            decode_block(blocks.data() + index * 16, dest, width * 4,
                         std::min(4u, width - x), std::min(4u, height - y));
        }
    }
    return rgba;
}

void convert_psb_ast_rgba8(std::uint32_t width, std::uint32_t height, std::vector<std::uint8_t>& rgba) {
    if (rgba.size() != rgba_size(width,height)) invalid("PSB model: AST RGBA length mismatch");
    const std::size_t half = width / 2;
    for (std::size_t y = 0; y < height; ++y) {
        auto* row = rgba.data() + y * width * 4;
        for (std::size_t x = 0; x < half; ++x)
            row[x * 4 + 3] = row[(half + x) * 4 + 1];
    }
}

namespace {
enum class PackedTexture { rgb565, rgba5551, rgba4444 };
unsigned exchange_fields(unsigned word, unsigned mask, unsigned shift) {
    const auto low = word & mask;
    const auto high = (word >> shift) & mask;
    return (word & ~(mask | (mask << shift))) | (low << shift) | high;
}
std::uint8_t unorm_byte(unsigned value, unsigned maximum) {
    return static_cast<std::uint8_t>((value * 255 + maximum / 2) / maximum);
}
Pixel packed_pixel(PackedTexture format, unsigned word, bool windows_layout) {
    // The wire-to-upload permutation precedes GL's non-REV packed extraction.
    // In particular, win/nx RGBA5551 input bit 10 supplies the final alpha bit.
    switch (format) {
    case PackedTexture::rgb565:
        if (windows_layout) word = exchange_fields(word, 31, 11);
        return {unorm_byte(word >> 11, 31), unorm_byte((word >> 5) & 63, 63),
                unorm_byte(word & 31, 31), 255};
    case PackedTexture::rgba5551:
        if (windows_layout) word = exchange_fields(word, 31, 10);
        return {unorm_byte(word >> 11, 31), unorm_byte((word >> 6) & 31, 31),
                unorm_byte((word >> 1) & 31, 31), unorm_byte(word & 1, 1)};
    case PackedTexture::rgba4444:
        // YU-RIS 'win' PSB v2 stores D3DFMT_A4R4G4B4: alpha in bits 15..12.
        if (windows_layout)
            return {unorm_byte((word >> 8) & 15, 15), unorm_byte((word >> 4) & 15, 15),
                    unorm_byte(word & 15, 15), unorm_byte(word >> 12, 15)};
        return {unorm_byte(word >> 12, 15), unorm_byte((word >> 8) & 15, 15),
                unorm_byte((word >> 4) & 15, 15), unorm_byte(word & 15, 15)};
    }
    throw std::logic_error("unknown packed PSB format");
}
} // namespace

std::vector<std::uint8_t> decode_psb_texture(std::uint32_t width, std::uint32_t height,
    std::string_view type, std::string_view spec, const std::vector<std::uint8_t>& bytes) {
    if (type == "DXT5") return decode_psb_bc3(width, height, bytes);
    const bool windows_layout = spec == "win" || spec == "nx";
    if (!windows_layout && spec != "common" && spec != "and" && spec != "ios" && spec != "osx" && spec != "ems")
        throw PsbError(PsbErrorCode::unsupported, "PSB model: unsupported raw texture platform");
    const auto size = rgba_size(width, height);
    if (type == "RGBA8" || type == "RGBX8") {
        if (bytes.size() != size) invalid("PSB model: raw RGBA chunk length mismatch");
        auto rgba = bytes;
        if (windows_layout) {
            for (std::size_t i = 0; i < size; i += 4) std::swap(rgba[i], rgba[i + 2]);
        }
        return rgba;
    }
    if (type == "L8") {
        if (bytes.size() != size / 4) invalid("PSB model: luminance chunk length mismatch");
        std::vector<std::uint8_t> rgba(size);
        for (std::size_t i = 0; i < bytes.size(); ++i) {
            std::fill_n(rgba.data() + 4 * i, 3, bytes[i]);
            rgba[4 * i + 3] = 255;
        }
        return rgba;
    }
    if (type == "A8") {
        if (bytes.size() != size / 4) invalid("PSB model: alpha chunk length mismatch");
        std::vector<std::uint8_t> rgba(size, 0);
        for (std::size_t i = 0; i < bytes.size(); ++i) rgba[4 * i + 3] = bytes[i];
        return rgba;
    }
    PackedTexture format;
    if (type == "RGBA5650") format = PackedTexture::rgb565;
    else if (type == "RGBA5551") format = PackedTexture::rgba5551;
    else if (type == "RGBA4444") format = PackedTexture::rgba4444;
    else throw PsbError(PsbErrorCode::unsupported, "PSB model: unsupported texture format");
    if (bytes.size() != size / 2) invalid("PSB model: packed texture chunk length mismatch");
    std::vector<std::uint8_t> rgba(size);
    for (std::size_t i = 0; i < bytes.size(); i += 2) {
        const auto pixel = packed_pixel(format, le16(bytes.data() + i), windows_layout);
        std::copy(pixel.begin(), pixel.end(), rgba.data() + 2 * i);
    }
    return rgba;
}

static PsbModel read_model(PsbDocument doc, PsbAtlasStorage storage, PsbArchiveRole role,
                           std::size_t atlas_budget, const std::string& first_string) {
    PsbModel model;
    model.archive_structure_bytes = doc.structure_bytes;
    auto& root = expect_kind(doc.root, Kind::object, "root");
    if (const auto* screen = root.find("screenSize")) {
        expect_kind(*screen, Kind::object, "screenSize");
        model.screen.width = canvas_axis(*screen, "width");
        model.screen.height = canvas_axis(*screen, "height");
        if (const auto* x = screen->find("originX")) model.screen.origin_x = number(*x, "originX");
        if (const auto* y = screen->find("originY")) model.screen.origin_y = number(*y, "originY");
    }
    if (const auto* curves = root.find("easing")) {
        expect_kind(*curves, Kind::array, "easing");
        model.easing = std::move(doc.root.object.at("easing").array);
    }
    if (auto object = root.object.find("object"); object != root.object.end()) {
        model.object = std::move(object->second);
    } else {
        if (role == PsbArchiveRole::standalone) invalid("PSB model: missing object");
        model.object.kind = Kind::object;
    }
    if (auto renames = root.object.find("sourceIconRenameMap"); renames != root.object.end())
        model.source_icon_renames = std::move(renames->second);
    model.extra_chunks = std::move(doc.extra_chunks);
    if (role != PsbArchiveRole::library) {
        field(root, "metadata");
        model.metadata = std::move(root.object.at("metadata"));
        const auto& md = model.metadata;
        model.scale = scalar(md, "scale");
        if (const auto* color = md.find("suitableClearColor")) {
            model.clear_color = {whole<std::uint8_t>(*color, "r"), whole<std::uint8_t>(*color, "g"),
                                 whole<std::uint8_t>(*color, "b"), color->find("a")
                                     ? whole<std::uint8_t>(*color, "a") : std::uint8_t{0}};
        }
        const auto& base = field(md, "base");
        model.base_chara = label(base, "chara");
        model.base_motion = label(base, "motion");
        for (const auto& entry : list(md, "timelineControl")) model.timelines.push_back(timeline(entry));
    }
    const bool standalone = role == PsbArchiveRole::standalone;
    validate_objects(model, standalone);
    std::size_t total_rgba = 0;
    if (const auto* sources = root.find("source")) {
        const auto& entries = expect_kind(*sources, Kind::object, "source").object;
        std::vector<std::uint8_t> chunk_uses;
        if (storage == PsbAtlasStorage::retain_bc3 && entries.size() > 1) {
            chunk_uses.resize(doc.chunks.size());
            // Count every consumer, including atlases that will decode their pixels.
            // atlas() still validates each descriptor in its original order.
            for (const auto& source : entries) {
                const auto* texture = source.second.find("texture");
                const auto* pixel = texture ? texture->find("pixel") : nullptr;
                if (pixel && pixel->kind == Kind::chunk && pixel->chunk < chunk_uses.size()) {
                    auto& uses = chunk_uses[pixel->chunk];
                    if (uses < 2) ++uses;
                }
            }
        }
        for (const auto& source : entries)
            model.sources.emplace(source.first, atlas(source.second, doc, total_rgba, storage, chunk_uses,
                                                      atlas_budget, first_string));
    }
    if (standalone && model.sources.empty()) invalid("PSB model: missing texture atlas");
    return model;
}

PsbModel read_psb_model(const std::vector<std::uint8_t>& bytes, const PsbParseOptions& options,
                        PsbAtlasStorage storage, PsbArchiveRole role) {
    std::string first_string;
    auto document = psb::read_model_document(bytes, options, first_string);
    return read_model(std::move(document), storage, role,
                      std::max(max_model_rgba_bytes, options.limits.max_file_bytes), first_string);
}

} // namespace serica
