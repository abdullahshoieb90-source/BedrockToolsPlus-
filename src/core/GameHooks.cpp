#include "GameHooks.hpp"
#include <bedrocktools/Version.hpp>

#include "core/memory/Hooks.hpp"
#include <bedrocktools/events/EventBus.hpp>
#include <bedrocktools/memory/Signatures.hpp>
#if !defined(BEDROCKTOOLS_TRAJECTORY_ONLY) && !defined(BEDROCKTOOLS_ITEMHIGHLIGHTER_ONLY) && !defined(BEDROCKTOOLS_AUTOBOW_ONLY) && !defined(BEDROCKTOOLS_IMMERSIVEPORTALS_ONLY) && !defined(BEDROCKTOOLS_AUTOARMOR_ONLY) && !defined(BEDROCKTOOLS_CHESTSTEALER_ONLY)
#include <EGL/egl.h>
#endif
#if !defined(BEDROCKTOOLS_TRAJECTORY_ONLY) && !defined(BEDROCKTOOLS_ITEMHIGHLIGHTER_ONLY) && !defined(BEDROCKTOOLS_AUTOBOW_ONLY) && !defined(BEDROCKTOOLS_BETTERF3_ONLY) && !defined(BEDROCKTOOLS_IMMERSIVEPORTALS_ONLY) && !defined(BEDROCKTOOLS_AUTOARMOR_ONLY)
#include <bedrocktools/sdk/offsets/UI.hpp>
#endif
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>

namespace bedrocktools::core::gamehooks {
namespace {
using namespace bedrocktools::events;
using bedrocktools::memory::SignatureId;

using NormalTickFn = void(*)(void*);
using ScreenFn = void*(*)(void*, void*, void*, void*, void*, void*, void*, void*);

NormalTickFn tickOriginal = nullptr;
ScreenFn containerOpenOriginal = nullptr;
ScreenFn containerCloseOriginal = nullptr;
ScreenFn chatOpenOriginal = nullptr;
ScreenFn chatCloseOriginal = nullptr;
std::atomic<void*> currentClientInstance = nullptr;
std::array<bedrocktools::hooks::Handle, 26> handles{};
std::size_t handleCount = 0;
std::mutex installMutex;
bool installed = false;

template <class Function>
bool hookSignature(SignatureId id, void* detour, Function** original) {
    const auto address = bedrocktools::memory::resolve(id);
    if (!address) return false;
    bedrocktools::hooks::Handle handle = bedrocktools::hooks::install(reinterpret_cast<void*>(address), detour, reinterpret_cast<void**>(original));
    if (!handle) return false;
    if (handleCount < handles.size()) handles[handleCount++] = handle;
    return true;
}

#if !defined(BEDROCKTOOLS_TRAJECTORY_ONLY) && !defined(BEDROCKTOOLS_IMMERSIVEPORTALS_ONLY) && !defined(BEDROCKTOOLS_AUTOARMOR_ONLY)
using ClientInstanceUpdateFn = void*(*)(void*, bool);
using ContainerSlotSelectedFn = std::uint32_t(*)(void*, const std::string&, int);
ClientInstanceUpdateFn clientUpdateOriginal = nullptr;
ContainerSlotSelectedFn containerSlotSelectedOriginal = nullptr;
#endif

#if !defined(BEDROCKTOOLS_TRAJECTORY_ONLY) && !defined(BEDROCKTOOLS_ITEMHIGHLIGHTER_ONLY) && !defined(BEDROCKTOOLS_AUTOBOW_ONLY) && !defined(BEDROCKTOOLS_IMMERSIVEPORTALS_ONLY) && !defined(BEDROCKTOOLS_AUTOARMOR_ONLY)
using VersionStringFn = std::string(*)(void*);
VersionStringFn versionOriginal = nullptr;
std::mutex gameVersionMutex;
std::string cachedGameVersion;

std::string versionDetour(void* self) {
    std::string version = versionOriginal ? versionOriginal(self) : std::string{};
    if (!version.empty()) {
        std::lock_guard lock(gameVersionMutex);
        if (cachedGameVersion.empty()) cachedGameVersion = version;
    }
#if defined(BEDROCKTOOLS_BETTERF3_ONLY) || defined(BEDROCKTOOLS_CHESTSTEALER_ONLY)
    // Those packs only read the build number; they do not rebrand the string.
    return version;
#else
    return std::string("\xC2\xA7" "b") + std::string(bedrocktools::Name) + " v" + std::string(bedrocktools::Version) + " " + "\xC2\xA7" "fby " + "\xC2\xA7" "e" + std::string(bedrocktools::Author) + " " + "\xC2\xA7" "f- " + "\xC2\xA7" "r" + version;
#endif
}
#endif

#if !defined(BEDROCKTOOLS_TRAJECTORY_ONLY) && !defined(BEDROCKTOOLS_ITEMHIGHLIGHTER_ONLY) && !defined(BEDROCKTOOLS_AUTOBOW_ONLY) && !defined(BEDROCKTOOLS_BETTERF3_ONLY) && !defined(BEDROCKTOOLS_IMMERSIVEPORTALS_ONLY) && !defined(BEDROCKTOOLS_AUTOARMOR_ONLY)
struct InteractionResultValue {
    std::uint8_t value;
};

using StartDestroyBlockFn = bool(*)(void*, const void*, std::uint8_t, bool*);
using StopDestroyBlockFn = void(*)(void*, const void*);
using StartBuildBlockFn = void(*)(void*, const void*, std::uint8_t, std::uint32_t);
using UseItemFn = bool(*)(void*, void*, std::uint32_t);
using UseItemAsAttackFn = bool(*)(void*, void*, const void*, std::uint32_t);
using UseItemOnFn = InteractionResultValue(*)(void*, void*, const void*, std::uint8_t, const void*, std::uint32_t, const void*, bool);
using InteractFn = bool(*)(void*, void*, const void*, std::uint32_t);
using AttackFn = bool(*)(void*, void*, bool, const void*);

StartDestroyBlockFn gameModeStartDestroyBlockOriginal = nullptr;
StartDestroyBlockFn survivalModeStartDestroyBlockOriginal = nullptr;
StopDestroyBlockFn gameModeStopDestroyBlockOriginal = nullptr;
StartBuildBlockFn gameModeStartBuildBlockOriginal = nullptr;
StartBuildBlockFn survivalModeStartBuildBlockOriginal = nullptr;
UseItemFn gameModeUseItemOriginal = nullptr;
UseItemFn survivalModeUseItemOriginal = nullptr;
UseItemAsAttackFn gameModeUseItemAsAttackOriginal = nullptr;
UseItemAsAttackFn survivalModeUseItemAsAttackOriginal = nullptr;
UseItemOnFn gameModeUseItemOnOriginal = nullptr;
UseItemOnFn survivalModeUseItemOnOriginal = nullptr;
InteractFn gameModeInteractOriginal = nullptr;
InteractFn survivalModeInteractOriginal = nullptr;
AttackFn gameModeAttackOriginal = nullptr;
thread_local std::uint32_t gameModeActionDepth = 0;

class GameModeActionScope {
public:
    GameModeActionScope(GameModeType modeKind, void* gameMode)
        : mModeKind(modeKind), mGameMode(gameMode), mOuter(gameModeActionDepth++ == 0) {}

    ~GameModeActionScope() {
        --gameModeActionDepth;
    }

    void publish(GameModeAction action, bool hasResult = false, bool result = false,
                 const void* blockPosition = nullptr) const {
        if (!mOuter) return;
        GameModeActionEvent event{mModeKind, action, mGameMode, hasResult, result, blockPosition};
        bus().publish(event);
    }

    // Asks subscribers whether this click may run at all, BEFORE the original
    // is called. Returns true when it must be dropped, in which case the
    // caller returns its own "nothing happened" value and never calls through.
    //
    // Like publish(), this only fires for the outermost interaction: a nested
    // call (a build triggered from inside a use-on, say) is one physical
    // click's continuation and must not be charged or vetoed a second time.
    // When the outer call was vetoed the original never runs, so there is no
    // nested call to worry about.
    bool veto(InteractionRequest request, const void* blockPosition = nullptr) const {
        if (!mOuter) return false;
        InteractionRequestEvent event{mModeKind, request, mGameMode, blockPosition};
        bus().publish(event);
        return event.cancelled();
    }

private:
    GameModeType mModeKind;
    void* mGameMode;
    bool mOuter;
};

bool interactionSucceeded(InteractionResultValue result) {
    return (result.value & 1u) != 0;
}

bool interactionSwings(InteractionResultValue result) {
    return (result.value & 2u) != 0;
}

bool itemStackHasItem(const void* itemStack) {
    if (!itemStack) return false;
    const auto* bytes = reinterpret_cast<const std::byte*>(itemStack);
    auto* counter = *reinterpret_cast<void* const*>(bytes + bedrocktools::sdk::offsets::ShulkerPreview::ItemStackBaseItem);
    if (!counter) return false;
    return *reinterpret_cast<void* const*>(counter) != nullptr;
}

AttackKind attackKindFor(void* gameMode) {
    if (!gameMode) return AttackKind::GameMode;
    const auto survivalAttack = bedrocktools::memory::resolve(SignatureId::SurvivalModeAttack);
    if (!survivalAttack) return AttackKind::GameMode;
    auto** vtable = *reinterpret_cast<void***>(gameMode);
    if (!vtable) return AttackKind::GameMode;
    return reinterpret_cast<std::uintptr_t>(vtable[16]) == survivalAttack ? AttackKind::SurvivalMode : AttackKind::GameMode;
}
#endif

void tickDetour(void* actor) {
    auto* player = reinterpret_cast<bedrocktools::sdk::Player*>(actor);
    LocalPlayerPreTickEvent preEvent{player};
    bus().publish(preEvent);
    if (tickOriginal) tickOriginal(actor);
    LocalPlayerTickEvent event{player};
    bus().publish(event);
}

#if !defined(BEDROCKTOOLS_TRAJECTORY_ONLY) && !defined(BEDROCKTOOLS_ITEMHIGHLIGHTER_ONLY) && !defined(BEDROCKTOOLS_AUTOBOW_ONLY) && !defined(BEDROCKTOOLS_BETTERF3_ONLY) && !defined(BEDROCKTOOLS_IMMERSIVEPORTALS_ONLY) && !defined(BEDROCKTOOLS_AUTOARMOR_ONLY)
bool gameModeStartDestroyBlockDetour(void* gameMode, const void* position, std::uint8_t face, bool* destroyed) {
    GameModeActionScope scope{GameModeType::GameMode, gameMode};
    if (scope.veto(InteractionRequest::StartDestroyBlock, position)) {
        // Report "nothing broke" rather than leaving the caller's out-parameter
        // untouched: the game reads it to decide whether to keep mining.
        if (destroyed) *destroyed = false;
        return false;
    }
    const bool result = gameModeStartDestroyBlockOriginal ? gameModeStartDestroyBlockOriginal(gameMode, position, face, destroyed) : false;
    scope.publish(GameModeAction::StartDestroyBlock);
    return result;
}

bool survivalModeStartDestroyBlockDetour(void* gameMode, const void* position, std::uint8_t face, bool* destroyed) {
    GameModeActionScope scope{GameModeType::SurvivalMode, gameMode};
    if (scope.veto(InteractionRequest::StartDestroyBlock, position)) {
        if (destroyed) *destroyed = false;
        return false;
    }
    const bool result = survivalModeStartDestroyBlockOriginal ? survivalModeStartDestroyBlockOriginal(gameMode, position, face, destroyed) : false;
    scope.publish(GameModeAction::StartDestroyBlock);
    return result;
}

void gameModeStopDestroyBlockDetour(void* gameMode, const void* position) {
    const auto modeKind = attackKindFor(gameMode) == AttackKind::SurvivalMode ? GameModeType::SurvivalMode : GameModeType::GameMode;
    if (gameModeStopDestroyBlockOriginal) gameModeStopDestroyBlockOriginal(gameMode, position);
    GameModeActionEvent event{modeKind, GameModeAction::StopDestroyBlock, gameMode};
    bus().publish(event);
}

void gameModeStartBuildBlockDetour(void* gameMode, const void* position, std::uint8_t face, std::uint32_t interactionMode) {
    GameModeActionScope scope{GameModeType::GameMode, gameMode};
    if (scope.veto(InteractionRequest::StartBuildBlock, position)) return;
    if (gameModeStartBuildBlockOriginal) gameModeStartBuildBlockOriginal(gameMode, position, face, interactionMode);
    scope.publish(GameModeAction::StartBuildBlock);
}

void survivalModeStartBuildBlockDetour(void* gameMode, const void* position, std::uint8_t face, std::uint32_t interactionMode) {
    GameModeActionScope scope{GameModeType::SurvivalMode, gameMode};
    if (scope.veto(InteractionRequest::StartBuildBlock, position)) return;
    if (survivalModeStartBuildBlockOriginal) survivalModeStartBuildBlockOriginal(gameMode, position, face, interactionMode);
    scope.publish(GameModeAction::StartBuildBlock);
}

bool gameModeUseItemDetour(void* gameMode, void* item, std::uint32_t interactionMode) {
    GameModeActionScope scope{GameModeType::GameMode, gameMode};
    if (scope.veto(InteractionRequest::UseItem)) return false;
    const bool result = gameModeUseItemOriginal ? gameModeUseItemOriginal(gameMode, item, interactionMode) : false;
    scope.publish(GameModeAction::UseItem, true, result);
    return result;
}

bool survivalModeUseItemDetour(void* gameMode, void* item, std::uint32_t interactionMode) {
    GameModeActionScope scope{GameModeType::SurvivalMode, gameMode};
    if (scope.veto(InteractionRequest::UseItem)) return false;
    const bool result = survivalModeUseItemOriginal ? survivalModeUseItemOriginal(gameMode, item, interactionMode) : false;
    scope.publish(GameModeAction::UseItem, true, result);
    return result;
}

bool gameModeUseItemAsAttackDetour(void* gameMode, void* item, const void* direction, std::uint32_t interactionMode) {
    GameModeActionScope scope{GameModeType::GameMode, gameMode};
    if (scope.veto(InteractionRequest::UseItemAsAttack)) return false;
    const bool result = gameModeUseItemAsAttackOriginal ? gameModeUseItemAsAttackOriginal(gameMode, item, direction, interactionMode) : false;
    if (result) scope.publish(GameModeAction::UseItemAsAttack);
    return result;
}

bool survivalModeUseItemAsAttackDetour(void* gameMode, void* item, const void* direction, std::uint32_t interactionMode) {
    GameModeActionScope scope{GameModeType::SurvivalMode, gameMode};
    if (scope.veto(InteractionRequest::UseItemAsAttack)) return false;
    const bool result = survivalModeUseItemAsAttackOriginal ? survivalModeUseItemAsAttackOriginal(gameMode, item, direction, interactionMode) : false;
    if (result) scope.publish(GameModeAction::UseItemAsAttack);
    return result;
}

InteractionResultValue gameModeUseItemOnDetour(void* gameMode, void* item, const void* position, std::uint8_t face, const void* hit, std::uint32_t interactionMode, const void* block, bool firstEvent) {
    GameModeActionScope scope{GameModeType::GameMode, gameMode};
    // The game calls this twice per placement (the predictive pass and the
    // authoritative one); charging both would halve every use budget. Only the
    // first pass is a click.
    if (firstEvent && scope.veto(InteractionRequest::UseItemOn, position)) return InteractionResultValue{};
    const auto result = gameModeUseItemOnOriginal ? gameModeUseItemOnOriginal(gameMode, item, position, face, hit, interactionMode, block, firstEvent) : InteractionResultValue{};
    if (firstEvent && (interactionSucceeded(result) || (interactionSwings(result) && itemStackHasItem(item))))
        scope.publish(GameModeAction::UseItemOn, false, false, position);
    return result;
}

InteractionResultValue survivalModeUseItemOnDetour(void* gameMode, void* item, const void* position, std::uint8_t face, const void* hit, std::uint32_t interactionMode, const void* block, bool firstEvent) {
    GameModeActionScope scope{GameModeType::SurvivalMode, gameMode};
    if (firstEvent && scope.veto(InteractionRequest::UseItemOn, position)) return InteractionResultValue{};
    const auto result = survivalModeUseItemOnOriginal ? survivalModeUseItemOnOriginal(gameMode, item, position, face, hit, interactionMode, block, firstEvent) : InteractionResultValue{};
    if (firstEvent && (interactionSucceeded(result) || (interactionSwings(result) && itemStackHasItem(item))))
        scope.publish(GameModeAction::UseItemOn, false, false, position);
    return result;
}

bool gameModeInteractDetour(void* gameMode, void* target, const void* location, std::uint32_t interactionMode) {
    GameModeActionScope scope{GameModeType::GameMode, gameMode};
    if (scope.veto(InteractionRequest::Interact)) return false;
    const bool result = gameModeInteractOriginal ? gameModeInteractOriginal(gameMode, target, location, interactionMode) : false;
    if (result) scope.publish(GameModeAction::Interact);
    return result;
}

bool survivalModeInteractDetour(void* gameMode, void* target, const void* location, std::uint32_t interactionMode) {
    GameModeActionScope scope{GameModeType::SurvivalMode, gameMode};
    if (scope.veto(InteractionRequest::Interact)) return false;
    const bool result = survivalModeInteractOriginal ? survivalModeInteractOriginal(gameMode, target, location, interactionMode) : false;
    if (result) scope.publish(GameModeAction::Interact);
    return result;
}

bool gameModeAttackDetour(void* gameMode, void* target, bool playPredictiveSound, const void* hitPosition) {
    const AttackKind kind = attackKindFor(gameMode);
    const GameModeType modeKind = kind == AttackKind::SurvivalMode ? GameModeType::SurvivalMode : GameModeType::GameMode;
    GameModeActionScope scope{modeKind, gameMode};
    scope.publish(GameModeAction::Attack);
    AttackEvent event{kind, gameMode, reinterpret_cast<bedrocktools::sdk::Actor*>(target), reinterpret_cast<void*>(static_cast<std::uintptr_t>(playPredictiveSound)), const_cast<void*>(hitPosition)};
    bus().publish(event);
    if (event.cancelled()) return false;
    return gameModeAttackOriginal ? gameModeAttackOriginal(gameMode, target, playPredictiveSound, hitPosition) : false;
}
#endif

#if !defined(BEDROCKTOOLS_TRAJECTORY_ONLY) && !defined(BEDROCKTOOLS_IMMERSIVEPORTALS_ONLY) && !defined(BEDROCKTOOLS_AUTOARMOR_ONLY)
void* clientUpdateDetour(void* clientInstance, bool value) {
    if (clientInstance) currentClientInstance.store(clientInstance, std::memory_order_release);
    void* result = clientUpdateOriginal ? clientUpdateOriginal(clientInstance, value) : nullptr;
    ClientInstanceUpdateEvent event{reinterpret_cast<bedrocktools::sdk::ClientInstance*>(clientInstance)};
    bus().publish(event);
    return result;
}

std::uint32_t containerSlotSelectedDetour(void* controller, const std::string& collectionName, int index) {
    ContainerSlotSelectedEvent event{controller, collectionName, index};
    bus().publish(event);
    const auto result = !event.cancelled() && containerSlotSelectedOriginal
        ? containerSlotSelectedOriginal(controller, collectionName, index) : 0;
    event.afterSelection = true;
    bus().publish(event);
    return result;
}
#endif

void* containerOpenDetour(void* a0, void* a1, void* a2, void* a3, void* a4, void* a5, void* a6, void* a7) {
    ScreenStateEvent event{ScreenKind::Container, ScreenPhase::Opened, a0};
    bus().publish(event);
    return containerOpenOriginal ? containerOpenOriginal(a0, a1, a2, a3, a4, a5, a6, a7) : nullptr;
}

void* containerCloseDetour(void* a0, void* a1, void* a2, void* a3, void* a4, void* a5, void* a6, void* a7) {
    ScreenStateEvent event{ScreenKind::Container, ScreenPhase::Closed, a0};
    bus().publish(event);
    return containerCloseOriginal ? containerCloseOriginal(a0, a1, a2, a3, a4, a5, a6, a7) : nullptr;
}

void* chatOpenDetour(void* a0, void* a1, void* a2, void* a3, void* a4, void* a5, void* a6, void* a7) {
    ScreenStateEvent event{ScreenKind::Chat, ScreenPhase::Opened, a0};
    bus().publish(event);
    return chatOpenOriginal ? chatOpenOriginal(a0, a1, a2, a3, a4, a5, a6, a7) : nullptr;
}

void* chatCloseDetour(void* a0, void* a1, void* a2, void* a3, void* a4, void* a5, void* a6, void* a7) {
    ScreenStateEvent event{ScreenKind::Chat, ScreenPhase::Closed, a0};
    bus().publish(event);
    return chatCloseOriginal ? chatCloseOriginal(a0, a1, a2, a3, a4, a5, a6, a7) : nullptr;
}

#if !defined(BEDROCKTOOLS_TRAJECTORY_ONLY) && !defined(BEDROCKTOOLS_ITEMHIGHLIGHTER_ONLY) && !defined(BEDROCKTOOLS_AUTOBOW_ONLY) && !defined(BEDROCKTOOLS_IMMERSIVEPORTALS_ONLY) && !defined(BEDROCKTOOLS_AUTOARMOR_ONLY) && !defined(BEDROCKTOOLS_CHESTSTEALER_ONLY)
using EglSwapBuffersFn = EGLBoolean(*)(EGLDisplay, EGLSurface);
EglSwapBuffersFn swapBuffersOriginal = nullptr;

EGLBoolean swapBuffersDetour(EGLDisplay display, EGLSurface surface) {
    if (eglGetCurrentContext() != EGL_NO_CONTEXT) {
        FrameEvent event;
        bus().publish(event);
    }
    return swapBuffersOriginal ? swapBuffersOriginal(display, surface) : EGL_FALSE;
}

bool hookEgl() {
    auto egl = bedrocktools::hooks::openLibrary("libEGL.so");
    if (!egl) return false;
    const auto address = bedrocktools::hooks::symbol(egl, "eglSwapBuffers");
    if (!address) {
        bedrocktools::hooks::closeLibrary(egl);
        return false;
    }
    auto handle = bedrocktools::hooks::install(reinterpret_cast<void*>(address), reinterpret_cast<void*>(swapBuffersDetour), reinterpret_cast<void**>(&swapBuffersOriginal));
    bedrocktools::hooks::closeLibrary(egl);
    if (!handle) return false;
    if (handleCount < handles.size()) handles[handleCount++] = handle;
    return true;
}
#endif
}

bool install() {
    std::lock_guard lock(installMutex);
    if (installed) return true;
    hookSignature(SignatureId::NormalTick, reinterpret_cast<void*>(tickDetour), &tickOriginal);
    hookSignature(SignatureId::ContainerScreenControllerOpen, reinterpret_cast<void*>(containerOpenDetour), &containerOpenOriginal);
    hookSignature(SignatureId::ContainerScreenControllerDtor, reinterpret_cast<void*>(containerCloseDetour), &containerCloseOriginal);
    hookSignature(SignatureId::ChatScreenOpen, reinterpret_cast<void*>(chatOpenDetour), &chatOpenOriginal);
    hookSignature(SignatureId::ChatScreenDtor, reinterpret_cast<void*>(chatCloseDetour), &chatCloseOriginal);
#if defined(BEDROCKTOOLS_TRAJECTORY_ONLY) || defined(BEDROCKTOOLS_IMMERSIVEPORTALS_ONLY) || defined(BEDROCKTOOLS_AUTOARMOR_ONLY)
    installed = tickOriginal != nullptr;
#elif defined(BEDROCKTOOLS_CHESTSTEALER_ONLY)
    // Chest Stealer arms itself from a block interaction, reads the local
    // player through the client instance, and refuses the offset-derived
    // container paths on a build whose layout was never verified - so it needs
    // the version string as well. No EGL: the pack draws nothing itself.
    hookSignature(SignatureId::VersionString, reinterpret_cast<void*>(versionDetour), &versionOriginal);
    hookSignature(SignatureId::ClientInstanceUpdate, reinterpret_cast<void*>(clientUpdateDetour), &clientUpdateOriginal);
    hookSignature(SignatureId::GameModeUseItemOn, reinterpret_cast<void*>(gameModeUseItemOnDetour), &gameModeUseItemOnOriginal);
    hookSignature(SignatureId::SurvivalModeUseItemOn, reinterpret_cast<void*>(survivalModeUseItemOnDetour), &survivalModeUseItemOnOriginal);
    installed = tickOriginal != nullptr && clientUpdateOriginal != nullptr;
#elif defined(BEDROCKTOOLS_ITEMHIGHLIGHTER_ONLY)
    hookSignature(SignatureId::ClientInstanceUpdate, reinterpret_cast<void*>(clientUpdateDetour), &clientUpdateOriginal);
    hookSignature(SignatureId::ContainerScreenControllerOnContainerSlotSelected, reinterpret_cast<void*>(containerSlotSelectedDetour), &containerSlotSelectedOriginal);
    installed = tickOriginal != nullptr && clientUpdateOriginal != nullptr;
#elif defined(BEDROCKTOOLS_AUTOBOW_ONLY)
    // Aims on the player tick and needs the client instance to find the local
    // player; the screen hooks above already tell it to stand down while a
    // container or the chat is open.
    hookSignature(SignatureId::ClientInstanceUpdate, reinterpret_cast<void*>(clientUpdateDetour), &clientUpdateOriginal);
    installed = tickOriginal != nullptr && clientUpdateOriginal != nullptr;
#elif defined(BEDROCKTOOLS_BETTERF3_ONLY)
    hookSignature(SignatureId::VersionString, reinterpret_cast<void*>(versionDetour), &versionOriginal);
    hookSignature(SignatureId::ClientInstanceUpdate, reinterpret_cast<void*>(clientUpdateDetour), &clientUpdateOriginal);
    hookEgl();
    installed = tickOriginal != nullptr && clientUpdateOriginal != nullptr;
#elif defined(BEDROCKTOOLS_SODIUM_ONLY)
    // Sodium needs the local-player tick and the frame event (V-Sync). Its
    // own render hooks are installed by the module itself.
    hookEgl();
    installed = tickOriginal != nullptr;
#else
    hookSignature(SignatureId::VersionString, reinterpret_cast<void*>(versionDetour), &versionOriginal);
    hookSignature(SignatureId::GameModeStartDestroyBlock, reinterpret_cast<void*>(gameModeStartDestroyBlockDetour), &gameModeStartDestroyBlockOriginal);
    hookSignature(SignatureId::SurvivalModeStartDestroyBlock, reinterpret_cast<void*>(survivalModeStartDestroyBlockDetour), &survivalModeStartDestroyBlockOriginal);
    hookSignature(SignatureId::GameModeStopDestroyBlock, reinterpret_cast<void*>(gameModeStopDestroyBlockDetour), &gameModeStopDestroyBlockOriginal);
    hookSignature(SignatureId::GameModeStartBuildBlock, reinterpret_cast<void*>(gameModeStartBuildBlockDetour), &gameModeStartBuildBlockOriginal);
    hookSignature(SignatureId::SurvivalModeStartBuildBlock, reinterpret_cast<void*>(survivalModeStartBuildBlockDetour), &survivalModeStartBuildBlockOriginal);
    hookSignature(SignatureId::GameModeUseItem, reinterpret_cast<void*>(gameModeUseItemDetour), &gameModeUseItemOriginal);
    hookSignature(SignatureId::SurvivalModeUseItem, reinterpret_cast<void*>(survivalModeUseItemDetour), &survivalModeUseItemOriginal);
    hookSignature(SignatureId::GameModeUseItemAsAttack, reinterpret_cast<void*>(gameModeUseItemAsAttackDetour), &gameModeUseItemAsAttackOriginal);
    hookSignature(SignatureId::SurvivalModeUseItemAsAttack, reinterpret_cast<void*>(survivalModeUseItemAsAttackDetour), &survivalModeUseItemAsAttackOriginal);
    hookSignature(SignatureId::GameModeUseItemOn, reinterpret_cast<void*>(gameModeUseItemOnDetour), &gameModeUseItemOnOriginal);
    hookSignature(SignatureId::SurvivalModeUseItemOn, reinterpret_cast<void*>(survivalModeUseItemOnDetour), &survivalModeUseItemOnOriginal);
    hookSignature(SignatureId::GameModeInteract, reinterpret_cast<void*>(gameModeInteractDetour), &gameModeInteractOriginal);
    hookSignature(SignatureId::SurvivalModeInteract, reinterpret_cast<void*>(survivalModeInteractDetour), &survivalModeInteractOriginal);
    hookSignature(SignatureId::GameModeAttackInternal, reinterpret_cast<void*>(gameModeAttackDetour), &gameModeAttackOriginal);
    hookSignature(SignatureId::ClientInstanceUpdate, reinterpret_cast<void*>(clientUpdateDetour), &clientUpdateOriginal);
    hookSignature(SignatureId::ContainerScreenControllerOnContainerSlotSelected, reinterpret_cast<void*>(containerSlotSelectedDetour), &containerSlotSelectedOriginal);
    hookEgl();
    installed = tickOriginal != nullptr && clientUpdateOriginal != nullptr;
#endif
    return installed;
}

void uninstall() {
    std::lock_guard lock(installMutex);
    for (std::size_t i = 0; i < handleCount; ++i) {
        if (handles[i]) bedrocktools::hooks::remove(handles[i]);
        handles[i] = nullptr;
    }
    handleCount = 0;
    installed = false;
    currentClientInstance.store(nullptr, std::memory_order_release);
}

void* clientInstance() {
    return currentClientInstance.load(std::memory_order_acquire);
}

std::string gameVersion() {
#if !defined(BEDROCKTOOLS_TRAJECTORY_ONLY) && !defined(BEDROCKTOOLS_ITEMHIGHLIGHTER_ONLY) && !defined(BEDROCKTOOLS_AUTOBOW_ONLY) && !defined(BEDROCKTOOLS_IMMERSIVEPORTALS_ONLY) && !defined(BEDROCKTOOLS_AUTOARMOR_ONLY)
    std::lock_guard lock(gameVersionMutex);
    return cachedGameVersion;
#else
    return {};
#endif
}

}
