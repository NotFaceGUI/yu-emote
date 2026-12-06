// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <array>
#include <string_view>

namespace serica {
class EmoteApiLog;
class EmotePlayer;
namespace psb {
class ApiLogRecord {
public:
    explicit ApiLogRecord(std::string_view command) { append_bytes(command); }
    void append(std::string_view value);
    void append(int value);
    void append(float value);
    std::string_view text() const noexcept;
private:
    void append_bytes(std::string_view value);
    std::array<char, 1024> bytes_{};
    std::size_t used_ = 0;
};
float replay_api_log_frame(EmoteApiLog& log, EmotePlayer& player, float fallback_delta);
}
}
