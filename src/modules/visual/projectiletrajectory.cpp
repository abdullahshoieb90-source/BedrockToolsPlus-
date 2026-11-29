#include "projectiletrajectory.hpp"
#include "hitrange_geometry.hpp"
#include "hitbox_interp.hpp"
#include "core/memory/Hooks.hpp"
#include "core/RenderState.hpp"
#include <bedrocktools/events/EventBus.hpp>
#include <bedrocktools/events/LocalPlayerTickEvent.hpp>
#include <bedrocktools/memory/Signatures.hpp>
#include <bedrocktools/sdk/Offsets.hpp>
#include <bedrocktools/sdk/structs/Actor.hpp>
#include <bedrocktools/sdk/structs/Player.hpp>
#include <bedrocktools/sdk/structs/ItemStack.hpp>
#include <bedrocktools/sdk/world/Level.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <unistd.h>

namespace {
using namespace bedrocktools::sdk;
namespace off = bedrocktools::sdk::offsets;
using Clock = std::chrono::steady_clock;

ProjectileTrajectoryModule* module = nullptr;

// MaterialPtr struct (mirrored from hitrange.cpp) - moved to anonymous namespace
struct MaterialPtr {
    void* data[2]{nullptr, nullptr};
    MaterialPtr() = default;
    MaterialPtr(const MaterialPtr&) = delete;
    MaterialPtr& operator=(const MaterialPtr&) = delete;
    MaterialPtr(MaterialPtr&& o) noexcept : data{o.data[0], o.data[1]} { o.data[0] = o.data[1] = nullptr; }
    MaterialPtr& operator=(MaterialPtr&& o) noexcept { data[0] = o.data[0]; data[1] = o.data[1]; o.data[0] = o.data[1] = nullptr; return *this; }
    ~MaterialPtr() {}
    explicit operator bool() const { return data[0] != nullptr; }
};

// Safe read helper (mirrored from hitrange.cpp)
template <typename T>
bool safeRead(const void* source, T& destination) noexcept {
    const auto address = reinterpret_cast<std::uintptr_t>(source);
    if (address < 0x10000 || address % alignof(T) != 0) return false;
    iovec local{&destination, sizeof(T)};
    iovec remote{const_cast<void*>(source), sizeof(T)};
    const long read = ::syscall(__NR_process_vm_readv, ::getpid(),
                                &local, 1, &remote, 1, 0L);
    return read == static_cast<long>(sizeof(T));
}

// VTable helper functions (mirrored from hitrange.cpp)
void** gameModeVTable(void* object) noexcept {
    if (reinterpret_cast<std::uintptr_t>(object) < 0x10000) return nullptr;
    void** vtable = nullptr;
    if (!safeRead(object, vtable) || reinterpret_cast<std::uintptr_t>(vtable) < 0x10000) return nullptr;
    return vtable;
}

// Item type identifiers (matching Bedrock's item registry names)
enum class ProjectileItem : int {
    None = 0,
    Bow = 1,
    Crossbow = 2,
    Trident = 3,
    Snowball = 4,
    Egg = 5,
    EnderPearl = 6,
    Arrow = 7,           // fired from dispenser or creative
    FireworkRocket = 8,
    LlamaSpit = 9,
    Potion = 10,         // splash/lingering
    ExperienceBottle = 11,
};

// Item registry name hashes (FNV-1a of the name) for quick identification
// These are computed from known item names in Bedrock 1.26.60
constexpr std::uint64_t hashItemName(const char* name) {
    std::uint64_t h = 0xCBF29CE484222325ULL;
    for (; *name; ++name) h = (static_cast<unsigned char>(*name) ^ h) * 0x100000001B3ULL;
    return h;
}

constexpr std::uint64_t ITEM_BOW            = hashItemName("bow");
constexpr std::uint64_t ITEM_CROSSBOW       = hashItemName("crossbow");
constexpr std::uint64_t ITEM_TRIDENT        = hashItemName("trident");
constexpr std::uint64_t ITEM_SNOWBALL       = hashItemName("snowball");
constexpr std::uint64_t ITEM_EGG            = hashItemName("egg");
constexpr std::uint64_t ITEM_ENDER_PEARL    = hashItemName("ender_pearl");
constexpr std::uint64_t ITEM_ARROW          = hashItemName("arrow");
constexpr std::uint64_t ITEM_FIREWORK_ROCKET= hashItemName("firework_rocket");
constexpr std::uint64_t ITEM_SPLASH_POTION  = hashItemName("splash_potion");
constexpr std::uint64_t ITEM_LINGERING_POTION = hashItemName("lingering_potion");
constexpr std::uint64_t ITEM_EXP_BOTTLE     = hashItemName("experience_bottle");

// Get player's carried item stack using Player::getCarriedItem vtable function
void* getCarriedItemStack(void* player) {
    if (!player || reinterpret_cast<std::uintptr_t>(player) < 0x1000) return nullptr;
    void** vtable = gameModeVTable(player);  // Player vtable
    if (!vtable) return nullptr;
    // PlayerGetCarriedItem is at vtable slot 78 (from Core.hpp)
    constexpr std::size_t kCarriedItemSlot = 78;
    void* func = nullptr;
    if (!safeRead(vtable + kCarriedItemSlot, func)) return nullptr;
    if (reinterpret_cast<std::uintptr_t>(func) < 0x10000) return nullptr;
    using GetCarriedItem = void* (*)(void*);
    return reinterpret_cast<GetCarriedItem>(func)(player);
}

// Get item pointer from ItemStack (offset 0x8 in ItemStackBase)
void* getItemFromStack(void* itemStack) {
    if (!itemStack || reinterpret_cast<std::uintptr_t>(itemStack) < 0x1000) return nullptr;
    void* item = nullptr;
    // ItemStackBase::mItem at offset 0x8 (from ShulkerPreview::ItemStackBaseItem)
    if (!safeRead(reinterpret_cast<const std::byte*>(itemStack) + 0x8, item)) return nullptr;
    return item;
}

// Get item description ID from Item (vtable slot 5 from Inventory::ItemGetDescriptionIdVtableIndex)
int getItemDescriptionId(void* item) {
    if (!item || reinterpret_cast<std::uintptr_t>(item) < 0x1000) return 0;
    void** vtable = gameModeVTable(item);
    if (!vtable) return 0;
    constexpr std::size_t kGetDescriptionIdSlot = 5;
    void* func = nullptr;
    if (!safeRead(vtable + kGetDescriptionIdSlot, func)) return 0;
    if (reinterpret_cast<std::uintptr_t>(func) < 0x10000) return 0;
    using GetDescriptionId = int (*)(void*);
    return reinterpret_cast<GetDescriptionId>(func)(item);
}

// Material helpers (mirrored from hitrange.cpp)
struct HashedString {
    std::uint64_t hash = 0;
    std::string value;
    mutable const HashedString* lastMatch = nullptr;
    explicit HashedString(const char* name) : value(name) {
        hash = 0xCBF29CE484222325ULL;
        for (char c : value) hash = static_cast<unsigned char>(c) ^ (0x100000001B3ULL * hash);
    }
};

using GetMaterial = MaterialPtr (*)(void*, const HashedString*);

// Get the player's eye position (mirrored from hitrange_geometry.hpp)
inline bedrocktools::sdk::Vec3 eyePosition(const bedrocktools::sdk::AABB& box) {
    const float height = std::max(0.0f, box.max.y - box.min.y);
    const float eyeHeight = std::min(1.62f, height * 0.9f);
    return {(box.min.x + box.max.x) * 0.5f, box.min.y + eyeHeight,
            (box.min.z + box.max.z) * 0.5f};
}

// Get the held item's registry name hash
// NOTE: This is a placeholder - actual implementation requires resolving
// Player::getSelectedItem() or reading the main hand item stack via signatures.
// For now, returns 0 (unknown item).
std::uint64_t getHeldItemHash(void* rawPlayer) {
    (void)rawPlayer;
    return 0;
}

// Simplified: identify projectile type from item name string
// In a full implementation, we'd resolve Item::getName or similar
ProjectileItem identifyProjectileItem(const char* itemName) {
    if (!itemName) return ProjectileItem::None;
    std::string name(itemName);
    std::transform(name.begin(), name.end(), name.begin(), ::tolower);
    
    if (name.find("bow") != std::string::npos) return ProjectileItem::Bow;
    if (name.find("crossbow") != std::string::npos) return ProjectileItem::Crossbow;
    if (name.find("trident") != std::string::npos) return ProjectileItem::Trident;
    if (name.find("snowball") != std::string::npos) return ProjectileItem::Snowball;
    if (name.find("egg") != std::string::npos) return ProjectileItem::Egg;
    if (name.find("ender_pearl") != std::string::npos || name.find("enderpearl") != std::string::npos) 
        return ProjectileItem::EnderPearl;
    if (name.find("arrow") != std::string::npos) return ProjectileItem::Arrow;
    if (name.find("firework") != std::string::npos) return ProjectileItem::FireworkRocket;
    if (name.find("splash_potion") != std::string::npos) return ProjectileItem::Potion;
    if (name.find("lingering_potion") != std::string::npos) return ProjectileItem::Potion;
    if (name.find("experience_bottle") != std::string::npos || name.find("exp_bottle") != std::string::npos) 
        return ProjectileItem::ExperienceBottle;
    return ProjectileItem::None;
}

// Get projectile physics parameters for the given item type
struct ProjectilePhysics {
    float initialSpeed = 0.0f;  // blocks/tick at full charge
    float gravity = 0.05f;      // blocks/tick^2
    float drag = 0.99f;         // velocity multiplier per tick
    bool chargeable = false;    // whether speed scales with charge
    float minSpeed = 0.0f;      // speed at zero charge
};

ProjectilePhysics getProjectilePhysics(ProjectileItem item, float charge = 1.0f) {
    ProjectilePhysics phys;
    switch (item) {
        case ProjectileItem::Bow: {
            phys.chargeable = true;
            // Bow: speed = 0.3 + 0.5 * charge^2 (approx), max ~3.0 blocks/tick
            // Full charge (1.0) -> ~3.0, half charge -> ~1.0
            float baseSpeed = 0.3f + 0.5f * charge * charge;
            phys.initialSpeed = std::lerp(0.3f, 3.0f, charge * charge);
            phys.gravity = 0.05f;
            phys.drag = 0.99f;
            phys.minSpeed = 0.3f;
            break;
        }
        case ProjectileItem::Crossbow: {
            phys.chargeable = true;
            // Crossbow: fixed speed ~3.15 blocks/tick (slightly faster than bow)
            // Charge affects whether it's loaded, not speed
            phys.initialSpeed = 3.15f;
            phys.gravity = 0.05f;
            phys.drag = 0.99f;
            phys.minSpeed = 3.15f;
            break;
        }
        case ProjectileItem::Trident: {
            phys.initialSpeed = 2.5f;  // Riptide changes this, but base throw
            phys.gravity = 0.05f;
            phys.drag = 0.99f;
            break;
        }
        case ProjectileItem::Snowball: {
            phys.initialSpeed = 1.5f;
            phys.gravity = 0.03f;  // Snowballs have less gravity
            phys.drag = 0.99f;
            break;
        }
        case ProjectileItem::Egg: {
            phys.initialSpeed = 1.5f;
            phys.gravity = 0.03f;
            phys.drag = 0.99f;
            break;
        }
        case ProjectileItem::EnderPearl: {
            phys.initialSpeed = 1.5f;
            phys.gravity = 0.03f;
            phys.drag = 0.99f;
            break;
        }
        case ProjectileItem::Arrow: {
            phys.initialSpeed = 3.0f;  // Dispenser/creative arrow
            phys.gravity = 0.05f;
            phys.drag = 0.99f;
            break;
        }
        case ProjectileItem::FireworkRocket: {
            phys.initialSpeed = 2.0f;
            phys.gravity = 0.0f;  // Fireworks have custom physics
            phys.drag = 0.95f;
            break;
        }
        case ProjectileItem::Potion: {
            phys.initialSpeed = 1.25f;
            phys.gravity = 0.05f;
            phys.drag = 0.99f;
            break;
        }
        case ProjectileItem::ExperienceBottle: {
            phys.initialSpeed = 1.25f;
            phys.gravity = 0.05f;
            phys.drag = 0.99f;
            break;
        }
        default: break;
    }
    return phys;
}

// Compute muzzle position (where projectile spawns relative to player)
bedrocktools::sdk::Vec3 computeMuzzlePosition(const bedrocktools::sdk::AABB& playerBox, const bedrocktools::sdk::Vec3& eyePos, const bedrocktools::sdk::Vec3& lookDir) {
    // Projectile spawns slightly in front and to the side of the player's eye
    // This is an approximation; actual spawn position varies by item
    const float forwardOffset = 0.5f;
    const float upOffset = -0.1f;  // slightly below eye level
    const float sideOffset = 0.2f; // right hand side
    
    // Calculate right vector from look direction
    bedrocktools::sdk::Vec3 right = {
        -lookDir.z, 0.0f, lookDir.x
    };
    float rightLen = std::sqrt(right.x * right.x + right.z * right.z);
    if (rightLen > 0.001f) {
        right.x /= rightLen;
        right.z /= rightLen;
    }
    
    return {
        eyePos.x + lookDir.x * forwardOffset + right.x * sideOffset,
        eyePos.y + upOffset,
        eyePos.z + lookDir.z * forwardOffset + right.z * sideOffset
    };
}

// Get player's look direction (yaw/pitch to vector)
bedrocktools::sdk::Vec3 getLookDirection(void* rawPlayer) {
    if (!rawPlayer || reinterpret_cast<std::uintptr_t>(rawPlayer) < 0x1000) return {0, 0, -1};
    
    // Read ActorRotationComponent -> mYaw, mPitch
    const auto* bytes = reinterpret_cast<const std::byte*>(rawPlayer);
    void* rotationComponent = nullptr;
    if (!safeRead(bytes + off::Actor::mActorRotationComponent, rotationComponent) ||
        reinterpret_cast<std::uintptr_t>(rotationComponent) < 0x1000) {
        return {0, 0, -1};
    }
    
    float yaw = 0.0f, pitch = 0.0f;
    // ActorRotationComponent layout: mYaw at offset 0x0, mPitch at 0x4 (typical)
    safeRead(reinterpret_cast<const std::byte*>(rotationComponent) + 0x0, yaw);
    safeRead(reinterpret_cast<const std::byte*>(rotationComponent) + 0x4, pitch);
    
    // Convert to direction vector (yaw/pitch in degrees)
    const float yawRad = yaw * 3.14159265358979323846f / 180.0f;
    const float pitchRad = pitch * 3.14159265358979323846f / 180.0f;
    const float cosPitch = std::cos(pitchRad);
    
    return {
        -std::sin(yawRad) * cosPitch,
        -std::sin(pitchRad),
        std::cos(yawRad) * cosPitch
    };
}

// Simulate projectile trajectory
void simulateTrajectoryInternal(const ProjectileTrajectoryModule::ProjectileState& state,
                                 std::vector<bedrocktools::sdk::Vec3>& outPoints,
                                 bedrocktools::sdk::Vec3* outImpact) {
    outPoints.clear();
    outPoints.reserve(state.maxSteps);
    
    bedrocktools::sdk::Vec3 pos = state.startPos;
    bedrocktools::sdk::Vec3 vel = state.velocity;
    
    outPoints.push_back(pos);
    
    for (int i = 1; i < state.maxSteps; ++i) {
        // Apply gravity
        vel.y -= state.gravity;
        
        // Apply drag
        vel.x *= state.drag;
        vel.y *= state.drag;
        vel.z *= state.drag;
        
        // Update position
        pos.x += vel.x * state.stepTime * 20.0f;  // convert to blocks per tick
        pos.y += vel.y * state.stepTime * 20.0f;
        pos.z += vel.z * state.stepTime * 20.0f;
        
        outPoints.push_back(pos);
        
        // Stop if hitting ground (y <= 0) or velocity near zero
        if (pos.y <= 0.0f || (std::abs(vel.x) < 0.01f && std::abs(vel.y) < 0.01f && std::abs(vel.z) < 0.01f)) {
            if (outImpact) *outImpact = pos;
            break;
        }
    }
    
    if (outImpact && outPoints.size() > 1) {
        *outImpact = outPoints.back();
    }
}

} // namespace

// Member function: get material by name
ProjectileTrajectoryModule::MaterialPtr ProjectileTrajectoryModule::getMaterial(const char* name) {
    if (!m_materialGroup) return {};
    auto** vtable = *reinterpret_cast<void***>(m_materialGroup);
    if (!vtable || !vtable[off::VTable::RenderMaterialGroup_getMaterial]) return {};
    HashedString hashed(name);
    using GetMaterial = MaterialPtr (*)(void*, const HashedString*);
    return reinterpret_cast<GetMaterial>(vtable[off::VTable::RenderMaterialGroup_getMaterial])(
        reinterpret_cast<void*>(m_materialGroup), &hashed);
}

// Member function: ensure materials are loaded
void ProjectileTrajectoryModule::ensureMaterials() {
    if (!m_depthMaterial) m_depthMaterial = getMaterial("name_tag_depth_tested");
    if (!seeThrough || m_throughMaterial) return;
    static constexpr const char* kThroughWalls[] = {
        "ui_fill_color",
        "ui_textured_and_glcolor",
    };
    for (const char* candidate : kThroughWalls) {
        m_throughMaterial = getMaterial(candidate);
        if (m_throughMaterial) return;
    }
    m_throughMaterial.data[0] = m_depthMaterial.data[0];
    m_throughMaterial.data[1] = m_depthMaterial.data[1];
}

ProjectileTrajectoryModule::ProjectileTrajectoryModule()
    : Module("Projectile Trajectory", "Shows the predicted flight path of held projectiles (bow, crossbow, trident, snowball, egg, ender pearl, etc.).") {
    module = this;
    hideInHudEditor = true;
}

ProjectileTrajectoryModule::~ProjectileTrajectoryModule() {
    if (module == this) module = nullptr;
}

// ADRP resolution helper (mirrored from hitrange.cpp)
std::uintptr_t resolveAdrp(std::uint32_t* p, std::size_t count, std::uint32_t reg) {
    for (std::size_t i = 0; i < count; ++i) {
        auto insn = p[i];
        if ((insn & 0x1f) != reg) continue;
        if ((insn & 0x9f000000) == 0x90000000) {
            auto bits = ((static_cast<std::uint64_t>((insn >> 3) & 0x1ffffc) |
                          static_cast<std::uint64_t>((insn >> 29) & 3)) << 43);
            auto page = (reinterpret_cast<std::uintptr_t>(&p[i]) & ~0xfffULL) +
                        (static_cast<std::int64_t>(bits) >> 31);
            for (std::size_t j = i + 1; j < count; ++j) {
                auto add = p[j];
                if ((add & 0xff000000) == 0x91000000 && ((add >> 5) & 31) == reg && (add & 31) == reg) {
                    auto imm = (add >> 10) & 0xfff;
                    if (add & 0x400000) imm <<= 12;
                    return page + imm;
                }
                if ((add & 31) == reg) break;
            }
        }
        if ((insn & 0x9f000000) == 0x10000000) {
            auto bits = (static_cast<std::uint64_t>(((insn >> 3) & 0x1ffffc) | (insn >> 29)) << 43);
            return reinterpret_cast<std::uintptr_t>(&p[i]) + (static_cast<std::int64_t>(bits) >> 43);
        }
    }
    return 0;
}

void ProjectileTrajectoryModule::onInit() {
    using bedrocktools::memory::resolve;
    using bedrocktools::memory::SignatureId;
    
    m_patchTarget = reinterpret_cast<void*>(resolve(SignatureId::RenderLevel));
    tessBegin = reinterpret_cast<Begin>(resolve(SignatureId::TessellatorBegin));
    tessColor = reinterpret_cast<TessColor>(resolve(SignatureId::TessellatorColor));
    tessVertex = reinterpret_cast<TessVertex>(resolve(SignatureId::TessellatorVertex));
    auto mesh = resolve(SignatureId::MeshHelpersRenderMeshImmediately2);
    if (!mesh) mesh = resolve(SignatureId::MeshHelpersRenderMeshImmediately);
    renderMesh = reinterpret_cast<RenderMesh>(mesh);
    
    // Material group for depth-tested rendering (ADRP resolution like hitrange)
    auto group = resolve(SignatureId::RenderMaterialGroupCommon);
    if (group) {
        auto address = resolveAdrp(reinterpret_cast<std::uint32_t*>(group), 2, 0);
        if (address) m_materialGroup = address + off::MaterialGroup::mRenderMaterialGroupOffset;
    }
    
    // Subscribe to local player tick to update projectile state
    bedrocktools::events::bus().subscribe<bedrocktools::events::LocalPlayerTickEvent>(
        [](auto& event) {
            if (!module || !module->enabled || !event.player) return;
            auto state = module->computeProjectileState(event.player);
            std::lock_guard lock(module->m_stateMutex);
            module->m_currentState = state;
            module->m_lastPlayer = event.player;
        });
}

void ProjectileTrajectoryModule::onEnable() {
    // Clear state on enable
    std::lock_guard lock(m_stateMutex);
    m_currentState = {};
    m_lastPlayer = nullptr;
    
    // Install render hook
    if (!m_patched && m_patchTarget) {
        m_patched = bedrocktools::hooks::install(m_patchTarget, reinterpret_cast<void*>(&renderHook),
                                                 reinterpret_cast<void**>(&originalRender)) != nullptr;
    }
}

void ProjectileTrajectoryModule::onDisable() {
    std::lock_guard lock(m_stateMutex);
    m_currentState = {};
    m_lastPlayer = nullptr;
}

// Identify projectile item from item description ID
// Description IDs are like "item.minecraft.bow", "item.minecraft.crossbow", etc.
ProjectileItem identifyProjectileFromDescriptionId(int descriptionId) {
    // Note: This is a simplified approach. In reality, description IDs are hashed strings.
    // The actual implementation would need to resolve the string from the ID.
    // For now, we return None and the module can be extended with proper string resolution.
    (void)descriptionId;
    return ProjectileItem::None;
}

// Identify projectile item from item name string (if we can get it)
ProjectileItem identifyProjectileItem(const char* itemName) {
    if (!itemName) return ProjectileItem::None;
    std::string name(itemName);
    std::transform(name.begin(), name.end(), name.begin(), ::tolower);
    
    if (name.find("bow") != std::string::npos) return ProjectileItem::Bow;
    if (name.find("crossbow") != std::string::npos) return ProjectileItem::Crossbow;
    if (name.find("trident") != std::string::npos) return ProjectileItem::Trident;
    if (name.find("snowball") != std::string::npos) return ProjectileItem::Snowball;
    if (name.find("egg") != std::string::npos) return ProjectileItem::Egg;
    if (name.find("ender_pearl") != std::string::npos || name.find("enderpearl") != std::string::npos) 
        return ProjectileItem::EnderPearl;
    if (name.find("arrow") != std::string::npos) return ProjectileItem::Arrow;
    if (name.find("firework") != std::string::npos) return ProjectileItem::FireworkRocket;
    if (name.find("splash_potion") != std::string::npos) return ProjectileItem::Potion;
    if (name.find("lingering_potion") != std::string::npos) return ProjectileItem::Potion;
    if (name.find("experience_bottle") != std::string::npos || name.find("exp_bottle") != std::string::npos) 
        return ProjectileItem::ExperienceBottle;
    return ProjectileItem::None;
}

ProjectileTrajectoryModule::ProjectileState ProjectileTrajectoryModule::computeProjectileState(void* rawPlayer) {
    ProjectileState state;
    state.valid = false;
    state.charging = false;
    state.charge = 0.0f;
    state.itemType = static_cast<int>(ProjectileItem::None);
    state.maxSteps = maxSteps;
    state.stepTime = stepTime;
    
    if (!rawPlayer || reinterpret_cast<std::uintptr_t>(rawPlayer) < 0x1000) return state;
    
    // Get player AABB for eye position
    auto* player = reinterpret_cast<bedrocktools::sdk::Actor*>(rawPlayer);
    const AABB playerBox = player->bounds();
    if (!hitrange::validBox(playerBox)) return state;
    
    // Get look direction
    const Vec3 lookDir = getLookDirection(rawPlayer);
    if (!hitbox::isFinite(lookDir)) return state;
    
    // Get eye position
    const Vec3 eyePos = eyePosition(playerBox);
    
    // Get carried item stack
    void* itemStack = getCarriedItemStack(rawPlayer);
    if (!itemStack) return state;
    
    // Get item pointer from stack
    void* itemPtr = getItemFromStack(itemStack);
    if (!itemPtr) return state;
    
    // Get item description ID
    int descriptionId = getItemDescriptionId(itemPtr);
    if (descriptionId == 0) return state;
    
    // TODO: Resolve description ID to string name
    // For now, we can't easily get the string name without more signatures
    // This is a placeholder - the module structure is ready for when item name resolution is implemented
    
    // Placeholder: For testing, you can uncomment the following to simulate a bow
    // state.valid = true;
    // state.itemType = static_cast<int>(ProjectileItem::Bow);
    // state.charge = 1.0f;
    // state.charging = true;
    
    // Check if player is charging (using item)
    // This would require reading Player::mUsingItem or similar
    // For now, we'll assume charging if it's a bow/crossbow
    // state.charging = (state.itemType == static_cast<int>(ProjectileItem::Bow) || 
    //                   state.itemType == static_cast<int>(ProjectileItem::Crossbow));
    
    if (!state.valid) return state;
    
    // Compute physics
    ProjectileItem projItem = static_cast<ProjectileItem>(state.itemType);
    ProjectilePhysics phys = getProjectilePhysics(projItem, state.charge);
    
    state.gravity = phys.gravity;
    state.drag = phys.drag;
    state.maxSteps = maxSteps;
    state.stepTime = stepTime;
    
    // Compute muzzle position
    state.startPos = computeMuzzlePosition(playerBox, eyePos, lookDir);
    
    // Compute initial velocity
    float speed = phys.chargeable ? std::lerp(phys.minSpeed, phys.initialSpeed, state.charge) : phys.initialSpeed;
    state.velocity = {
        lookDir.x * speed,
        lookDir.y * speed,
        lookDir.z * speed
    };
    
    return state;
}

void ProjectileTrajectoryModule::renderHook(void* renderer, void* screen, void* params) {
    if (module && module->originalRender) {
        module->originalRender(renderer, screen, params);
    }
    if (module) {
        module->renderTrajectory(renderer, screen);
    }
}

void ProjectileTrajectoryModule::renderTrajectory(void* renderer, void* screen) {
    if (!enabled || !tessBegin || !tessColor || !tessVertex || !renderMesh ||
        reinterpret_cast<std::uintptr_t>(renderer) < 0x1000 ||
        reinterpret_cast<std::uintptr_t>(screen) < 0x1000) return;
    
    ProjectileState state;
    {
        std::lock_guard lock(m_stateMutex);
        state = m_currentState;
    }
    
    if (!state.valid || (onlyWhenCharging && !state.charging)) return;
    
    // Simulate trajectory
    std::vector<Vec3> points;
    Vec3 impactPoint;
    simulateTrajectoryInternal(state, points, &impactPoint);
    
    if (points.size() < 2) return;
    
    ensureMaterials();
    MaterialPtr* material = seeThrough ? &m_throughMaterial : &m_depthMaterial;
    if (!material || !(*material)) return;
    
    auto scr = reinterpret_cast<std::uintptr_t>(screen);
    auto tess = *reinterpret_cast<std::uintptr_t*>(scr + off::ScreenContext::mTessellator);
    auto lrp = *reinterpret_cast<std::uintptr_t*>(
        reinterpret_cast<std::uintptr_t>(renderer) + off::LevelRenderer::mLevelRendererPlayer);
    if (tess < 0x1000 || lrp < 0x1000) return;
    
    const Vec3 cam = *reinterpret_cast<const Vec3*>(lrp + off::LevelRendererPlayer::mCamPos);
    bedrocktools::core::ScopedShaderColor shaderColor(screen);
    if (!shaderColor) return;
    
    // Draw trajectory line as a line strip
    const int vertexCount = static_cast<int>(points.size());
    tessBegin(reinterpret_cast<void*>(tess), nullptr, 1, vertexCount, 0);
    
    // Trajectory color
    const uint32_t trajColor = trajectoryColor;
    const float trajRed = ((trajColor >> 16) & 255) / 255.0f;
    const float trajGreen = ((trajColor >> 8) & 255) / 255.0f;
    const float trajBlue = (trajColor & 255) / 255.0f;
    const float trajAlpha = ((trajColor >> 24) & 255) / 255.0f;
    
    for (int i = 0; i < vertexCount; ++i) {
        const Vec3& p = points[i];
        // Fade out towards the end
        float fade = 1.0f - (static_cast<float>(i) / (vertexCount - 1)) * 0.5f;
        
        tessColor(reinterpret_cast<void*>(tess), trajRed, trajGreen, trajBlue, trajAlpha * fade);
        tessVertex(reinterpret_cast<void*>(tess), p.x - cam.x, p.y - cam.y, p.z - cam.z);
    }
    
    // Draw impact point marker if enabled
    if (showImpactPoint && hitbox::isFinite(impactPoint)) {
        const uint32_t impColor = impactColor;
        const float impRed = ((impColor >> 16) & 255) / 255.0f;
        const float impGreen = ((impColor >> 8) & 255) / 255.0f;
        const float impBlue = (impColor & 255) / 255.0f;
        const float impAlpha = ((impColor >> 24) & 255) / 255.0f;
        
        // Draw a small cross at impact point (6 vertices for 3 lines)
        const float markerSize = 0.2f;
        tessColor(reinterpret_cast<void*>(tess), impRed, impGreen, impBlue, impAlpha);
        // X axis line
        tessVertex(reinterpret_cast<void*>(tess), impactPoint.x - cam.x - markerSize, impactPoint.y - cam.y, impactPoint.z - cam.z);
        tessVertex(reinterpret_cast<void*>(tess), impactPoint.x - cam.x + markerSize, impactPoint.y - cam.y, impactPoint.z - cam.z);
        // Y axis line
        tessVertex(reinterpret_cast<void*>(tess), impactPoint.x - cam.x, impactPoint.y - cam.y - markerSize, impactPoint.z - cam.z);
        tessVertex(reinterpret_cast<void*>(tess), impactPoint.x - cam.x, impactPoint.y - cam.y + markerSize, impactPoint.z - cam.z);
        // Z axis line
        tessVertex(reinterpret_cast<void*>(tess), impactPoint.x - cam.x, impactPoint.y - cam.y, impactPoint.z - cam.z - markerSize);
        tessVertex(reinterpret_cast<void*>(tess), impactPoint.x - cam.x, impactPoint.y - cam.y, impactPoint.z - cam.z + markerSize);
    }
    
    char pad[0x100]{};
    renderMesh(screen, reinterpret_cast<void*>(tess), material, pad);
}

void ProjectileTrajectoryModule::loadConfig(const nlohmann::json& j) {
    Module::loadConfig(j);
    if (j.contains("lineWidth")) {
        try { lineWidth = std::clamp(j["lineWidth"].get<float>(), 0.02f, 0.5f); } catch (...) {}
    }
    if (j.contains("trajectoryColor") && j["trajectoryColor"].is_string()) {
        trajectoryColor = hitrange::parseColor(j["trajectoryColor"].get<std::string>(), trajectoryColor);
    }
    if (j.contains("impactColor") && j["impactColor"].is_string()) {
        impactColor = hitrange::parseColor(j["impactColor"].get<std::string>(), impactColor);
    }
    if (j.contains("showImpactPoint")) { try { showImpactPoint = j["showImpactPoint"].get<bool>(); } catch (...) {} }
    if (j.contains("showBounce")) { try { showBounce = j["showBounce"].get<bool>(); } catch (...) {} }
    if (j.contains("maxSteps")) { try { maxSteps = std::clamp(j["maxSteps"].get<int>(), 10, 1000); } catch (...) {} }
    if (j.contains("stepTime")) { try { stepTime = std::clamp(j["stepTime"].get<float>(), 0.01f, 1.0f); } catch (...) {} }
    if (j.contains("onlyWhenCharging")) { try { onlyWhenCharging = j["onlyWhenCharging"].get<bool>(); } catch (...) {} }
    if (j.contains("seeThrough")) { try { seeThrough = j["seeThrough"].get<bool>(); } catch (...) {} }
}

void ProjectileTrajectoryModule::saveConfig(nlohmann::json& j) {
    Module::saveConfig(j);
    j["lineWidth"] = lineWidth;
    j["trajectoryColor"] = hitrange::colorString(trajectoryColor);
    j["impactColor"] = hitrange::colorString(impactColor);
    j["showImpactPoint"] = showImpactPoint;
    j["showBounce"] = showBounce;
    j["maxSteps"] = maxSteps;
    j["stepTime"] = stepTime;
    j["onlyWhenCharging"] = onlyWhenCharging;
    j["seeThrough"] = seeThrough;
}

bool ProjectileTrajectoryModule::showInLegacyMenu(std::string_view key) const {
    return Module::showInLegacyMenu(key);
}