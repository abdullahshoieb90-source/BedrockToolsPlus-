#pragma once

#include <modules/Module.hpp>

#include <chrono>
#include <string>
#include <string_view>

// Emote module — plays a Bedrock emote on the local player.
//
// Calls RemotePlayer::playEmote(std::string const&, bool) via byte-pattern
// signature. The function both plays the emote animation locally AND sends an
// EmotePacket to the server for unlocked/owned emotes (confirmed by Horion).
//
// Settings exposed through the launcher menu:
//   - emote:         name or UUID of the emote to play (string, no commas)
//   - randomEmote:   pick a random emote each time instead of the named one
//   - repeat:        replay the emote on an interval
//   - interval:      seconds between repeats (1–60, default 5)
//   - playChatMessage: pass true for the playChatMessage argument
class EmoteModule final : public Module {
public:
    EmoteModule();
    ~EmoteModule() override = default;

    void onInit() override;
    void onEnable() override;
    void onDisable() override;
    void onFrame() override;
    bool onMenuConfigChanged(std::string_view key, std::string_view value) override;

    void loadConfig(const nlohmann::json& j) override;
    void saveConfig(nlohmann::json& j) override;

private:
    // Attempt to play the configured emote. Returns true if the call was made.
    bool tryPlayEmote();

    // Resolve the currently configured emote to a UUID string.
    std::string resolveCurrentEmote() const;

    // Function pointer type for RemotePlayer::playEmote(std::string const&, bool).
    using PlayEmoteFn = void (*)(void* thisPtr, const std::string& pieceId, bool playChatMessage);

    // Resolved function address, cached after onInit.
    PlayEmoteFn m_playEmote = nullptr;

    // Configuration
    std::string m_emoteName = "Breakdance";
    bool m_randomEmote = false;
    bool m_repeat = false;
    bool m_playChatMessage = false;
    int m_intervalSeconds = 5;

    // State
    bool m_pendingPlay = false;          // Set on enable, consumed on first successful play
    std::chrono::steady_clock::time_point m_lastPlayTime{};
    std::size_t m_randomSeed = 0;        // Simple counter for random emote selection
    int m_retryCount = 0;                // Track retries while waiting for in-world state
};
