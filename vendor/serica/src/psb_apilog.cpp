// SPDX-License-Identifier: GPL-3.0-or-later
#include "psb_apilog.hpp"
#include "serica/emote_apilog.hpp"
#include "serica/emote_player.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <locale.h>
#include <stdexcept>

namespace serica::psb {
namespace {
using Label = std::array<char, 256>;

#ifndef _WIN32
class NumericCLocale {
public:
    NumericCLocale() {
        static const struct Locale {
            locale_t value = newlocale(LC_NUMERIC_MASK, "C", nullptr);
            ~Locale() { if (value) freelocale(value); }
        } numeric;
        if (!numeric.value || !(previous_ = uselocale(numeric.value)))
            throw std::runtime_error("cannot select the E-mote APILog locale");
    }
    ~NumericCLocale() { uselocale(previous_); }
    NumericCLocale(const NumericCLocale&) = delete;
    NumericCLocale& operator=(const NumericCLocale&) = delete;
private:
    locale_t previous_;
};
#endif

bool ascii_space(char value) noexcept {
    return value == ' ' || (value >= '\t' && value <= '\r');
}

float parse_api_float(const char* input, char** end) {
#ifdef _WIN32
    // Keep the linked CRT's strtof. MinGW's compatibility _strtof_l can use
    // strtod instead, which changes hex input and single-precision rounding.
    const std::string separator = localeconv()->decimal_point;
    if (!separator.empty() && separator != ".") {
        const auto* limit = input;
        while (*limit && !ascii_space(*limit)) ++limit;
        auto token = std::string_view(input, static_cast<std::size_t>(limit - input));
        const auto local_point = token.find(separator);
        token = token.substr(0, local_point);
        const auto point = token.find('.');
        if (point != token.npos || local_point != token.npos) {
            std::string localized(token);
            if (point != token.npos) localized.replace(point, 1, separator);
            char* parsed_end;
            const auto result = std::strtof(localized.c_str(), &parsed_end);
            const auto parsed = static_cast<std::size_t>(parsed_end - localized.c_str());
            auto original_length = parsed;
            if (point != token.npos && parsed > point) {
                original_length = parsed < point + separator.size()
                    ? point : parsed - (separator.size() - 1);
            }
            *end = const_cast<char*>(input + original_length);
            return result;
        }
    }
#else
    const NumericCLocale locale;
#endif
    return std::strtof(input, end);
}

class RecordReader {
public:
    explicit RecordReader(const std::string& record) : current_(record.c_str()) {}

    std::string_view word() noexcept {
        skip_space();
        const auto* begin = current_;
        while (*current_ && !ascii_space(*current_) && current_ - begin < 255)
            ++current_;
        return {begin, static_cast<std::size_t>(current_ - begin)};
    }

    template<class... Args>
    bool read(Args&... args) {
        return (read_one(args) && ...);
    }

private:
    void skip_space() noexcept {
        while (ascii_space(*current_)) ++current_;
    }

    bool read_one(Label& label) noexcept {
        const auto text = word();
        std::copy(text.begin(), text.end(), label.begin());
        label[text.size()] = '\0';
        return !text.empty();
    }

    bool read_one(float& value) {
        skip_space();
        char* end = nullptr;
        const auto converted = parse_api_float(current_, &end);
        if (end == current_ || !std::isfinite(converted)) return false;
        current_ = end;
        value = converted;
        return true;
    }

    bool read_one(std::int32_t& value) {
        skip_space();
        char* end = nullptr;
        const auto converted = std::strtoll(current_, &end, 10);
        if (end == current_ || converted < std::numeric_limits<std::int32_t>::min()
            || converted > std::numeric_limits<std::int32_t>::max()) return false;
        current_ = end;
        value = static_cast<std::int32_t>(converted);
        return true;
    }

    const char* current_;
};

void apply_record(std::string_view command, RecordReader& args, EmotePlayer& player) {
    // Rev3294 ParseAPILog @0x7961a4 consumes records up to the next
    // CalcLayerFrameInfo marker. Unknown records and failed conversions do
    // not dispatch a Player call. Strings have the native %255s width.
    Label label{}, module{};
    float a, b, c, d;
    std::int32_t number;
    if (command == "SetCoord" && args.read(a, b, c, d))
        player.setCoord(a, b, c, d);
    else if (command == "SetScale" && args.read(a, b, c))
        player.setScale(a, b, c);
    else if (command == "SetRot" && args.read(a, b, c))
        player.setRot(a, b, c);
    else if (command == "SetColor" && args.read(number, a, b))
        player.setColor(static_cast<std::uint32_t>(number), a, b);
    else if (command == "SetGrayscale" && args.read(a, b, c))
        player.setGrayscale(a, b, c);
    else if (command == "SetOuterForce" && args.read(label, a, b, c, d))
        player.setOuterForce(label.data(), a, b, c, d);
    else if (command == "SetOuterRot" && args.read(a, b, c))
        player.setOuterRot(a, b, c);
    else if (command == "SetVariable" && args.read(label, a, b, c))
        player.setVariable(label.data(), a, b, c);
    else if (command == "SetVariableDiff" && args.read(module, label, a, b, c))
        player.setVariableDiff(module.data(), label.data(), a, b, c);
    else if (command == "PlayTimeline" && args.read(label, number))
        player.playTimeline(label.data(), static_cast<std::uint32_t>(number));
    else if (command == "StopTimeline" && args.read(label))
        player.stopTimeline(label.data());
    else if (command == "FadeInTimeline" && args.read(label, a, b))
        player.fadeInTimeline(label.data(), a, b);
    else if (command == "FadeOutTimeline" && args.read(label, a, b))
        player.fadeOutTimeline(label.data(), a, b);
    else if (command == "SetTimelineBlendRatio" && args.read(label, a, b, c, number))
        player.setTimelineBlendRatio(label.data(), a, b, c, number != 0);
    else if (command == "Skip")
        player.skip();
    else if (command == "Step")
        player.step();
    else if (command == "Pass")
        player.pass();
}
}

void ApiLogRecord::append_bytes(std::string_view value) {
    if (value.size() >= bytes_.size() - used_) {
        used_ = bytes_.size();
        return;
    }
    std::copy(value.begin(), value.end(), bytes_.begin() + used_);
    used_ += value.size();
}
void ApiLogRecord::append(std::string_view value) {
    append_bytes(" ");
    append_bytes(value);
}
void ApiLogRecord::append(int value) {
    char field[32];
    const int count = std::snprintf(field, sizeof(field), "%d", value);
    if (count < 0 || static_cast<std::size_t>(count) >= sizeof(field))
        throw std::runtime_error("E-mote APILog integer formatting failed");
    append(std::string_view(field, count));
}
void ApiLogRecord::append(float value) {
#ifndef _WIN32
    const NumericCLocale locale;
#endif
    char field[64];
    const int count = std::snprintf(field, sizeof(field), "%f", double(value));
    if (count < 0 || static_cast<std::size_t>(count) >= sizeof(field))
        throw std::runtime_error("E-mote APILog float formatting failed");
    auto size = static_cast<std::size_t>(count);
#ifdef _WIN32
    if (std::isfinite(value)) {
        // The linked CRT determines rounding and all six fractional digits.
        // Normalize only the separator between the digit runs.
        constexpr std::size_t fraction_digits = 6;
        std::size_t separator = field[0] == '-' ? 1 : 0;
        while (field[separator] >= '0' && field[separator] <= '9') ++separator;
        if (size <= fraction_digits || separator >= size - fraction_digits)
            throw std::runtime_error("invalid E-mote APILog float field");
        std::memmove(field + separator + 1, field + size - fraction_digits, fraction_digits);
        field[separator] = '.';
        size = separator + 1 + fraction_digits;
    }
#endif
    append(std::string_view(field, size));
}
std::string_view ApiLogRecord::text() const noexcept {
    if (used_ == bytes_.size()) return "BufferOverflow";
    return {bytes_.data(), used_};
}

float replay_api_log_frame(EmoteApiLog& log, EmotePlayer& player, float fallback_delta) {
    while (const auto* record = log.next_replay_record()) {
        RecordReader args(*record);
        const auto command = args.word();
        if (command == "CalcLayerFrameInfo") {
            float delta;
            if (args.read(delta)) {
                log.set_replay_delta(delta);
                return delta;
            }
        } else {
            apply_record(command, args, player);
        }
    }
    return fallback_delta;
}
}
