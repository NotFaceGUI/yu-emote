// SPDX-License-Identifier: GPL-3.0-or-later
#include "serica/psb_document.hpp"
#include "psb_mdf.hpp"
#include "psb_model_document.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <limits>
#include <utility>

namespace serica {
namespace {

// Separate budgets cover compact input which expands through repeated child,
// string or resource offsets. Check them before reserve/resize/copy.
constexpr std::size_t max_text_length = 1u << 20;
constexpr std::size_t max_name_length = 4096;
constexpr std::size_t max_table_items = 1u << 20;
constexpr std::size_t v2_header_bytes = 40;
constexpr std::size_t v3_header_bytes = 44;
constexpr std::size_t v4_header_bytes = 56;

[[noreturn]] void invalid(const char* message) {
    throw PsbError(PsbErrorCode::invalid, message);
}
[[noreturn]] void limit(const char* message) {
    throw PsbError(PsbErrorCode::limit, message);
}

void charge(std::size_t& available, std::size_t count, const char* message) {
    if (count > available) limit(message);
    available -= count;
}

struct Packed {
    std::size_t count, width, start;
    std::size_t end() const { return start + count * width; }
};

class Reader {
public:
    Reader(const std::vector<std::uint8_t>& bytes, std::size_t header_bytes, const PsbLimits& limits)
        : bytes_(bytes), header_bytes_(header_bytes), limits_(limits), text_left_(limits.max_text_bytes),
          chunk_left_(limits.max_chunk_bytes), values_left_(limits.max_values) {}

    PsbDocument read(std::string* legacy_type) {
        auto offset = [&](std::size_t field) {
            const auto raw = number(field, 4, header_bytes_);
            if (raw < header_bytes_ || raw > bytes_.size()) invalid("PSB section offset outside file");
            return static_cast<std::size_t>(raw);
        };
        const auto names = offset(12), strings = offset(16), string_data = offset(20);
        const auto chunks = offset(24), lengths = offset(28), data = offset(32), root = offset(36);
        const bool extended = header_bytes_ == v4_header_bytes;
        const auto extras = extended ? offset(44) : bytes_.size();
        const auto extra_lengths = extended ? offset(48) : bytes_.size();
        const auto extra_data = extended ? offset(52) : bytes_.size();
        // Determine the physical end from the next distinct header offset.
        // Empty payload sections can share the start of the following table.
        std::array<std::size_t, 11> sections{names, strings, string_data, chunks, lengths,
            data, root, extras, extra_lengths, extra_data, bytes_.size()};
        std::sort(sections.begin(), sections.end());
        auto end = [&](std::size_t start) {
            const auto next = std::upper_bound(sections.begin(), sections.end(), start);
            return next == sections.end() ? bytes_.size() : *next;
        };
        read_names(names, end(names));
        read_strings(packed(strings, end(strings)), string_data, end(string_data));
        if (extended) {
            read_chunks(packed(extras, end(extras)), packed(extra_lengths, end(extra_lengths)),
                        extra_data, end(extra_data), result_.extra_chunks);
        }
        read_chunks(packed(chunks, end(chunks)), packed(lengths, end(lengths)),
                    data, end(data), result_.chunks);
        charge(values_left_, 1, "PSB object tree exceeds node budget");
        result_.root = value(root, end(root), 0);
        if (const auto* sources = result_.root.find("source"); legacy_type && sources && !strings_.empty()) {
            for (const auto& item : sources->object) {
                const auto* texture = item.second.find("texture");
                const auto* type = texture ? texture->find("type") : nullptr;
                if (type && type->kind == PsbValue::Kind::integer) {
                    charge(text_left_, strings_.front().size(), "PSB expanded strings exceed byte budget");
                    legacy_type->assign(strings_.front());
                    break;
                }
            }
        }
        constexpr auto node_bytes = sizeof(PsbValue) + sizeof(std::string) + 4 * sizeof(void*);
        const auto count = limits_.max_values - values_left_;
        const auto text = limits_.max_text_bytes - text_left_;
        constexpr auto maximum = std::numeric_limits<std::size_t>::max();
        if (text > maximum / 2 || count > (maximum - 2 * text) / node_bytes)
            limit("PSB structure byte count overflow");
        result_.structure_bytes = count * node_bytes + 2 * text;
        return std::move(result_);
    }

private:
    std::uint64_t number(std::size_t pos, std::size_t width, std::size_t end) const {
        if (pos > end || width > end - pos) invalid("truncated PSB number");
        std::uint64_t result = 0;
        for (std::size_t i = 0; i < width; ++i)
            result |= static_cast<std::uint64_t>(bytes_[pos + i]) << (i * 8);
        return result;
    }

    Packed packed(std::size_t pos, std::size_t end) const {
        const auto tag = number(pos++, 1, end);
        if (tag < 0x0d || tag > 0x14) invalid("invalid PSB packed count type");
        const auto count_width = static_cast<std::size_t>(tag - 0x0c);
        const auto count = number(pos, count_width, end);
        if (count > max_table_items) limit("PSB packed table exceeds entry budget");
        pos += count_width;
        const auto element = number(pos++, 1, end);
        if (element < 0x0c || element > 0x14 || (element == 0x0c && count))
            invalid("invalid PSB packed element type");
        const auto width = static_cast<std::size_t>(element - 0x0c);
        if (width && count > (end - pos) / width) invalid("truncated PSB packed table");
        return {static_cast<std::size_t>(count), width, pos};
    }

    std::uint64_t element(Packed table, std::uint64_t index) const {
        if (index >= table.count) invalid("PSB table index out of bounds");
        return number(table.start + static_cast<std::size_t>(index) * table.width,
                      table.width, table.end());
    }

    void read_names(std::size_t start, std::size_t end) {
        const auto bases = packed(start, end);
        const auto parents = packed(bases.end(), end);
        const auto terminals = packed(parents.end(), end);
        names_.reserve(terminals.count);
        for (std::size_t i = 0; i < terminals.count; ++i) {
            const auto terminal = element(terminals, i);
            auto node = element(parents, terminal);
            if (element(bases, node) != terminal) invalid("invalid PSB trie terminal");
            std::string key;
            while (node != 0) {
                if (key.size() == max_name_length) limit("PSB trie name length or cycle");
                const auto parent = element(parents, node);
                const auto base = element(bases, parent);
                if (node <= base || node - base > 255) invalid("invalid PSB trie edge");
                key.push_back(static_cast<char>(node - base));
                node = parent;
            }
            charge(text_left_, key.size(), "PSB name table exceeds byte budget");
            std::reverse(key.begin(), key.end());
            names_.push_back(std::move(key));
        }
    }

    void read_strings(Packed offsets, std::size_t data, std::size_t end) {
        strings_.reserve(offsets.count);
        for (std::size_t i = 0; i < offsets.count; ++i) {
            const auto offset = element(offsets, i);
            if (offset >= end - data) invalid("PSB string offset outside pool");
            const char* first = reinterpret_cast<const char*>(bytes_.data() + data + offset);
            const auto available = end - data - static_cast<std::size_t>(offset);
            const auto span = std::min(available, max_text_length + 1);
            const auto nul = static_cast<const char*>(std::memchr(first, 0, span));
            if (!nul) invalid("unterminated or oversized PSB string");
            const auto count = static_cast<std::size_t>(nul - first);
            charge(text_left_, count, "PSB string table exceeds byte budget");
            strings_.emplace_back(first, count);
        }
    }

    void read_chunks(Packed offsets, Packed lengths, std::size_t data, std::size_t end,
                     std::vector<std::vector<std::uint8_t>>& chunks) {
        if (offsets.count != lengths.count) invalid("PSB resource table count mismatch");
        chunks.reserve(offsets.count);
        for (std::size_t i = 0; i < offsets.count; ++i) {
            const auto offset = element(offsets, i), length = element(lengths, i);
            if (offset > end - data || length > end - data - offset)
                invalid("PSB resource outside data section");
            charge(chunk_left_, static_cast<std::size_t>(length), "PSB resources exceed byte budget");
            const auto first = bytes_.begin() + static_cast<std::ptrdiff_t>(data + offset);
            chunks.emplace_back(first, first + static_cast<std::ptrdiff_t>(length));
        }
    }

    PsbValue container(bool dictionary, std::size_t pos, std::size_t end, std::size_t depth) {
        const auto first = packed(pos, end);
        const auto offsets = dictionary ? packed(first.end(), end) : first;
        if (dictionary && offsets.count != first.count) invalid("PSB dictionary count mismatch");
        charge(values_left_, offsets.count, "PSB object tree exceeds node budget");
        const auto base = offsets.end();
        std::array<std::size_t, 16> inline_starts;
        std::vector<std::size_t> overflow;
        auto* starts = inline_starts.data();
        if (offsets.count > inline_starts.size()) {
            overflow.resize(offsets.count);
            starts = overflow.data();
        }
        for (std::size_t i = 0; i < offsets.count; ++i) {
            const auto offset = element(offsets, i);
            if (offset >= end - base) invalid("PSB child offset outside container");
            starts[i] = base + static_cast<std::size_t>(offset);
        }
        auto* const last = starts + offsets.count;
        const bool ordered = std::is_sorted(starts, last);
        if (!ordered) std::sort(starts, last);
        PsbValue result;
        result.kind = dictionary ? PsbValue::Kind::object : PsbValue::Kind::array;
        if (!dictionary) result.array.reserve(offsets.count);
        auto* boundary = starts;
        for (std::size_t i = 0; i < offsets.count; ++i) {
            const auto child = ordered ? starts[i] : base + static_cast<std::size_t>(element(offsets, i));
            if (ordered) {
                // Repeated offsets share one physical end and still decode
                // in their original array or dictionary order.
                while (boundary != last && *boundary <= child) ++boundary;
            } else {
                boundary = std::upper_bound(starts, last, child);
            }
            const auto child_end = boundary == last ? end : *boundary;
            if (dictionary) {
                const auto index = element(first, i);
                if (index >= names_.size()) invalid("PSB dictionary name out of bounds");
                const auto& key = names_[static_cast<std::size_t>(index)];
                charge(text_left_, key.size(), "PSB keys exceed byte budget");
                auto inserted = result.object.try_emplace(key);
                if (!inserted.second) invalid("duplicate PSB dictionary key");
                inserted.first->second = value(child, child_end, depth + 1);
            } else {
                result.array.push_back(value(child, child_end, depth + 1));
            }
        }
        return result;
    }

    PsbValue value(std::size_t pos, std::size_t end, std::size_t depth) {
        if (depth > limits_.max_depth) limit("PSB object tree exceeds depth budget");
        const auto tag = number(pos++, 1, end);
        PsbValue result;
        using Kind = PsbValue::Kind;
        if (tag == 0x01) return result;
        if (tag == 0x02 || tag == 0x03) {
            result.kind = Kind::boolean;
            result.boolean = tag == 0x02;
        } else if (tag >= 4 && tag <= 0x0c) {
            result.kind = Kind::integer;
            const auto width = static_cast<std::size_t>(tag - 4);
            if (width) {
                const auto bits = number(pos, width, end);
                const auto sign = std::uint64_t{1} << (width * 8 - 1);
                // Negative conversion also covers INT64_MIN without narrowing
                // an out-of-range unsigned value or overflowing a signed value.
                const auto mask = sign + (sign - 1);
                result.integer = (bits & sign) ? -1 - static_cast<std::int64_t>(mask ^ bits)
                                               : static_cast<std::int64_t>(bits);
            }
        } else if (tag >= 0x15 && tag <= 0x18) {
            const auto i = number(pos, static_cast<std::size_t>(tag - 0x14), end);
            if (i >= strings_.size()) invalid("PSB string reference outside table");
            const auto str = strings_[static_cast<std::size_t>(i)];
            charge(text_left_, str.size(), "PSB expanded strings exceed byte budget");
            result.kind = Kind::string;
            result.string = str;
        } else if ((tag >= 0x19 && tag <= 0x1c) || (tag >= 0x22 && tag <= 0x25)) {
            const bool extra = tag >= 0x22;
            const auto i = number(pos, static_cast<std::size_t>(tag - (extra ? 0x21 : 0x18)), end);
            if (i >= (extra ? result_.extra_chunks.size() : result_.chunks.size()))
                invalid("PSB resource reference outside table");
            result.kind = extra ? Kind::extra_chunk : Kind::chunk;
            result.chunk = static_cast<std::uint32_t>(i);
        } else if (tag >= 0x1d && tag <= 0x1f) {
            static_assert(std::numeric_limits<float>::is_iec559 && sizeof(float) == 4 &&
                          std::numeric_limits<double>::is_iec559 && sizeof(double) == 8);
            result.kind = Kind::real;
            if (tag == 0x1e) {
                const auto bits = static_cast<std::uint32_t>(number(pos, 4, end));
                float f;
                std::memcpy(&f, &bits, sizeof(f));
                result.real = f;
            } else if (tag == 0x1f) {
                const auto bits = number(pos, 8, end);
                std::memcpy(&result.real, &bits, sizeof(result.real));
            }
        } else if (tag == 0x20 || tag == 0x21) {
            return container(tag == 0x21, pos, end, depth);
        } else {
            throw PsbError(PsbErrorCode::unsupported, "unsupported PSB object type");
        }
        return result;
    }

    const std::vector<std::uint8_t>& bytes_;
    const std::size_t header_bytes_;
    std::vector<std::string> names_;
    std::vector<std::string_view> strings_;
    const PsbLimits& limits_;
    std::size_t text_left_;
    std::size_t chunk_left_;
    std::size_t values_left_;
    PsbDocument result_;
};

// Rev3294 PEmotePlayer supplies the decimal seed to StructCryptFilter.
// A residual word that has become zero is consumed, even if fewer than
// four bytes were emitted. The stream persists across filtered sections.
class StructCryptFilter {
public:
    explicit StructCryptFilter(std::uint32_t seed) : w_(seed) {}
    void apply(std::uint8_t* data, std::size_t size) {
        for (std::size_t i = 0; i < size; ++i) {
            if (!remaining_) {
                auto t = x_ ^ (x_ << 11);
                t ^= t >> 8;
                x_ = y_; y_ = z_; z_ = w_;
                w_ = (w_ ^ (w_ >> 19)) ^ t;
                remaining_ = w_;
            }
            data[i] ^= static_cast<std::uint8_t>(remaining_);
            remaining_ >>= 8;
        }
    }
private:
    std::uint32_t x_ = 123456789u, y_ = 362436069u, z_ = 521288629u, w_;
    std::uint32_t remaining_ = 0;
};

std::uint32_t header32(const std::vector<std::uint8_t>& data, std::size_t field) {
    return std::uint32_t(data[field]) | (std::uint32_t(data[field + 1]) << 8)
        | (std::uint32_t(data[field + 2]) << 16) | (std::uint32_t(data[field + 3]) << 24);
}

void check_header(const std::vector<std::uint8_t>& data, std::size_t header_bytes) {
    if (header_bytes != v2_header_bytes) {
        std::uint32_t a = 1, b = 0;
        for (std::size_t i = 8; i < header_bytes; ++i) {
            if (i >= 40 && i < 44) continue;
            a += data[i];
            b += a;
        }
        if (header32(data, 40) != (((b % 65521u) << 16) | (a % 65521u)))
            invalid("PSB header Adler-32 mismatch");
    }
    const auto body = header32(data, 8);
    if (body && (body < header_bytes || body > data.size())) invalid("invalid PSB body offset");
}
PsbDocument read_raw(const std::vector<std::uint8_t>& bytes, const PsbParseOptions& options,
                     std::string* legacy_type) {
    if (bytes.size() > options.limits.max_file_bytes) limit("PSB file exceeds input budget");
    if (bytes.size() < 8 || std::memcmp(bytes.data(), "PSB\0", 4) != 0)
        invalid("invalid PSB signature or truncated prefix");
    const auto version = bytes[4];
    if (version < 2 || version > 4 || bytes[5] != 0)
        throw PsbError(PsbErrorCode::unsupported, "unsupported PSB version");
    const auto header_bytes = version == 2 ? v2_header_bytes : version == 3 ? v3_header_bytes : v4_header_bytes;
    const bool has_filter = options.filter || options.crypt_seed.has_value();
    const unsigned stored_flags = unsigned(bytes[6]) | (unsigned(bytes[7]) << 8);
    const unsigned flags = version == 2 ? (has_filter ? 2u : 0u) : stored_flags;
    if (flags && !(flags & 3u)) throw PsbError(PsbErrorCode::unsupported, "unsupported PSB flags");
    if (flags && !has_filter) throw PsbError(PsbErrorCode::unsupported, "PSB requires a structure filter");
    if (bytes.size() < header_bytes) invalid("truncated PSB header");
    if (!flags) {
        check_header(bytes, header_bytes);
        return Reader(bytes, header_bytes, options.limits).read(legacy_type);
    }

    auto decoded = bytes;
    StructCryptFilter stream(options.crypt_seed.value_or(0));
    auto filter = [&](std::size_t begin, std::size_t end) {
        auto* data = decoded.data() + begin;
        if (options.filter) options.filter(data, end - begin);
        else stream.apply(data, end - begin);
    };
    if (flags & 1u) {
        filter(8, v3_header_bytes);
        if (version == 4) filter(v3_header_bytes, v4_header_bytes);
    }
    check_header(decoded, header_bytes);
    if (flags & 2u) {
        const auto begin = header32(decoded, 8);
        // PSBObject::decode ends the v3 filter at the normal chunk index,
        // and the v4 filter at the extra chunk index.
        const auto end = header32(decoded, version == 4 ? 44 : 24);
        if (end > decoded.size() || end < begin) invalid("invalid PSB encrypted body range");
        if (begin) {
            filter(begin, end);
        } else if (version == 2) {
            // The v2 object constructor retains a separate, unfiltered header.
            filter(0, end);
            std::copy_n(bytes.begin(), header_bytes, decoded.begin());
        }
    }
    if (flags & ~3u) throw PsbError(PsbErrorCode::unsupported, "unsupported PSB flags");
    decoded[6] = 0;
    return Reader(decoded, header_bytes, options.limits).read(legacy_type);
}
PsbDocument read_archive(const std::vector<std::uint8_t>& bytes, const PsbParseOptions& options,
                         std::string* legacy_type) {
    if (bytes.size() >= 4 && std::memcmp(bytes.data(), "mdf\0", 4) == 0) {
        if (bytes.size() > options.limits.max_file_bytes) limit("MDF file exceeds input budget");
        if (!options.accept_mdf) throw PsbError(PsbErrorCode::unsupported, "MDF support was not requested");
        return read_raw(psb::inflate_mdf(bytes, options.limits.max_file_bytes), options, legacy_type);
    }
    return read_raw(bytes, options, legacy_type);
}
} // namespace

PsbDocument parse_psb_document(const std::vector<std::uint8_t>& bytes, const PsbParseOptions& options) {
    return read_archive(bytes, options, nullptr);
}
PsbDocument psb::read_model_document(const std::vector<std::uint8_t>& bytes, const PsbParseOptions& options,
                                      std::string& legacy_type) {
    return read_archive(bytes, options, &legacy_type);
}

} // namespace serica
