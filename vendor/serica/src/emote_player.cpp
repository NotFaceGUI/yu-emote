// SPDX-License-Identifier: GPL-3.0-or-later
#include "serica/emote_player.hpp"
#include <stdexcept>
#include <thread>

namespace serica {
namespace detail {
struct EmotePlayerOwner {
    std::shared_ptr<EmotePlayer> player;
};
struct EmotePlayerLifetime {
    EmotePlayer* player;
    std::weak_ptr<EmotePlayerOwner> owner;
    std::thread::id thread = std::this_thread::get_id();
    explicit EmotePlayerLifetime(EmotePlayer* value) : player(value) {}
};
}
EmotePlayerHandle::EmotePlayerHandle(const std::shared_ptr<detail::EmotePlayerLifetime>& value)
    : lifetime_(value), present_(true) {}
bool EmotePlayerHandle::expired() const noexcept {
    const auto retained = lifetime_.lock();
    return !retained || !retained->player;
}
EmotePlayer& EmotePlayerHandle::resolve() const {
    const auto retained = lifetime_.lock();
    if (!retained)
        throw std::logic_error("E-mote borrowed Player is expired");
    if (retained->thread != std::this_thread::get_id())
        throw std::logic_error("E-mote Player belongs to its construction thread");
    if (!retained->player)
        throw std::logic_error("E-mote borrowed Player is expired");
    return *retained->player;
}
bool EmotePlayerHandle::same_player(const EmotePlayerHandle& other) const noexcept {
    return present_ == other.present_ && !lifetime_.owner_before(other.lifetime_)
        && !other.lifetime_.owner_before(lifetime_);
}
EmotePlayerHandle EmotePlayerHandle::owning(std::shared_ptr<EmotePlayer> player) {
    if (!player) return {};
    auto result = player->borrowed_handle();
    auto& owner = player->lifetime_->owner;
    result.owner_ = owner.lock();
    if (!result.owner_) {
        result.owner_ = std::make_shared<detail::EmotePlayerOwner>();
        owner = result.owner_;
        result.owner_->player = std::move(player);
    }
    return result;
}
EmotePlayer* EmotePlayerHandle::owned_player() const noexcept {
    const auto* const player = owner_ ? owner_->player.get() : nullptr;
    return player ? player->lifetime_->player : nullptr;
}
EmotePlayer::EmotePlayer() : lifetime_(std::make_shared<detail::EmotePlayerLifetime>(this)) {}
EmotePlayer::~EmotePlayer() { invalidate_handles(); }
EmotePlayerHandle EmotePlayer::borrowed_handle() const { return EmotePlayerHandle(lifetime_); }
void EmotePlayer::invalidate_handles() noexcept { lifetime_->player = nullptr; }
std::shared_ptr<EmotePlayer> EmotePlayer::retire_owned_player() noexcept {
    invalidate_handles();
    const auto owner = lifetime_->owner.lock();
    return owner ? std::move(owner->player) : nullptr;
}
namespace {
[[noreturn]] void unsupported(const char* name) {
    throw std::logic_error(std::string("E-mote backend does not support ") + name);
}
}
std::string EmotePlayer::describe() const { unsupported("__tostring"); }
const std::array<EmoteMethodInfo, 98>& emote_player_methods() noexcept {
    static constexpr std::array<EmoteMethodInfo, 98> methods{{
        {EmoteMethod::addRef, "addRef", 0, false},
        {EmoteMethod::addUserDefinedVariable, "addUserDefinedVariable", 1, false},
        {EmoteMethod::assignState, "assignState", 1, false},
        {EmoteMethod::clearAPILog, "clearAPILog", 0, false},
        {EmoteMethod::clone, "clone", 0, false},
        {EmoteMethod::countCharaProfiles, "countCharaProfiles", 0, true},
        {EmoteMethod::countDiffTimelines, "countDiffTimelines", 0, true},
        {EmoteMethod::countMainTimelines, "countMainTimelines", 0, true},
        {EmoteMethod::countPlayingTimelines, "countPlayingTimelines", 0, true},
        {EmoteMethod::countVariableFrameAt, "countVariableFrameAt", 1, true},
        {EmoteMethod::countVariables, "countVariables", 0, true},
        {EmoteMethod::fadeInTimeline, "fadeInTimeline", 3, false},
        {EmoteMethod::fadeOutTimeline, "fadeOutTimeline", 3, false},
        {EmoteMethod::getAPILog, "getAPILog", 0, true},
        {EmoteMethod::getBlinkEnabled, "getBlinkEnabled", 0, true},
        {EmoteMethod::getBustScale, "getBustScale", 0, true},
        {EmoteMethod::getCharaHeight, "getCharaHeight", 0, true},
        {EmoteMethod::getCharaProfile, "getCharaProfile", 1, true},
        {EmoteMethod::getCharaProfileLabelAt, "getCharaProfileLabelAt", 1, true},
        {EmoteMethod::getColor, "getColor", 0, true},
        {EmoteMethod::getCoord, "getCoord", 2, true},
        {EmoteMethod::getDiffTimelineLabelAt, "getDiffTimelineLabelAt", 1, true},
        {EmoteMethod::getGrayscale, "getGrayscale", 0, true},
        {EmoteMethod::getHairScale, "getHairScale", 0, true},
        {EmoteMethod::getMainTimelineLabelAt, "getMainTimelineLabelAt", 1, true},
        {EmoteMethod::getMeshDivisionRatio, "getMeshDivisionRatio", 0, true},
        {EmoteMethod::getOuterForce, "getOuterForce", 3, true},
        {EmoteMethod::getOuterRot, "getOuterRot", 0, true},
        {EmoteMethod::getPartsScale, "getPartsScale", 0, true},
        {EmoteMethod::getPlayingTimelineFlagsAt, "getPlayingTimelineFlagsAt", 1, true},
        {EmoteMethod::getPlayingTimelineLabelAt, "getPlayingTimelineLabelAt", 1, true},
        {EmoteMethod::getQueuing, "getQueuing", 0, true},
        {EmoteMethod::getRot, "getRot", 0, true},
        {EmoteMethod::getScale, "getScale", 0, true},
        {EmoteMethod::getSmoothing, "getSmoothing", 0, true},
        {EmoteMethod::getState, "getState", 1, false},
        {EmoteMethod::getStereovisionEnabled, "getStereovisionEnabled", 0, true},
        {EmoteMethod::getStereovisionParallaxRatio, "getStereovisionParallaxRatio", 0, true},
        {EmoteMethod::getStereovisionRenderScreen, "getStereovisionRenderScreen", 0, true},
        {EmoteMethod::getStereovisionVolume, "getStereovisionVolume", 0, true},
        {EmoteMethod::getSuitableClearColor, "getSuitableClearColor", 0, true},
        {EmoteMethod::getTimelineBlendRatio, "getTimelineBlendRatio", 1, true},
        {EmoteMethod::getTimelineTotalFrameCount, "getTimelineTotalFrameCount", 1, true},
        {EmoteMethod::getVariable, "getVariable", 1, true},
        {EmoteMethod::getVariableDiff, "getVariableDiff", 2, true},
        {EmoteMethod::getVariableFrameLabelAt, "getVariableFrameLabelAt", 2, true},
        {EmoteMethod::getVariableFrameValueAt, "getVariableFrameValueAt", 2, true},
        {EmoteMethod::getVariableLabelAt, "getVariableLabelAt", 1, true},
        {EmoteMethod::hide, "hide", 0, false},
        {EmoteMethod::initCore, "initCore", 0, false},
        {EmoteMethod::isAnimating, "isAnimating", 0, true},
        {EmoteMethod::isAsOriginalScale, "isAsOriginalScale", 0, true},
        {EmoteMethod::isCharaProfileAvailable, "isCharaProfileAvailable", 0, true},
        {EmoteMethod::isHidden, "isHidden", 0, true},
        {EmoteMethod::isLoopTimeline, "isLoopTimeline", 1, true},
        {EmoteMethod::isModified, "isModified", 0, true},
        {EmoteMethod::isRecordingAPILog, "isRecordingAPILog", 0, true},
        {EmoteMethod::isReplayingAPILog, "isReplayingAPILog", 0, true},
        {EmoteMethod::isTimelinePlaying, "isTimelinePlaying", 1, true},
        {EmoteMethod::pass, "pass", 0, false},
        {EmoteMethod::playTimeline, "playTimeline", 2, false},
        {EmoteMethod::progress, "progress", 1, false},
        {EmoteMethod::refCount, "refCount", 0, true},
        {EmoteMethod::release, "release", 0, false},
        {EmoteMethod::render, "render", 0, false},
        {EmoteMethod::setAPILog, "setAPILog", 1, false},
        {EmoteMethod::setAsOriginalScale, "setAsOriginalScale", 1, false},
        {EmoteMethod::setBlinkEnabled, "setBlinkEnabled", 1, false},
        {EmoteMethod::setBustScale, "setBustScale", 1, false},
        {EmoteMethod::setColor, "setColor", 3, false},
        {EmoteMethod::setCoord, "setCoord", 4, false},
        {EmoteMethod::setGrayscale, "setGrayscale", 3, false},
        {EmoteMethod::setHairScale, "setHairScale", 1, false},
        {EmoteMethod::setMeshDivisionRatio, "setMeshDivisionRatio", 1, false},
        {EmoteMethod::setOuterForce, "setOuterForce", 5, false},
        {EmoteMethod::setOuterRot, "setOuterRot", 3, false},
        {EmoteMethod::setPartsScale, "setPartsScale", 1, false},
        {EmoteMethod::setQueuing, "setQueuing", 1, false},
        {EmoteMethod::setRot, "setRot", 3, false},
        {EmoteMethod::setScale, "setScale", 3, false},
        {EmoteMethod::setSmoothing, "setSmoothing", 1, false},
        {EmoteMethod::setStereovisionEnabled, "setStereovisionEnabled", 1, false},
        {EmoteMethod::setStereovisionParallaxRatio, "setStereovisionParallaxRatio", 1, false},
        {EmoteMethod::setStereovisionRenderScreen, "setStereovisionRenderScreen", 1, false},
        {EmoteMethod::setStereovisionVolume, "setStereovisionVolume", 1, false},
        {EmoteMethod::setTimelineBlendRatio, "setTimelineBlendRatio", 5, false},
        {EmoteMethod::setVariable, "setVariable", 4, false},
        {EmoteMethod::setVariableDiff, "setVariableDiff", 5, false},
        {EmoteMethod::show, "show", 0, false},
        {EmoteMethod::skip, "skip", 0, false},
        {EmoteMethod::startRecordAPILog, "startRecordAPILog", 0, false},
        {EmoteMethod::startReplayAPILog, "startReplayAPILog", 0, false},
        {EmoteMethod::startWind, "startWind", 5, false},
        {EmoteMethod::step, "step", 0, false},
        {EmoteMethod::stopRecordAPILog, "stopRecordAPILog", 0, false},
        {EmoteMethod::stopReplayAPILog, "stopReplayAPILog", 0, false},
        {EmoteMethod::stopTimeline, "stopTimeline", 1, false},
        {EmoteMethod::stopWind, "stopWind", 0, false},
    }};
    return methods;
}
std::uint32_t EmotePlayer::addRef() {
    unsupported("addRef");
}
void EmotePlayer::addUserDefinedVariable(const char* arg0) {
    (void)arg0;
    unsupported("addUserDefinedVariable");
}
void EmotePlayer::assignState(EmotePlayer* arg0) {
    (void)arg0;
    unsupported("assignState");
}
void EmotePlayer::clearAPILog() {
    unsupported("clearAPILog");
}
EmotePlayerHandle EmotePlayer::clone() {
    unsupported("clone");
}
std::uint32_t EmotePlayer::countCharaProfiles() const {
    unsupported("countCharaProfiles");
}
std::uint32_t EmotePlayer::countDiffTimelines() const {
    unsupported("countDiffTimelines");
}
std::uint32_t EmotePlayer::countMainTimelines() const {
    unsupported("countMainTimelines");
}
std::uint32_t EmotePlayer::countPlayingTimelines() const {
    unsupported("countPlayingTimelines");
}
std::uint32_t EmotePlayer::countVariableFrameAt(std::uint32_t arg0) const {
    (void)arg0;
    unsupported("countVariableFrameAt");
}
std::uint32_t EmotePlayer::countVariables() const {
    unsupported("countVariables");
}
void EmotePlayer::fadeInTimeline(const char* arg0, float arg1, float arg2) {
    (void)arg0;
    (void)arg1;
    (void)arg2;
    unsupported("fadeInTimeline");
}
void EmotePlayer::fadeOutTimeline(const char* arg0, float arg1, float arg2) {
    (void)arg0;
    (void)arg1;
    (void)arg2;
    unsupported("fadeOutTimeline");
}
std::optional<std::string> EmotePlayer::getAPILog() const {
    unsupported("getAPILog");
}
bool EmotePlayer::getBlinkEnabled() const {
    unsupported("getBlinkEnabled");
}
float EmotePlayer::getBustScale() const {
    unsupported("getBustScale");
}
float EmotePlayer::getCharaHeight() const {
    unsupported("getCharaHeight");
}
float EmotePlayer::getCharaProfile(const char* arg0) const {
    (void)arg0;
    unsupported("getCharaProfile");
}
std::optional<std::string> EmotePlayer::getCharaProfileLabelAt(std::uint32_t arg0) const {
    (void)arg0;
    unsupported("getCharaProfileLabelAt");
}
std::uint32_t EmotePlayer::getColor() const {
    unsupported("getColor");
}
void EmotePlayer::getCoord(float& arg0, float& arg1) const {
    (void)arg0;
    (void)arg1;
    unsupported("getCoord");
}
std::optional<std::string> EmotePlayer::getDiffTimelineLabelAt(std::uint32_t arg0) const {
    (void)arg0;
    unsupported("getDiffTimelineLabelAt");
}
float EmotePlayer::getGrayscale() const {
    unsupported("getGrayscale");
}
float EmotePlayer::getHairScale() const {
    unsupported("getHairScale");
}
std::optional<std::string> EmotePlayer::getMainTimelineLabelAt(std::uint32_t arg0) const {
    (void)arg0;
    unsupported("getMainTimelineLabelAt");
}
float EmotePlayer::getMeshDivisionRatio() const {
    unsupported("getMeshDivisionRatio");
}
void EmotePlayer::getOuterForce(const char* arg0, float& arg1, float& arg2) const {
    (void)arg0;
    (void)arg1;
    (void)arg2;
    unsupported("getOuterForce");
}
float EmotePlayer::getOuterRot() const {
    unsupported("getOuterRot");
}
float EmotePlayer::getPartsScale() const {
    unsupported("getPartsScale");
}
std::uint32_t EmotePlayer::getPlayingTimelineFlagsAt(std::uint32_t arg0) const {
    (void)arg0;
    unsupported("getPlayingTimelineFlagsAt");
}
std::optional<std::string> EmotePlayer::getPlayingTimelineLabelAt(std::uint32_t arg0) const {
    (void)arg0;
    unsupported("getPlayingTimelineLabelAt");
}
bool EmotePlayer::getQueuing() const {
    unsupported("getQueuing");
}
float EmotePlayer::getRot() const {
    unsupported("getRot");
}
float EmotePlayer::getScale() const {
    unsupported("getScale");
}
bool EmotePlayer::getSmoothing() const {
    unsupported("getSmoothing");
}
float EmotePlayer::getState(const char* arg0) {
    (void)arg0;
    unsupported("getState");
}
bool EmotePlayer::getStereovisionEnabled() const {
    unsupported("getStereovisionEnabled");
}
float EmotePlayer::getStereovisionParallaxRatio() const {
    unsupported("getStereovisionParallaxRatio");
}
std::uint32_t EmotePlayer::getStereovisionRenderScreen() const {
    unsupported("getStereovisionRenderScreen");
}
float EmotePlayer::getStereovisionVolume() const {
    unsupported("getStereovisionVolume");
}
std::uint32_t EmotePlayer::getSuitableClearColor() const {
    unsupported("getSuitableClearColor");
}
float EmotePlayer::getTimelineBlendRatio(const char* arg0) const {
    (void)arg0;
    unsupported("getTimelineBlendRatio");
}
float EmotePlayer::getTimelineTotalFrameCount(const char* arg0) const {
    (void)arg0;
    unsupported("getTimelineTotalFrameCount");
}
float EmotePlayer::getVariable(const char* arg0) const {
    (void)arg0;
    unsupported("getVariable");
}
float EmotePlayer::getVariableDiff(const char* arg0, const char* arg1) const {
    (void)arg0;
    (void)arg1;
    unsupported("getVariableDiff");
}
std::optional<std::string> EmotePlayer::getVariableFrameLabelAt(std::uint32_t arg0, std::uint32_t arg1) const {
    (void)arg0;
    (void)arg1;
    unsupported("getVariableFrameLabelAt");
}
float EmotePlayer::getVariableFrameValueAt(std::uint32_t arg0, std::uint32_t arg1) const {
    (void)arg0;
    (void)arg1;
    unsupported("getVariableFrameValueAt");
}
std::optional<std::string> EmotePlayer::getVariableLabelAt(std::uint32_t arg0) const {
    (void)arg0;
    unsupported("getVariableLabelAt");
}
void EmotePlayer::hide() {
    unsupported("hide");
}
void EmotePlayer::initCore() {
    unsupported("initCore");
}
bool EmotePlayer::isAnimating() const {
    unsupported("isAnimating");
}
bool EmotePlayer::isAsOriginalScale() const {
    unsupported("isAsOriginalScale");
}
bool EmotePlayer::isCharaProfileAvailable() const {
    unsupported("isCharaProfileAvailable");
}
bool EmotePlayer::isHidden() const {
    unsupported("isHidden");
}
bool EmotePlayer::isLoopTimeline(const char* arg0) const {
    (void)arg0;
    unsupported("isLoopTimeline");
}
bool EmotePlayer::isModified() const {
    unsupported("isModified");
}
bool EmotePlayer::isRecordingAPILog() const {
    unsupported("isRecordingAPILog");
}
bool EmotePlayer::isReplayingAPILog() const {
    unsupported("isReplayingAPILog");
}
bool EmotePlayer::isTimelinePlaying(const char* arg0) const {
    (void)arg0;
    unsupported("isTimelinePlaying");
}
void EmotePlayer::pass() {
    unsupported("pass");
}
void EmotePlayer::playTimeline(const char* arg0, std::uint32_t arg1) {
    (void)arg0;
    (void)arg1;
    unsupported("playTimeline");
}
void EmotePlayer::progress(float arg0) {
    (void)arg0;
    unsupported("progress");
}
std::uint32_t EmotePlayer::refCount() const {
    unsupported("refCount");
}
std::uint32_t EmotePlayer::release() {
    unsupported("release");
}
void EmotePlayer::render() {
    unsupported("render");
}
void EmotePlayer::setAPILog(const char* arg0) {
    (void)arg0;
    unsupported("setAPILog");
}
void EmotePlayer::setAsOriginalScale(bool arg0) {
    (void)arg0;
    unsupported("setAsOriginalScale");
}
void EmotePlayer::setBlinkEnabled(bool arg0) {
    (void)arg0;
    unsupported("setBlinkEnabled");
}
void EmotePlayer::setBustScale(float arg0) {
    (void)arg0;
    unsupported("setBustScale");
}
void EmotePlayer::setColor(std::uint32_t arg0, float arg1, float arg2) {
    (void)arg0;
    (void)arg1;
    (void)arg2;
    unsupported("setColor");
}
void EmotePlayer::setCoord(float arg0, float arg1, float arg2, float arg3) {
    (void)arg0;
    (void)arg1;
    (void)arg2;
    (void)arg3;
    unsupported("setCoord");
}
void EmotePlayer::setGrayscale(float arg0, float arg1, float arg2) {
    (void)arg0;
    (void)arg1;
    (void)arg2;
    unsupported("setGrayscale");
}
void EmotePlayer::setHairScale(float arg0) {
    (void)arg0;
    unsupported("setHairScale");
}
void EmotePlayer::setMeshDivisionRatio(float arg0) {
    (void)arg0;
    unsupported("setMeshDivisionRatio");
}
void EmotePlayer::setOuterForce(const char* arg0, float arg1, float arg2, float arg3, float arg4) {
    (void)arg0;
    (void)arg1;
    (void)arg2;
    (void)arg3;
    (void)arg4;
    unsupported("setOuterForce");
}
void EmotePlayer::setOuterRot(float arg0, float arg1, float arg2) {
    (void)arg0;
    (void)arg1;
    (void)arg2;
    unsupported("setOuterRot");
}
void EmotePlayer::setPartsScale(float arg0) {
    (void)arg0;
    unsupported("setPartsScale");
}
void EmotePlayer::setQueuing(bool arg0) {
    (void)arg0;
    unsupported("setQueuing");
}
void EmotePlayer::setRot(float arg0, float arg1, float arg2) {
    (void)arg0;
    (void)arg1;
    (void)arg2;
    unsupported("setRot");
}
void EmotePlayer::setScale(float arg0, float arg1, float arg2) {
    (void)arg0;
    (void)arg1;
    (void)arg2;
    unsupported("setScale");
}
void EmotePlayer::setSmoothing(bool arg0) {
    (void)arg0;
    unsupported("setSmoothing");
}
void EmotePlayer::setStereovisionEnabled(bool arg0) {
    (void)arg0;
    unsupported("setStereovisionEnabled");
}
void EmotePlayer::setStereovisionParallaxRatio(float arg0) {
    (void)arg0;
    unsupported("setStereovisionParallaxRatio");
}
void EmotePlayer::setStereovisionRenderScreen(std::uint32_t arg0) {
    (void)arg0;
    unsupported("setStereovisionRenderScreen");
}
void EmotePlayer::setStereovisionVolume(float arg0) {
    (void)arg0;
    unsupported("setStereovisionVolume");
}
void EmotePlayer::setTimelineBlendRatio(const char* arg0, float arg1, float arg2, float arg3, bool arg4) {
    (void)arg0;
    (void)arg1;
    (void)arg2;
    (void)arg3;
    (void)arg4;
    unsupported("setTimelineBlendRatio");
}
void EmotePlayer::setVariable(const char* arg0, float arg1, float arg2, float arg3) {
    (void)arg0;
    (void)arg1;
    (void)arg2;
    (void)arg3;
    unsupported("setVariable");
}
void EmotePlayer::setVariableDiff(const char* arg0, const char* arg1, float arg2, float arg3, float arg4) {
    (void)arg0;
    (void)arg1;
    (void)arg2;
    (void)arg3;
    (void)arg4;
    unsupported("setVariableDiff");
}
void EmotePlayer::show() {
    unsupported("show");
}
void EmotePlayer::skip() {
    unsupported("skip");
}
void EmotePlayer::startRecordAPILog() {
    unsupported("startRecordAPILog");
}
void EmotePlayer::startReplayAPILog() {
    unsupported("startReplayAPILog");
}
void EmotePlayer::startWind(float arg0, float arg1, float arg2, float arg3, float arg4) {
    (void)arg0;
    (void)arg1;
    (void)arg2;
    (void)arg3;
    (void)arg4;
    unsupported("startWind");
}
void EmotePlayer::step() {
    unsupported("step");
}
void EmotePlayer::stopRecordAPILog() {
    unsupported("stopRecordAPILog");
}
void EmotePlayer::stopReplayAPILog() {
    unsupported("stopReplayAPILog");
}
void EmotePlayer::stopTimeline(const char* arg0) {
    (void)arg0;
    unsupported("stopTimeline");
}
void EmotePlayer::stopWind() {
    unsupported("stopWind");
}
} // namespace serica
