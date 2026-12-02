#include <bedrocktools/sdk/GameBuild.hpp>

#include "core/GameHooks.hpp"

#include <mutex>
#include <string>

namespace bedrocktools::sdk {
namespace {

std::mutex g_buildMutex;
std::string g_cachedVersion;
GameBuild g_cachedBuild;
bool g_haveCache = false;

} // namespace

GameBuild currentGameBuild() {
    // The game reports its version through a hook that may not have run yet
    // (the string is first asked for on the main menu), and the mod may be
    // reloaded into a different game build without the process restarting.
    // Keying the cache on the string itself keeps both cases correct while
    // still parsing only when it changes.
    const std::string version = bedrocktools::core::gamehooks::gameVersion();

    const std::lock_guard lock(g_buildMutex);
    if (g_haveCache && version == g_cachedVersion) return g_cachedBuild;
    g_cachedVersion = version;
    g_cachedBuild = parseGameBuild(version);
    g_haveCache = true;
    return g_cachedBuild;
}

bool containerAbiTrusted() { return containerAbiTrustedFor(currentGameBuild()); }

} // namespace bedrocktools::sdk
