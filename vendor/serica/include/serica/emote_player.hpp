// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace serica {
class EmotePlayer;
namespace detail { struct EmotePlayerLifetime; struct EmotePlayerOwner; }

// Borrowed, invalidatable identity. Keeping this token never keeps Player alive.
// Resolve and use synchronously on the Player construction thread. The backend
// must not reenter Lua. A successful final Release consumes the Player, so
// afterwards the caller must resolve the handle again before using it.
// expired(), borrowed_handle() and explicit invalidation are serial-owner
// operations too; this token does not make concurrent destruction safe.
class EmotePlayerHandle {
public:
    EmotePlayerHandle() = default;
    bool empty() const noexcept { return !present_; }
    // An owning handle retains the live Player until final Release or until
    // the last copy of its owner is destroyed.
    static EmotePlayerHandle owning(std::shared_ptr<EmotePlayer>);
    bool owns_player() const noexcept { return bool(owner_); }
    // Call-only access for the owning producer. Returns null after retirement.
    EmotePlayer* owned_player() const noexcept;
    bool expired() const noexcept;
    EmotePlayer& resolve() const;
    bool same_player(const EmotePlayerHandle& other) const noexcept;
private:
    friend class EmotePlayer;
    explicit EmotePlayerHandle(const std::shared_ptr<detail::EmotePlayerLifetime>&);
    std::weak_ptr<detail::EmotePlayerLifetime> lifetime_;
    bool present_ = false;
    std::shared_ptr<detail::EmotePlayerOwner> owner_;
};

enum class EmoteMethod : std::uint8_t {
    addRef,
    addUserDefinedVariable,
    assignState,
    clearAPILog,
    clone,
    countCharaProfiles,
    countDiffTimelines,
    countMainTimelines,
    countPlayingTimelines,
    countVariableFrameAt,
    countVariables,
    fadeInTimeline,
    fadeOutTimeline,
    getAPILog,
    getBlinkEnabled,
    getBustScale,
    getCharaHeight,
    getCharaProfile,
    getCharaProfileLabelAt,
    getColor,
    getCoord,
    getDiffTimelineLabelAt,
    getGrayscale,
    getHairScale,
    getMainTimelineLabelAt,
    getMeshDivisionRatio,
    getOuterForce,
    getOuterRot,
    getPartsScale,
    getPlayingTimelineFlagsAt,
    getPlayingTimelineLabelAt,
    getQueuing,
    getRot,
    getScale,
    getSmoothing,
    getState,
    getStereovisionEnabled,
    getStereovisionParallaxRatio,
    getStereovisionRenderScreen,
    getStereovisionVolume,
    getSuitableClearColor,
    getTimelineBlendRatio,
    getTimelineTotalFrameCount,
    getVariable,
    getVariableDiff,
    getVariableFrameLabelAt,
    getVariableFrameValueAt,
    getVariableLabelAt,
    hide,
    initCore,
    isAnimating,
    isAsOriginalScale,
    isCharaProfileAvailable,
    isHidden,
    isLoopTimeline,
    isModified,
    isRecordingAPILog,
    isReplayingAPILog,
    isTimelinePlaying,
    pass,
    playTimeline,
    progress,
    refCount,
    release,
    render,
    setAPILog,
    setAsOriginalScale,
    setBlinkEnabled,
    setBustScale,
    setColor,
    setCoord,
    setGrayscale,
    setHairScale,
    setMeshDivisionRatio,
    setOuterForce,
    setOuterRot,
    setPartsScale,
    setQueuing,
    setRot,
    setScale,
    setSmoothing,
    setStereovisionEnabled,
    setStereovisionParallaxRatio,
    setStereovisionRenderScreen,
    setStereovisionVolume,
    setTimelineBlendRatio,
    setVariable,
    setVariableDiff,
    show,
    skip,
    startRecordAPILog,
    startReplayAPILog,
    startWind,
    step,
    stopRecordAPILog,
    stopReplayAPILog,
    stopTimeline,
    stopWind,
    count
};
struct EmoteMethodInfo {
    EmoteMethod method;
    std::string_view lua_name;
    std::uint8_t explicit_arguments;
    bool const_member;
};
const std::array<EmoteMethodInfo, 98>& emote_player_methods() noexcept;

// Typed embedding boundary, not an E-mote implementation. Every default method
// explicitly rejects. supports() is an affirmative backend capability list;
// registrations alone do not establish that any SDK domain is implemented.
// Strings preserve null versus empty; returned strings are copied before Lua
// publication. clone() returns an interface identity, never an implicit Proxy.
class EmotePlayer {
public:
    EmotePlayer();
    virtual ~EmotePlayer();
    EmotePlayer(const EmotePlayer&) = delete;
    EmotePlayer& operator=(const EmotePlayer&) = delete;
    EmotePlayer(EmotePlayer&&) = delete;
    EmotePlayer& operator=(EmotePlayer&&) = delete;
    EmotePlayerHandle borrowed_handle() const;
    void invalidate_handles() noexcept;
    virtual bool supports(EmoteMethod) const noexcept { return false; }
    virtual bool supports_description() const noexcept { return false; }
    virtual std::string describe() const;
    virtual std::uint32_t addRef();
    virtual void addUserDefinedVariable(const char* arg0);
    virtual void assignState(EmotePlayer* arg0);
    virtual void clearAPILog();
    virtual EmotePlayerHandle clone();
    virtual std::uint32_t countCharaProfiles() const;
    virtual std::uint32_t countDiffTimelines() const;
    virtual std::uint32_t countMainTimelines() const;
    virtual std::uint32_t countPlayingTimelines() const;
    virtual std::uint32_t countVariableFrameAt(std::uint32_t arg0) const;
    virtual std::uint32_t countVariables() const;
    virtual void fadeInTimeline(const char* arg0, float arg1, float arg2);
    virtual void fadeOutTimeline(const char* arg0, float arg1, float arg2);
    virtual std::optional<std::string> getAPILog() const;
    virtual bool getBlinkEnabled() const;
    virtual float getBustScale() const;
    virtual float getCharaHeight() const;
    virtual float getCharaProfile(const char* arg0) const;
    virtual std::optional<std::string> getCharaProfileLabelAt(std::uint32_t arg0) const;
    virtual std::uint32_t getColor() const;
    virtual void getCoord(float& arg0, float& arg1) const;
    virtual std::optional<std::string> getDiffTimelineLabelAt(std::uint32_t arg0) const;
    virtual float getGrayscale() const;
    virtual float getHairScale() const;
    virtual std::optional<std::string> getMainTimelineLabelAt(std::uint32_t arg0) const;
    virtual float getMeshDivisionRatio() const;
    virtual void getOuterForce(const char* arg0, float& arg1, float& arg2) const;
    virtual float getOuterRot() const;
    virtual float getPartsScale() const;
    virtual std::uint32_t getPlayingTimelineFlagsAt(std::uint32_t arg0) const;
    virtual std::optional<std::string> getPlayingTimelineLabelAt(std::uint32_t arg0) const;
    virtual bool getQueuing() const;
    virtual float getRot() const;
    virtual float getScale() const;
    virtual bool getSmoothing() const;
    virtual float getState(const char* arg0);
    virtual bool getStereovisionEnabled() const;
    virtual float getStereovisionParallaxRatio() const;
    virtual std::uint32_t getStereovisionRenderScreen() const;
    virtual float getStereovisionVolume() const;
    virtual std::uint32_t getSuitableClearColor() const;
    virtual float getTimelineBlendRatio(const char* arg0) const;
    virtual float getTimelineTotalFrameCount(const char* arg0) const;
    virtual float getVariable(const char* arg0) const;
    virtual float getVariableDiff(const char* arg0, const char* arg1) const;
    virtual std::optional<std::string> getVariableFrameLabelAt(std::uint32_t arg0, std::uint32_t arg1) const;
    virtual float getVariableFrameValueAt(std::uint32_t arg0, std::uint32_t arg1) const;
    virtual std::optional<std::string> getVariableLabelAt(std::uint32_t arg0) const;
    virtual void hide();
    virtual void initCore();
    virtual bool isAnimating() const;
    virtual bool isAsOriginalScale() const;
    virtual bool isCharaProfileAvailable() const;
    virtual bool isHidden() const;
    virtual bool isLoopTimeline(const char* arg0) const;
    virtual bool isModified() const;
    virtual bool isRecordingAPILog() const;
    virtual bool isReplayingAPILog() const;
    virtual bool isTimelinePlaying(const char* arg0) const;
    virtual void pass();
    virtual void playTimeline(const char* arg0, std::uint32_t arg1);
    virtual void progress(float arg0);
    virtual std::uint32_t refCount() const;
    virtual std::uint32_t release();
    virtual void render();
    virtual void setAPILog(const char* arg0);
    virtual void setAsOriginalScale(bool arg0);
    virtual void setBlinkEnabled(bool arg0);
    virtual void setBustScale(float arg0);
    virtual void setColor(std::uint32_t arg0, float arg1, float arg2);
    virtual void setCoord(float arg0, float arg1, float arg2, float arg3);
    virtual void setGrayscale(float arg0, float arg1, float arg2);
    virtual void setHairScale(float arg0);
    virtual void setMeshDivisionRatio(float arg0);
    virtual void setOuterForce(const char* arg0, float arg1, float arg2, float arg3, float arg4);
    virtual void setOuterRot(float arg0, float arg1, float arg2);
    virtual void setPartsScale(float arg0);
    virtual void setQueuing(bool arg0);
    virtual void setRot(float arg0, float arg1, float arg2);
    virtual void setScale(float arg0, float arg1, float arg2);
    virtual void setSmoothing(bool arg0);
    virtual void setStereovisionEnabled(bool arg0);
    virtual void setStereovisionParallaxRatio(float arg0);
    virtual void setStereovisionRenderScreen(std::uint32_t arg0);
    virtual void setStereovisionVolume(float arg0);
    virtual void setTimelineBlendRatio(const char* arg0, float arg1, float arg2, float arg3, bool arg4);
    virtual void setVariable(const char* arg0, float arg1, float arg2, float arg3);
    virtual void setVariableDiff(const char* arg0, const char* arg1, float arg2, float arg3, float arg4);
    virtual void show();
    virtual void skip();
    virtual void startRecordAPILog();
    virtual void startReplayAPILog();
    virtual void startWind(float arg0, float arg1, float arg2, float arg3, float arg4);
    virtual void step();
    virtual void stopRecordAPILog();
    virtual void stopReplayAPILog();
    virtual void stopTimeline(const char* arg0);
    virtual void stopWind();
protected:
    // Invalidate all handles and take the owner's Player so the caller can
    // keep it alive until its final Release returns.
    std::shared_ptr<EmotePlayer> retire_owned_player() noexcept;
private:
    friend class EmotePlayerHandle;
    std::shared_ptr<detail::EmotePlayerLifetime> lifetime_;
};
} // namespace serica
