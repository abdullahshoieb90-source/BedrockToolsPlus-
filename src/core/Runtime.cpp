#include "Runtime.hpp"
#include "GameHooks.hpp"
#include "config/ConfigManager.hpp"
#include "launcher/ExternalButtonRefresh.hpp"
#include "launcher/ModuleMenu.hpp"
#include "modules/ModuleRegistry.hpp"
#include "core/memory/Hooks.hpp"
#include <bedrocktools/events/EventBus.hpp>
#include <bedrocktools/memory/Signatures.hpp>
#include <pl/Input.hpp>
#include <pl/Logger.hpp>
#include <bedrocktools/Version.hpp>
#include <atomic>
#include <cstring>
#include <dlfcn.h>
#include <fcntl.h>
#include <mutex>
#include <unistd.h>

namespace bedrocktools::core {
namespace {
std::atomic_bool enabled = false;
std::atomic_bool resolved = false;
std::atomic_bool installed = false;
std::mutex resolveMutex;
std::mutex installMutex;
thread_local bool resolvingFromDlopen = false;
void* (*dlopenOriginal)(const char*, int) = nullptr;
bedrocktools::hooks::Handle dlopenHook = nullptr;
bool eventsWired = false;
std::atomic_bool menuRegistered = false;
int containerDepth = 0;
int chatDepth = 0;
// Stage the last log line described, so a retried install() does not repeat it.
std::atomic_int loggedStage{-1};

class ResolveGuard {
public:
    ResolveGuard() : mPrevious(resolvingFromDlopen) { resolvingFromDlopen = true; }
    ~ResolveGuard() { resolvingFromDlopen = mPrevious; }
private:
    bool mPrevious;
};

void* dlopenDetour(const char* filename, int flags) {
    void* handle = dlopenOriginal ? dlopenOriginal(filename, flags) : nullptr;
    if (handle && filename && std::strstr(filename, "libminecraftpe.so") && !resolvingFromDlopen) {
        Runtime::get().minecraftLoaded();
    }
    return handle;
}
}

Runtime& Runtime::get() {
    static Runtime runtime;
    return runtime;
}

const std::filesystem::path& Runtime::resourceDirectory() const noexcept {
    return mResourceDirectory;
}

bool Runtime::launcherContext() const {
    int fd = open("/proc/self/cmdline", O_RDONLY);
    if (fd < 0) return false;
    char command[256]{};
    const auto size = read(fd, command, sizeof(command) - 1);
    close(fd);
    if (size <= 0) return false;
    return std::strcmp(command, "org.levimc.launcher") == 0
        || std::strcmp(command, "org.levimc.launcher:minecraft") == 0
        || std::strcmp(command, "com.mojang.minecraftpe") == 0;
}

bool Runtime::resolveSignatures() {
    std::lock_guard lock(resolveMutex);
    if (resolved.load(std::memory_order_acquire)) return true;
    ResolveGuard guard;
    const bool ok = bedrocktools::memory::resolveAll("libminecraftpe.so");
    resolved.store(ok, std::memory_order_release);
    return ok;
}

void Runtime::wireEvents() {
    if (eventsWired) return;
    eventsWired = true;
    using namespace bedrocktools::events;
    bus().subscribe<FrameEvent>([](auto&) { ModuleRegistry::get().onFrame(); });
    bus().subscribe<MouseInputEvent>([](auto& event) {
        if (ModuleRegistry::get().onMouseEvent(event.button, event.down)) event.cancel();
    });
    bus().subscribe<ScreenStateEvent>([](auto& event) {
        int& depth = event.screen == ScreenKind::Container ? containerDepth : chatDepth;
        if (event.phase == ScreenPhase::Opened) ++depth;
        else if (depth > 0) --depth;
        ModuleRegistry::get().setKeybindBlocked(containerDepth > 0 || chatDepth > 0);
    });
    pl::input::registerMouseCallback([](const pl::input::MouseEvent& input) {
        MouseInputEvent event{input.button, input.isDown};
        bus().publish(event);
        return event.cancelled();
    });
    pl::input::registerKeyCallback([](const pl::input::KeyEvent& input) {
        return ModuleRegistry::get().onKeyEvent(input.keyCode, input.isKeyDown);
    });
    pl::input::registerTouchCallback([](const pl::input::TouchEvent& input) {
        // Android MotionEvent actions: 0 = DOWN, 1 = UP, 3 = CANCEL.
        // Move/pointer-shift events are ignored; modules only track press state.
        if (input.action != 0 && input.action != 1 && input.action != 3) return false;
        const bool isDown = input.action == 0;
        return ModuleRegistry::get().onTouchEvent(input.x, input.y, isDown);
    });
}

void Runtime::logStage(int stage, const char* message) {
    if (loggedStage.exchange(stage, std::memory_order_relaxed) == stage) return;
    // The preloader's shared logger lives at global scope in pl/Logger.hpp.
    static auto& logger = preloaderLogger;
    logger.info("[{}] {}", std::string(bedrocktools::Name), message);
}

// The Mod Menu entry is what a player notices first, so it must not depend on
// hook placement: on a build where a signature no longer matches,
// gamehooks::install() fails, and a menu registered after that would never
// appear at all. Registering it first means the module is at least visible and
// can report itself, instead of silently missing from the list.
bool Runtime::registerMenu() {
    if (menuRegistered.load(std::memory_order_acquire)) return true;
    registerAllModules();
    wireEvents();
    ModuleRegistry::get().initialize();
    bedrocktools::config::ConfigManager::get().load();
    registerModulesWithLauncher();
    menuRegistered.store(true, std::memory_order_release);
    logStage(1, "Mod Menu entries registered");
    return true;
}

bool Runtime::install() {
    std::lock_guard lock(installMutex);
    if (installed.load(std::memory_order_acquire)) return true;

    registerMenu();

    if (!resolved.load(std::memory_order_acquire) && !resolveSignatures()) {
        logStage(2, "signatures not found in libminecraftpe.so; nothing is hooked");
        return false;
    }
    if (!gamehooks::install()) {
        logStage(3, "game hooks could not be installed on this build; the menu is "
                    "registered but modules will not run");
        return false;
    }
    installed.store(true, std::memory_order_release);
    logStage(4, "installed");
    return true;
}

void Runtime::minecraftLoaded() {
    if (!resolveSignatures()) {
        logStage(2, "signatures not found in libminecraftpe.so; nothing is hooked");
        return;
    }
    if (enabled.load(std::memory_order_acquire)) install();
}

bool Runtime::load(pl::mod::ModContext& context) {
    bedrocktools::launcher::setJavaVm(context.javaVm());
    mResourceDirectory = context.resourceDir();
    bedrocktools::config::ConfigManager::get().setConfigPath((context.configDir() / "config.json").string());
    // The Mod Menu does not depend on the game being present, so it is
    // registered before anything that can decline: a process-name mismatch or a
    // missing signature used to skip this whole function and the module simply
    // was not in the list, with nothing in the log to say why.
    registerMenu();
    if (!launcherContext()) {
        logStage(5, "loaded outside a launcher/game process; the menu is "
                    "registered but nothing is hooked");
        return true;
    }
    void* minecraft = dlopen("libminecraftpe.so", RTLD_NOW | RTLD_NOLOAD);
    if (minecraft) {
        resolveSignatures();
        dlclose(minecraft);
        return true;
    }
    bedrocktools::hooks::LibraryHandle libdl = bedrocktools::hooks::openLibrary("libdl.so");
    if (!libdl) return true;
    void* symbol = reinterpret_cast<void*>(bedrocktools::hooks::symbol(libdl, "dlopen"));
    if (symbol) dlopenHook = bedrocktools::hooks::install(symbol, reinterpret_cast<void*>(dlopenDetour), reinterpret_cast<void**>(&dlopenOriginal));
    bedrocktools::hooks::closeLibrary(libdl);
    return true;
}

bool Runtime::enable(pl::mod::ModContext&) {
    enabled.store(true, std::memory_order_release);
    registerMenu();
    if (!launcherContext()) {
        logStage(5, "loaded outside a launcher/game process; the menu is "
                    "registered but nothing is hooked");
        return true;
    }
    if (!resolved.load(std::memory_order_acquire)) {
        void* minecraft = dlopen("libminecraftpe.so", RTLD_NOW | RTLD_NOLOAD);
        if (!minecraft) return true;
        resolveSignatures();
        dlclose(minecraft);
    }
    install();
    return true;
}

bool Runtime::disable(pl::mod::ModContext&) {
    enabled.store(false, std::memory_order_release);
    bedrocktools::config::ConfigManager::get().flush();
    return true;
}

bool Runtime::unload(pl::mod::ModContext&) {
    enabled.store(false, std::memory_order_release);
    bedrocktools::config::ConfigManager::get().flush();
    return true;
}

}
