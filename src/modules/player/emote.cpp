#include "emote.hpp"
#include "emote_list.hpp"

#include "core/GameHooks.hpp"

#include <bedrocktools/memory/Signatures.hpp>
#include <bedrocktools/sdk/Offsets.hpp>
#include <bedrocktools/sdk/SafeMemory.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>

#if defined(__ANDROID__)
#include <android/log.h>
#define EMOTE_LOG(...) __android_log_print(ANDROID_LOG_INFO, "Emote", __VA_ARGS__)
#else
#define EMOTE_LOG(...) ((void)0)
#endif

namespace {

namespace off = bedrocktools::sdk::offsets;
namespace mem = bedrocktools::sdk::safemem;

// Maximum number of retries while waiting for the player to be in-world.
constexpr int kMaxRetries = 20;  // ~20 seconds at 1 retry per second

// ClientInstance::getLocalPlayer through the vtable. Copied from the
// ChestStealer module — the launcher modules run inside the mod library
// itself, where the BedrockToolsPlus API lookup (sdk::ClientInstance::current)
// resolves nothing, so the same direct vtable call is used here.
void* localPlayer() {
    void* client = bedrocktools::core::gamehooks::clientInstance();
    if (!client) return nullptr;
    void** vtable = nullptr;
    if (!mem::read(client, 0, vtable)) return nullptr;
    void* getLocalPlayer = nullptr;
    if (!mem::read(vtable, off::VTable::ClientInstanceGetLocalPlayer * sizeof(void*),
                   getLocalPlayer)) {
        return nullptr;
    }
    // Never jump through a vtable slot that is not executable game code.
    if (!mem::isGameCode(getLocalPlayer)) return nullptr;
    return reinterpret_cast<void* (*)(void*)>(getLocalPlayer)(client);
}

} // anonymous namespace

EmoteModule::EmoteModule()
    : Module("Emote",
             "Plays a Bedrock emote (dance) on the local player. Select an emote by name "
             "or UUID, with options for random selection and looping.") {
    // Non-HUD module: hidden from the HUD editor overlay.
    hideInHudEditor = true;
}

void EmoteModule::onInit() {
    // Resolve the playEmote signature once at startup. The address is cached
    // by the memory module, so the lookup is a table read.
    const auto address = bedrocktools::memory::resolve(
        bedrocktools::memory::SignatureId::RemotePlayerPlayEmote);
    if (address == 0) {
        EMOTE_LOG("onInit: signature RemotePlayerPlayEmote not resolved");
        return;
    }
    if (!mem::isGameCode(reinterpret_cast<const void*>(address))) {
        EMOTE_LOG("onInit: playEmote address %p is not game code",
                  reinterpret_cast<const void*>(address));
        return;
    }
    m_playEmote = reinterpret_cast<PlayEmoteFn>(address);
    EMOTE_LOG("onInit: playEmote resolved at %p", reinterpret_cast<const void*>(address));
}

void EmoteModule::onEnable() {
    if (!m_playEmote) {
        EMOTE_LOG("onEnable: playEmote not available, disabling");
        // The signature didn't resolve; the module can't function.
        // Leave masterEnabled alone but do nothing until onInit succeeds.
        return;
    }
    m_pendingPlay = true;
    m_retryCount = 0;
    m_lastPlayTime = {};
    m_randomSeed = std::chrono::steady_clock::now().time_since_epoch().count();
    EMOTE_LOG("onEnable: pending play, emote='%s' random=%d repeat=%d interval=%d",
              m_emoteName.c_str(), m_randomEmote, m_repeat, m_intervalSeconds);
}

void EmoteModule::onDisable() {
    m_pendingPlay = false;
    m_retryCount = 0;
    EMOTE_LOG("onDisable");
}

void EmoteModule::onFrame() {
    if (!enabled || !m_playEmote) return;

    const auto now = std::chrono::steady_clock::now();

    // Pending play: the module was just enabled. Try once per second until
    // the player is in-world (localPlayer() returns non-null), up to kMaxRetries.
    if (m_pendingPlay) {
        if (m_retryCount > 0) {
            // Rate-limit retries to ~1 per second.
            if (now - m_lastPlayTime < std::chrono::seconds(1)) return;
        }

        if (tryPlayEmote()) {
            m_pendingPlay = false;
            m_retryCount = 0;
            m_lastPlayTime = now;
            EMOTE_LOG("onFrame: emote played successfully");
            return;
        }

        ++m_retryCount;
        m_lastPlayTime = now;
        if (m_retryCount >= kMaxRetries) {
            EMOTE_LOG("onFrame: gave up after %d retries (player not in-world?)", m_retryCount);
            m_pendingPlay = false;
            m_retryCount = 0;
        }
        return;
    }

    // Repeat mode: replay the emote on an interval.
    if (m_repeat) {
        const auto interval = std::chrono::seconds(std::clamp(m_intervalSeconds, 1, 60));
        if (now - m_lastPlayTime >= interval) {
            if (tryPlayEmote()) {
                m_lastPlayTime = now;
            }
        }
    }
}

bool EmoteModule::tryPlayEmote() {
    void* player = localPlayer();
    if (!player) return false;

    const std::string uuid = resolveCurrentEmote();
    if (uuid.empty()) return false;

    m_playEmote(player, uuid, m_playChatMessage);
    ++m_randomSeed;
    return true;
}

std::string EmoteModule::resolveCurrentEmote() const {
    std::string_view choice;

    if (m_randomEmote) {
        // Pick a random emote from the table.
        const std::size_t seed = m_randomSeed;
        choice = bedrocktoolsplus::emotes::randomEmoteName(seed);
    } else {
        choice = m_emoteName;
    }

    // Resolve the choice to a UUID (handles name lookup, dashed UUID, 32-hex).
    const std::string_view uuid = bedrocktoolsplus::emotes::resolveEmoteUuid(choice);
    if (uuid.empty()) {
        // Unknown emote name or invalid UUID — fall back to Breakdance.
        EMOTE_LOG("resolveCurrentEmote: unknown '%s', falling back to Breakdance",
                  std::string(choice).c_str());
        return "1dbaa006-0ec6-42c3-9440-a3bfa0c6fdbe";
    }
    return std::string(uuid);
}

bool EmoteModule::onMenuConfigChanged(std::string_view key, std::string_view value) {
    if (key == "emote") {
        // The menu text field delivers the raw value. Commas would make it a
        // Radio entry instead, so this path only sees plain names/UUIDs.
        m_emoteName = std::string(value);
        return true;
    }
    if (key == "randomEmote") {
        m_randomEmote = (value == "true" || value == "1" || value == "on");
        return true;
    }
    if (key == "repeat") {
        m_repeat = (value == "true" || value == "1" || value == "on");
        return true;
    }
    if (key == "playChatMessage") {
        m_playChatMessage = (value == "true" || value == "1" || value == "on");
        return true;
    }
    if (key == "interval") {
        try {
            m_intervalSeconds = std::clamp(std::stoi(std::string(value)), 1, 60);
        } catch (...) {
            m_intervalSeconds = 5;
        }
        return true;
    }
    return false;
}

void EmoteModule::loadConfig(const nlohmann::json& j) {
    Module::loadConfig(j);
    if (j.contains("emote") && j["emote"].is_string()) {
        m_emoteName = j["emote"].get<std::string>();
    }
    if (j.contains("randomEmote") && j["randomEmote"].is_boolean()) {
        m_randomEmote = j["randomEmote"].get<bool>();
    }
    if (j.contains("repeat") && j["repeat"].is_boolean()) {
        m_repeat = j["repeat"].get<bool>();
    }
    if (j.contains("playChatMessage") && j["playChatMessage"].is_boolean()) {
        m_playChatMessage = j["playChatMessage"].get<bool>();
    }
    if (j.contains("interval") && j["interval"].is_number_integer()) {
        m_intervalSeconds = std::clamp(j["interval"].get<int>(), 1, 60);
    }
}

void EmoteModule::saveConfig(nlohmann::json& j) {
    Module::saveConfig(j);
    j["emote"] = m_emoteName;
    j["randomEmote"] = m_randomEmote;
    j["repeat"] = m_repeat;
    j["playChatMessage"] = m_playChatMessage;
    j["interval"] = m_intervalSeconds;
}
