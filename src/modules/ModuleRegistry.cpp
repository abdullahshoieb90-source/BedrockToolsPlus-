#include "ModuleRegistry.hpp"
#if defined(BEDROCKTOOLS_TRAJECTORY_ONLY)
#include "visual/trajectory.hpp"
#endif
#if defined(BEDROCKTOOLS_ITEMHIGHLIGHTER_ONLY)
#include "visual/itemhighlighter.hpp"
#endif
#if defined(BEDROCKTOOLS_AUTOBOW_ONLY)
#include "misc/autobow.hpp"
#endif
#if defined(BEDROCKTOOLS_BETTERF3_ONLY)
#include "hud/betterf3.hpp"
#endif
#if defined(BEDROCKTOOLS_IMMERSIVEPORTALS_ONLY)
#include "visual/immersiveportals.hpp"
#endif
#if defined(BEDROCKTOOLS_AUTOARMOR_ONLY)
#include "misc/autoarmor.hpp"
#endif
#if defined(BEDROCKTOOLS_CHESTSTEALER_ONLY)
#include "player/cheststealer.hpp"
#endif
#if !defined(BEDROCKTOOLS_TRAJECTORY_ONLY) && !defined(BEDROCKTOOLS_ITEMHIGHLIGHTER_ONLY) && !defined(BEDROCKTOOLS_AUTOBOW_ONLY) && !defined(BEDROCKTOOLS_BETTERF3_ONLY) && !defined(BEDROCKTOOLS_IMMERSIVEPORTALS_ONLY) && !defined(BEDROCKTOOLS_AUTOARMOR_ONLY) && !defined(BEDROCKTOOLS_CHESTSTEALER_ONLY) && !defined(BEDROCKTOOLS_CAPE_ONLY)
#include "misc/hitsound.hpp"
#include "hud/effectdisplay.hpp"
#include "visual/hitbox.hpp"
#include "visual/blockoutline.hpp"
#include "visual/jumpcircle.hpp"
#include "visual/damagecircle.hpp"
#include "visual/hitrange.hpp"
#include "misc/commentkey.hpp"
#include "misc/commandhotkey.hpp"
#ifdef BEDROCKTOOLS_CHEST_DIAGNOSTICS
#include "misc/chest_diagnostics.hpp"
#endif
#include "hud/crosshair.hpp"
#include <bedrocktools/modules/visual/wings.hpp>
#include "hud/inventoryhud.hpp"
#include "hud/armorhud.hpp"
#include "hud/paperdoll.hpp"
#endif

#if defined(BEDROCKTOOLS_CAPE_ONLY)
#include <bedrocktools/modules/visual/cape.hpp>
#endif


ModuleRegistry& ModuleRegistry::get() {
    static ModuleRegistry registry;
    return registry;
}

Module* ModuleRegistry::find(std::string_view id) const {
    const auto it = mById.find(id);
    return it == mById.end() ? nullptr : it->second;
}

const std::vector<Module*>& ModuleRegistry::modules() const {
    return mView;
}

void ModuleRegistry::initialize() {
    if (mInitialized) return;
    for (auto* module : mView) module->onInit();
    mInitialized = true;
}

void ModuleRegistry::onFrame() {
    for (auto* module : mView) if (module->enabled) module->onFrame();
}

bool ModuleRegistry::onMouseEvent(int button, bool isDown) {
    bool consumed = false;
    for (auto* module : mView) if (module->onMouseEvent(button, isDown)) consumed = true;
    return consumed;
}

bool ModuleRegistry::onKeyEvent(int key, bool isDown) {
    bool consumed = false;
    for (auto* module : mView) if (module->onKeyEvent(key, isDown)) consumed = true;
    return consumed;
}

bool ModuleRegistry::onTouchEvent(float x, float y, bool isDown) {
    bool consumed = false;
    for (auto* module : mView) if (module->onTouchEvent(x, y, isDown)) consumed = true;
    return consumed;
}

void ModuleRegistry::setKeybindBlocked(bool blocked) {
    mKeybindBlocked = blocked;
}

bool ModuleRegistry::keybindBlocked() const {
    return mKeybindBlocked;
}

void registerAllModules() {
    auto& registry = ModuleRegistry::get();
    if (!registry.modules().empty()) return;
#ifdef BEDROCKTOOLS_CAPE_ONLY
    fprintf(stderr, "[Cape DEBUG] registerAllModules: BEDROCKTOOLS_CAPE_ONLY defined, registering CapeModule\n");
#endif
#if !defined(BEDROCKTOOLS_TRAJECTORY_ONLY) && !defined(BEDROCKTOOLS_ITEMHIGHLIGHTER_ONLY) && !defined(BEDROCKTOOLS_AUTOBOW_ONLY) && !defined(BEDROCKTOOLS_BETTERF3_ONLY) && !defined(BEDROCKTOOLS_IMMERSIVEPORTALS_ONLY) && !defined(BEDROCKTOOLS_AUTOARMOR_ONLY) && !defined(BEDROCKTOOLS_CHESTSTEALER_ONLY) && !defined(BEDROCKTOOLS_CAPE_ONLY)
    registry.emplace<HitSoundModule>();
    registry.emplace<EffectDisplayModule>();
    registry.emplace<HitboxModule>();
    registry.emplace<BlockOutlineModule>();
    registry.emplace<CommentKey>();
    registry.emplace<CommandHotkeyModule>();
    registry.emplace<CrosshairModule>();
    registry.emplace<WingsModule>();
    registry.emplace<InventoryHudModule>();
    registry.emplace<ArmorModule>();
    registry.emplace<PaperDollModule>();
    registry.emplace<JumpCircleModule>();
    registry.emplace<DamageCircleModule>();
    registry.emplace<HitRangeModule>();
#ifdef BEDROCKTOOLS_CHEST_DIAGNOSTICS
    registry.emplace<ChestDiagnosticsModule>();
#endif
#endif
#if defined(BEDROCKTOOLS_TRAJECTORY_ONLY)
    registry.emplace<ProjectileTrajectoryModule>();
#endif
#if defined(BEDROCKTOOLS_ITEMHIGHLIGHTER_ONLY)
    registry.emplace<ItemHighlighterModule>();
#endif
#if defined(BEDROCKTOOLS_BETTERF3_ONLY)
    registry.emplace<BetterF3Module>();
#endif
#if defined(BEDROCKTOOLS_IMMERSIVEPORTALS_ONLY)
    registry.emplace<ImmersivePortalsModule>();
#endif
#if defined(BEDROCKTOOLS_AUTOARMOR_ONLY)
    registry.emplace<AutoArmorModule>();
#endif
#if defined(BEDROCKTOOLS_CHESTSTEALER_ONLY)
    registry.emplace<ChestStealerModule>();
#endif
#if defined(BEDROCKTOOLS_AUTOBOW_ONLY)
    registry.emplace<AutoBowModule>();
#endif
#if defined(BEDROCKTOOLS_CAPE_ONLY)
    registry.emplace<CapeModule>();
    fprintf(stderr, "[Cape DEBUG] registerAllModules: CapeModule emplaced, total modules=%zu\n", registry.modules().size());
#endif
}
