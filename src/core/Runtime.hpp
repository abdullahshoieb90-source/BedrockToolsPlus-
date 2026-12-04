#pragma once

#include <pl/Mod.hpp>
#include <filesystem>

namespace bedrocktools::core {

class Runtime {
public:
    static Runtime& get();
    bool load(pl::mod::ModContext& context);
    bool enable(pl::mod::ModContext& context);
    bool disable(pl::mod::ModContext& context);
    bool unload(pl::mod::ModContext& context);
    void minecraftLoaded();
    const std::filesystem::path& resourceDirectory() const noexcept;

private:
    bool resolveSignatures();
    bool install();
    bool launcherContext() const;
    void wireEvents();
    // Registers the modules in the launcher's Mod Menu. Kept separate from
    // install() so the menu still appears when a hook cannot be placed on the
    // running build: the modules then do nothing on the tick, but they can be
    // seen, configured and reported instead of silently missing.
    bool registerMenu();
    // Logs which step of install() is waiting, at most once per distinct stage,
    // so a missing menu leaves a trail in the preloader log.
    void logStage(int stage, const char* message);
    std::filesystem::path mResourceDirectory;
};

}
