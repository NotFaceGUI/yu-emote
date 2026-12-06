// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace serica {

enum class PsbErrorCode { invalid, unsupported, limit };

class PsbError : public std::runtime_error {
public:
    PsbError(PsbErrorCode reason, const char* message)
        : std::runtime_error(message), code(reason) {}
    PsbErrorCode code;
};

struct PsbValue {
    enum class Kind { null, boolean, integer, real, string, chunk, extra_chunk, array, object };
    Kind kind = Kind::null;
    bool boolean = false;
    std::int64_t integer = 0;
    double real = 0;
    std::string string;
    std::uint32_t chunk = 0;
    std::vector<PsbValue> array;
    std::map<std::string, PsbValue, std::less<>> object;

    const PsbValue* find(std::string_view key) const {
        auto found = object.find(key);
        return found == object.end() ? nullptr : &found->second;
    }
};

struct PsbDocument {
    PsbValue root;
    std::vector<std::vector<std::uint8_t>> chunks;
    std::vector<std::vector<std::uint8_t>> extra_chunks;
    // Estimate for retaining parsed nodes and text, computed from the parser's
    // existing counters. Texture and chunk payloads are charged separately.
    std::size_t structure_bytes = 0;
};

struct PsbLimits {
    std::size_t max_file_bytes = 256u << 20;
    std::size_t max_chunk_bytes = 160u << 20;
    std::size_t max_text_bytes = 32u << 20;
    std::size_t max_values = 512u << 10;
    std::size_t max_depth = 128;
};

struct PsbParseOptions {
    PsbLimits limits{};
    std::optional<std::uint32_t> crypt_seed;
    // Receives consecutive mutable parts of a private copy. Takes precedence
    // over crypt_seed. v2 filters only the body when explicitly requested.
    std::function<void(std::uint8_t*, std::size_t)> filter;
    bool accept_mdf = false;
};

// Plain PSB v2 and little-endian v3/v4. Supply a filter or seed for encrypted input.
// Caller bytes remain read-only. Returned nodes and resource bytes own their
// storage. Throws PsbError on invalid input, unsupported format or a limit.
PsbDocument parse_psb_document(const std::vector<std::uint8_t>& bytes,
                               const PsbParseOptions& options = {});

} // namespace serica
