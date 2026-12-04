#pragma once

#include "../Module.hpp"
#include "holdattack_logic.hpp"
#include <bedrocktools/events/GameModeActionEvent.hpp>

#include <pl/ModMenu.hpp>

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string_view>

// The module id has to match what the launcher knows the module by, so a
// standalone HoldAttack.levipack registers under its own name instead of the
// BedrockToolsPlus one.
#if defined(BEDROCKTOOLS_HOLDATTACK_ONLY)
#define BEDROCKTOOLS_HOLDATTACK_MODULE_ID "holdattack.Hold Attack"
#else
#define BEDROCKTOOLS_HOLDATTACK_MODULE_ID "bedrocktoolsplus.Hold Attack"
#endif

// Hold Attack: an on-screen button that keeps the player swinging while it is
// held down.
//
// The vanilla attack button fires one attack per tap. This module adds a
// second Minecraft-style keycap: pressing it swings on the next game tick and
// then again on a fixed cadence for as long as the finger stays on the button,
// so a long fight no longer needs a stream of taps. Releasing it stops the
// swings at once, and so does opening a container or the chat.
//
// The swing goes through the game's own attack routine for the actor the
// game's hit result currently points at, so reach, line of sight and the attack
// cooldown stay the game's business. The module never invents a target and
// never sends its own packets: with nothing under the crosshair it holds but
// does not attack, and it starts attacking as soon as a target is there.
//
// The launcher's Hold button behaviour is used on purpose: it delivers Down on
// touch-down and Up on release (plus StateChanged(0) when the overlay cancels a
// press), which is exactly the press/release pair this module needs. A press
// whose release never arrives is dropped after a safety window instead of
// swinging forever. A press is also the request to use the module, so it
// switches a module that is still off (or suspended by its keybind) back on.
class HoldAttackModule final : public Module {
public:
    // Returns true when a swing was submitted. The default implementation
    // calls the game; a host test substitutes its own so the cadence can be
    // checked without a game.
    using SwingFn = std::function<bool(void* localPlayer)>;

    // `swing` must outlive the module; a null one means "use the game path".
    explicit HoldAttackModule(SwingFn swing = nullptr);
    ~HoldAttackModule() override;

    // Milliseconds between swings while the button is held. Exposed as an
    // integer slider so the mod menu can render it.
    int intervalMs = holdattack::defaultIntervalMs;

    // Size of the keycap as a multiple of the launcher's 52 dp base size.
    float buttonScale = 1.1f;

    bool showScreenButton = true;

    void onInit() override;
    void onEnable() override;
    void onDisable() override;
    bool onMenuConfigChanged(std::string_view key, std::string_view value) override;
    void onMenuRegistered() override;

    void loadConfig(const nlohmann::json& j) override;
    void saveConfig(nlohmann::json& j) override;

    // Launcher button callbacks. Public so a host test can replay a tap.
    void onButtonEvent(pl::modmenu::ButtonEvent event, float value);
    void syncScreenButton();

    // Press / tap entry points. `now` is injectable so a host test can drive
    // the cadence without sleeping; the button callback uses the real clock.
    void pressAt(holdattack::TimePoint now);
    void tap();

    // One game tick for the local player. Called from the LocalPlayerTick
    // subscription, and directly by host tests.
    void onPlayerTick(void* localPlayer, holdattack::TimePoint now);

    // Drops any hold, e.g. when a container or the chat opens.
    void releaseHold(const char* reason);

    bool holding() const noexcept;
    std::uint64_t swingAttempts() const noexcept;
    std::uint64_t swingFailures() const noexcept;
    bool screenButtonRegistered() const noexcept;

    // Records the GameMode object the game passes to its own attack hook. The
    // module subscribes to this event, so it never has to guess the pointer.
    void onGameModeAction(const bedrocktools::events::GameModeActionEvent& event);

    // The GameMode the game itself handed to its attack hook, or null before
    // the player has swung once in this session.
    void* observedGameMode() const noexcept {
        return mObservedGameMode.load(std::memory_order_acquire);
    }

    // Brackets this module's own attack() call so the resulting Attack event is
    // not recorded as a fresh observation of the game mode.
    void beginAttackCall() noexcept { mCallingAttack = true; }
    void endAttackCall() noexcept { mCallingAttack = false; }

private:
    void tick(holdattack::TimePoint now, void* localPlayer);
    // Pressing the keycap is itself the request to use the module, so a press
    // while the module is off switches it on instead of doing nothing.
    void arm();

    mutable std::mutex mMutex;
    holdattack::HoldState mHold{};
    bool mTapPending = false;  // a Click that still owes its single swing
    void* mLastPlayer = nullptr;
    // Player ticks seen since load. A press that arrives with this at zero means
    // the tick hook never ran, which is why nothing swings.
    std::atomic<std::uint64_t> mTicks{0};
    std::uint64_t mSwingAttempts = 0;
    std::uint64_t mSwingFailures = 0;

    SwingFn mSwing;
    // The GameMode object the game itself handed to its attack hook. Calling
    // the attack routine through it is the only path that is known to work on
    // this build; looking the pointer up from the player by offset found a
    // stale object and crashed the process when a mob was under the crosshair.
    std::atomic<void*> mObservedGameMode{nullptr};
    // Set while this module calls attack() itself, so the game's own Attack
    // event (published from the hook) is not mistaken for a fresh observation.
    bool mCallingAttack = false;
    bool m_buttonRegistered = false;
    bool m_appliedButtonVisible = false;
    bool m_appliedOnce = false;
    float m_appliedButtonScale = 0.0f;

    holdattack::TickConfig tickConfig() const;
};

// Swings once at whatever the game's hit result points at, through the game's
// own attack routine. Returns false when the local player, its game mode or
// the attack slot cannot be validated (an unverified build), and true - with
// nothing swung - when no actor is under the crosshair.
bool swingLocalPlayer(void* localPlayer);
