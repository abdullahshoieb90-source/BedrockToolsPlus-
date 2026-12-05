#pragma once

#include "../Module.hpp"
#include "clicklimiter_logic.hpp"

#include <bedrocktools/events/InteractionRequestEvent.hpp>

#include <atomic>
#include <cstdint>

// Click Limiter
//
// Caps how many clicks per second reach the game, with an independent budget
// for each thing a click can do: attacking, using/placing, and breaking.
//
// It works one layer below the input, at the game's own interaction entry
// points, which is what makes it work on a touchscreen at all. On Android a
// tap never becomes a mouse event the mod could throttle - it becomes a call
// into GameMode::attack / useItemOn / startDestroyBlock. Vetoing there is both
// input-source independent and authoritative: a dropped click produces no
// damage, no packet, no placed block and no mining progress, exactly as if the
// player had not tapped. The raw mouse callback is deliberately NOT throttled
// as well; doing so would charge one physical click twice.
//
// Attacks are vetoed through the existing cancellable AttackEvent. Everything
// else goes through InteractionRequestEvent, published on the same detours but
// before the original runs, so the observation-only GameModeActionEvent and
// every module that subscribes to it keep their existing behaviour untouched.
//
// Threading: settings arrive from the menu thread and are handed to the game
// thread as one packed word (see clicklimiter_logic.hpp), so the click path
// takes no lock. mLimiter and mRandom are touched only on the game thread,
// which is where every interaction detour runs - the same single-owner
// arrangement Hit Sound relies on.
class ClickLimiterModule final : public Module {
public:
    ClickLimiterModule();
    ~ClickLimiterModule() override;

    void onInit() override;
    void onEnable() override;
    void onDisable() override;

    void loadConfig(const nlohmann::json& j) override;
    void saveConfig(nlohmann::json& j) override;

    // The settings the game thread is currently applying.
    clicklimiter::Settings settings() const noexcept;

    // True once the hold-to-mine repeat hooks are actually installed. They are
    // resolved through an RTTI vtable slot that has to be read off the running
    // build first, so until then Break Limit still covers every explicit tap
    // and only the held-down auto-repeat is left at the game's own rate.
    bool holdBreakHooked() const noexcept { return mHoldBreakHooked; }

    // Game-thread entry points. Each returns false when the click must be
    // dropped, and the caller is responsible for not running it.
    bool allowAttack();
    bool allowInteraction(bedrocktools::events::InteractionRequest kind);

    static ClickLimiterModule* instance();

private:
    bool admit(clicklimiter::Action action);
    void applySettings(const clicklimiter::Settings& settings);
    void installHoldBreakHooks();

    // One packed word: a lock-free, tear-free hand-off from the menu thread.
    std::atomic<std::uint32_t> mPackedSettings;

    clicklimiter::Limiter mLimiter;   // game thread only
    clicklimiter::Xorshift32 mRandom; // game thread only

    // The hook handles themselves live with the detours in the .cpp; all the
    // header needs to report is whether arming them succeeded.
    bool mHoldBreakHooked = false;
};

extern ClickLimiterModule* g_clickLimiter;
