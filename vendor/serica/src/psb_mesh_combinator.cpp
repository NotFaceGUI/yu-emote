// SPDX-License-Identifier: GPL-3.0-or-later
#include "psb_mesh_combinator.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace serica::psb {
namespace {
using Kind = PsbValue::Kind;
const PsbValue& required(const PsbValue& record, std::string_view field) {
    const auto* value = record.find(field);
    if (!value) throw PsbError(PsbErrorCode::invalid, "missing PSB mesh combinator field");
    return *value;
}
float scalar(const PsbValue& value) {
    float number;
    if (value.kind == Kind::integer) number = static_cast<float>(value.integer);
    else if (value.kind == Kind::real) number = static_cast<float>(value.real);
    else throw PsbError(PsbErrorCode::invalid, "PSB mesh operator requires a numeric range");
    if (!std::isfinite(number)) throw PsbError(PsbErrorCode::invalid, "non-finite PSB mesh range");
    return number;
}
using Variables = std::map<std::string, float, std::less<>>;
float sample_index(float begin, float end, std::size_t count, float value) {
    if (!(end > begin) || !std::isfinite(end-begin))
        throw PsbError(PsbErrorCode::invalid, "invalid PSB mesh operator range");
    if (!std::isfinite(value)) throw PsbError(PsbErrorCode::invalid, "non-finite PSB mesh variable");
    return std::clamp((value-begin)/(end-begin), 0.f, 1.f) * static_cast<float>(count-1);
}
float variable(const Variables& variables, std::string_view name) {
    const auto it = variables.find(name);
    return it == variables.end() ? 0.f : it->second;
}
float vertex(const std::uint8_t* p) {
    const auto bits = std::uint32_t(p[0]) | std::uint32_t(p[1]) << 8
                    | std::uint32_t(p[2]) << 16 | std::uint32_t(p[3]) << 24;
    static_assert(sizeof(float) == 4 && std::numeric_limits<float>::is_iec559);
    float v;
    std::memcpy(&v, &bits, sizeof(v));
    if (!std::isfinite(v)) throw PsbError(PsbErrorCode::invalid, "non-finite PSB mesh control point");
    return v;
}
}

std::optional<CombinedPatch> combined_patch(const PsbModel& model, const PsbValue& layer,
        const std::map<std::string, float, std::less<>>& variables) {
    const auto* combinator = layer.find("meshCombinator");
    if (!combinator || combinator->kind == Kind::null) return std::nullopt;
    const auto& operations = required(*combinator, "combinatorList");
    if (operations.kind != Kind::array)
        throw PsbError(PsbErrorCode::invalid, "PSB combinatorList must be an array");
    if (operations.array.size() > 1024)
        throw PsbError(PsbErrorCode::limit, "PSB mesh operator count exceeds budget");
    constexpr std::size_t row_bytes = sizeof(float) * 32;
    bool first = true, all_neutral = true;
    CombinedPatch result{};
    for (const auto& op : operations.array) {
        if (const auto* type = op.find("meshType");
            type && (type->kind != Kind::integer || type->integer != 1))
            throw PsbError(PsbErrorCode::unsupported, "unverified PSB raw mesh operator format");
        const auto& binding = required(op, "variable");
        const auto& key = required(binding, "key");
        const auto& samples = required(binding, "meshCount");
        const auto& ref = required(op, "rawMeshList");
        if (key.kind != Kind::string || samples.kind != Kind::integer || samples.integer < 1)
            throw PsbError(PsbErrorCode::invalid, "invalid PSB mesh operator key or frame count");
        if (samples.integer > 65536)
            throw PsbError(PsbErrorCode::limit, "PSB mesh operator sample count exceeds budget");
        if (ref.kind != Kind::extra_chunk)
            throw PsbError(PsbErrorCode::unsupported, "PSB mesh operator requires v4 extra-resource rows");
        if (ref.chunk >= model.extra_chunks.size())
            throw PsbError(PsbErrorCode::invalid, "PSB raw mesh resource index out of bounds");
        const auto count = static_cast<std::size_t>(samples.integer);
        const auto& raw = model.extra_chunks[ref.chunk];
        if (raw.size() != count * row_bytes)
            throw PsbError(PsbErrorCode::invalid, "PSB mesh operator row count and resource size differ");

        const auto begin = scalar(required(binding, "rangeBegin"));
        const auto end = scalar(required(binding, "rangeEnd"));
        const float index = sample_index(begin, end, count, variable(variables, key.string));
        const auto lower = static_cast<std::size_t>(index);
        const float weight = index-static_cast<float>(lower);
        const bool exact = weight < std::numeric_limits<float>::epsilon();
        const auto* neutral = op.find("neutralIndex");
        if (neutral && (neutral->kind != Kind::integer || neutral->integer < -1
                        || neutral->integer >= samples.integer))
            throw PsbError(PsbErrorCode::invalid, "invalid PSB mesh operator neutral index");
        all_neutral = all_neutral && exact && neutral && neutral->integer == static_cast<std::int64_t>(lower);
        const auto* row = raw.data() + lower * row_bytes;
        for (std::size_t j = 0; j < result.size(); ++j) {
            const auto* coord = row + sizeof(float) * j;
            float v = vertex(coord);
            // At the last sample the fraction is zero, so there is no successor to read.
            if (!exact) v = v*(1.f-weight) + vertex(coord+row_bytes)*weight;
            result[j] = first ? v : result[j] + v;
            if (!std::isfinite(result[j])) throw PsbError(PsbErrorCode::invalid, "PSB combined mesh overflow");
        }
        first = false;
    }
    // UpdateAllMesh explicitly clears the dynamic mesh for the joint neutral state.
    if (all_neutral) return std::nullopt;
    return result;
}

bool mesh_samples_changed(const PsbValue& layer, const Variables& before, const Variables& after) {
    const auto* combinator = layer.find("meshCombinator");
    if (!combinator || combinator->kind == Kind::null) return false;
    const auto& ops = required(*combinator, "combinatorList");
    if (ops.kind != Kind::array)
        throw PsbError(PsbErrorCode::invalid, "PSB combinatorList must be an array");
    if (ops.array.size() > 1024)
        throw PsbError(PsbErrorCode::limit, "PSB mesh operator count exceeds budget");
    // UpdateAllMesh (0x7fae0c) compares sample indices, even when the
    // two authored meshes have equal control points.
    for (const auto& op : ops.array) {
        const auto& binding = required(op, "variable");
        const auto& key = required(binding, "key");
        const auto& samples = required(binding, "meshCount");
        if (key.kind != Kind::string || samples.kind != Kind::integer || samples.integer < 1 ||
            samples.integer > 65536)
            throw PsbError(PsbErrorCode::invalid, "invalid PSB mesh operator key or frame count");
        const auto old_value = variable(before, key.string);
        const auto new_value = variable(after, key.string);
        if (old_value == new_value) continue;
        const auto begin = scalar(required(binding, "rangeBegin"));
        const auto end = scalar(required(binding, "rangeEnd"));
        const auto count = static_cast<std::size_t>(samples.integer);
        if (sample_index(begin, end, count, old_value) != sample_index(begin, end, count, new_value))
            return true;
    }
    return false;
}
} // namespace serica::psb
