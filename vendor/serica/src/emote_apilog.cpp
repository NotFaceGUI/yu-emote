// SPDX-License-Identifier: GPL-3.0-or-later
#include "serica/emote_apilog.hpp"
#include <limits>
#include <stdexcept>
#include <utility>

namespace serica {
namespace {
void validate_limits(const EmoteApiLogLimits& limits) {
    if (!limits.max_input_bytes || !limits.max_records || !limits.max_record_bytes || !limits.max_joined_bytes)
        throw std::invalid_argument("APILog payload limits must be positive");
}
std::string_view c_prefix(std::string_view value) {
    return value.substr(0, value.find('\0'));
}
template<class Emit> void split_records(std::string_view source, std::string_view delimiters, Emit emit) {
    if (source.empty() || delimiters.empty()) { emit(source); return; }
    std::size_t first = 0;
    for (;;) {
        const auto boundary = source.find_first_of(delimiters, first);
        if (boundary == source.npos) { emit(source.substr(first)); return; }
        emit(source.substr(first, boundary - first));
        first = source.find_first_not_of(delimiters, boundary);
        if (first == source.npos) return;
    }
}
} // namespace
void split_emote_apilog(std::string_view source, std::string_view delimiters,
    std::vector<std::string>& destination, EmoteApiLogLimits limits) {
    validate_limits(limits);
    delimiters = c_prefix(delimiters);
    if (source.size() > limits.max_input_bytes || delimiters.size() > limits.max_input_bytes)
        throw std::length_error("APILog split input exceeds its payload limit");
    std::size_t count = 0, bytes = 0;
    split_records(source, delimiters, [&](std::string_view record) {
        if (count == limits.max_records || record.size() > limits.max_record_bytes - bytes)
            throw std::length_error("APILog split records exceed their payload limits");
        ++count; bytes += record.size();
    });
    std::vector<std::string> prepared;
    prepared.reserve(count);
    split_records(source, delimiters, [&](std::string_view record) { prepared.emplace_back(record); });
    destination.swap(prepared);
}
EmoteApiLog::EmoteApiLog(std::uint32_t initial_mode, float initial_replay_delta,
    EmoteApiLogLimits limits) : limits_(limits), mode_(initial_mode), replay_delta_(initial_replay_delta) {
    validate_limits(limits_);
}
void EmoteApiLog::start_record() noexcept { mode_ = 1; }
void EmoteApiLog::stop_record() noexcept { mode_ = 0; }
bool EmoteApiLog::is_recording() const noexcept { return mode_ == 1; }
void EmoteApiLog::start_replay() noexcept {
    mode_ = 2;
    cursor_ = {true, records_.empty(), generation_, 0};
    replay_delta_ = 1.0f;
}
void EmoteApiLog::stop_replay() noexcept { mode_ = 0; }
bool EmoteApiLog::is_replaying() const noexcept { return mode_ == 2; }
void EmoteApiLog::require_next_generation() const {
    if (generation_ == std::numeric_limits<std::uint64_t>::max())
        throw std::length_error("APILog record generation exhausted");
}
void EmoteApiLog::clear() {
    require_next_generation();
    records_.clear(); record_bytes_ = 0;
    ++generation_;
    joined_.clear();
    mode_ = 0;
    // Native Clear does not rewrite cursor/delta. Keep the logical descriptor,
    // but reject its old generation instead of retaining a dangling list node.
}
const std::string& EmoteApiLog::get() const {
    if (records_.size() > limits_.max_joined_bytes / 2
        || record_bytes_ > limits_.max_joined_bytes - records_.size() * 2)
        throw std::length_error("APILog joined output exceeds its payload limit");
    std::string prepared;
    prepared.reserve(record_bytes_ + records_.size() * 2);
    for (const auto& record : records_) { prepared.append(record); prepared.append("\r\n", 2); }
    joined_.swap(prepared);
    return joined_;
}
void EmoteApiLog::set(const char* text) {
    if (!text) throw std::invalid_argument("APILog Set requires a nonnull C string");
    std::size_t size = 0;
    while (text[size]) {
        if (size == limits_.max_input_bytes)
            throw std::length_error("APILog C string exceeds its input limit");
        ++size;
    }
    set(std::string_view(text, size));
}
void EmoteApiLog::set(std::string_view text) {
    require_next_generation();
    text = c_prefix(text);
    split_emote_apilog(text, "\r\n", records_, limits_);
    ++generation_;
    record_bytes_ = 0;
    for (const auto& record : records_) record_bytes_ += record.size();
    // The native loop writes mode zero for every resulting record. All
    // successful supported splits have at least one record, including "".
    if (!records_.empty()) mode_ = 0;
    // Set does not clear/rebuild the old Get buffer or change cursor/delta.
}
bool EmoteApiLog::append_record(std::string_view record, std::uint32_t prior_call_depth) {
    if (mode_ != 1 || prior_call_depth != 0) return false;
    if (records_.size() == limits_.max_records || record.size() > limits_.max_record_bytes - record_bytes_)
        throw std::length_error("APILog writer exceeds its record payload limits");
    const auto bytes = record.size();
    records_.emplace_back(record);
    record_bytes_ += bytes;
    return true;
}
const std::string* EmoteApiLog::next_replay_record() noexcept {
    if (!is_replaying()) return nullptr;
    if (!replay_cursor_valid() || cursor_.end) {
        stop_replay();
        return nullptr;
    }
    const auto& record = records_[cursor_.index++];
    cursor_.end = cursor_.index == records_.size();
    return &record;
}
bool EmoteApiLog::replay_cursor_valid() const noexcept {
    return cursor_.assigned && cursor_.generation == generation_
        && (cursor_.end || cursor_.index < records_.size());
}
} // namespace serica
