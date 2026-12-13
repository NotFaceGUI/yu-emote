// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace serica {
// Original Bridge payload bounds, not native allocator limits or process RSS.
struct EmoteApiLogLimits {
    std::size_t max_input_bytes = 1024 * 1024;
    std::size_t max_records = 4096;
    std::size_t max_record_bytes = 1024 * 1024; // Sum of logical stored bytes.
    std::size_t max_joined_bytes = 2 * 1024 * 1024;
};
// Replace destination, never append. Source is a length-bearing byte string;
// delimiters have C-string semantics (first NUL ends the character set).
// Empty source or empty delimiter produces one record equal to source.
// Bridge preflight/staging preserves destination on failure; native allocation
// failure after its initial destination clear is not reproduced or promised.
void split_emote_apilog(std::string_view source, std::string_view delimiters,
    std::vector<std::string>& destination, EmoteApiLogLimits limits = {});

struct EmoteApiLogCursor {
    bool assigned = false;
    bool end = false;
    std::uint64_t generation = 0;
    std::size_t index = 0;
};
// Serial record storage and replay cursor. The Player supplies command
// parsing, execution and the initial mode/delta.
class EmoteApiLog final {
public:
    EmoteApiLog(std::uint32_t initial_mode, float initial_replay_delta,
                EmoteApiLogLimits limits = {});
    EmoteApiLog(const EmoteApiLog&) = delete;
    EmoteApiLog& operator=(const EmoteApiLog&) = delete;

    void start_record() noexcept;
    void stop_record() noexcept;
    bool is_recording() const noexcept;
    // State transition only: mode=2, cursor=head, delta=1. No parser/consumer
    // is invoked. Calling this is not evidence of working APILog replay.
    void start_replay() noexcept;
    void stop_replay() noexcept;
    bool is_replaying() const noexcept;
    void clear();
    // Rebuilds the borrowed internal buffer: every record followed by CRLF,
    // including the last and empty records. A caller needing native C-string
    // visibility uses c_str(); this string also preserves bytes after a NUL.
    const std::string& get() const;
    // Native input is a C string. nullptr safely rejects, never means empty.
    void set(const char* text);
    void set(std::string_view text);

    // Explicit writer protocol only. The real caller supplies its already
    // evidenced record bytes and prior call depth; no domain action is faked.
    bool append_record(std::string_view record, std::uint32_t prior_call_depth);
    // Advance before delivering a record. A later read at end switches off
    // replay, leaving the caller's frame delta in force for that frame.
    const std::string* next_replay_record() noexcept;
    void set_replay_delta(float delta) noexcept { replay_delta_ = delta; }
    std::uint32_t mode() const noexcept { return mode_; }
    float replay_delta() const noexcept { return replay_delta_; }
    EmoteApiLogCursor replay_cursor() const noexcept { return cursor_; }
    bool replay_cursor_valid() const noexcept;
    const std::vector<std::string>& records() const noexcept { return records_; }
    std::string_view cached_joined_bytes() const noexcept { return joined_; }
private:
    void require_next_generation() const;
    EmoteApiLogLimits limits_;
    std::vector<std::string> records_;
    mutable std::string joined_;
    std::size_t record_bytes_ = 0;
    std::uint32_t mode_;
    float replay_delta_;
    std::uint64_t generation_ = 1;
    EmoteApiLogCursor cursor_;
};
} // namespace serica
