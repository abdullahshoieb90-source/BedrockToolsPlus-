#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace bedrocktools::autoarmor {

inline constexpr std::size_t kArmorSlotCount = 4;
inline constexpr std::size_t kHotbarSlotCount = 9;
inline constexpr std::size_t kTotalInventorySlots = 36;

inline constexpr int kMinEquipDelayMs = 0;
inline constexpr int kMaxEquipDelayMs = 1000;
inline constexpr int kDefaultEquipDelayMs = 150;

inline constexpr int kMinDurabilityPercentMin = 0;
inline constexpr int kMinDurabilityPercentMax = 50;
inline constexpr int kDefaultMinDurabilityPercent = 0;

inline constexpr double kUpgradeEpsilon = 0.05;
inline constexpr std::uint64_t kFailedSlotBackoffMs = 2000ULL;

// Disposal (Clean Up Armor). A piece is only given away when it is clearly not
// worth carrying, so the margin is wider than the equip hysteresis above: a
// near-tie is kept, not thrown away. Losing gear is not undoable, and every
// rule below is written to fail towards keeping the item.
inline constexpr double kDisposalMarginScore = 1.0;

// Enchantments that make a piece worth keeping whatever its score says, per
// the "Mending / Thorns / high Protection" rule. Protection has to be real
// protection, not a level-1 roll that any villager sells.
inline constexpr int kKeepProtectionAtLeast = 3;

// Verified Bedrock Edition Enchant::Type IDs (1.26.60.X Enchant.h).
inline constexpr int kEnchantProtection = 0;
inline constexpr int kEnchantFireProtection = 1;
inline constexpr int kEnchantFeatherFalling = 2;
inline constexpr int kEnchantBlastProtection = 3;
inline constexpr int kEnchantProjectileProtection = 4;
inline constexpr int kEnchantThorns = 5;
inline constexpr int kEnchantRespiration = 6;
inline constexpr int kEnchantDepthStrider = 7;
inline constexpr int kEnchantAquaAffinity = 8;
inline constexpr int kEnchantUnbreaking = 17;
inline constexpr int kEnchantFrostWalker = 25;
inline constexpr int kEnchantMending = 26;
inline constexpr int kEnchantCurseOfBinding = 27;
inline constexpr int kEnchantCurseOfVanishing = 28;
inline constexpr int kEnchantSoulSpeed = 36;
inline constexpr int kEnchantSwiftSneak = 37;

enum class ArmorSlot : std::uint8_t {
    Helmet = 0,
    Chestplate = 1,
    Leggings = 2,
    Boots = 3,
    None = 255,
};

enum class ArmorTier : std::uint8_t {
    None = 0,
    Leather,
    Gold,
    Copper,
    Chain,
    Turtle,
    Iron,
    Diamond,
    Netherite,
    Elytra,
    CarvedPumpkin,
};

enum class OperatingMode : int {
    Smart = 0,          // Hotbar when closed + full 36-slot inventory when open
    InventoryOnly = 1,  // Full 36-slot inventory only when open
    HotbarOnly = 2,     // Hotbar 0..8 only when closed
};

enum class EnchantPriority : int {
    Balanced = 0,
    Protection = 1,
    Blast = 2,
    Fire = 3,
    Projectile = 4,
};

struct ArmorEnchants {
    int protection = 0;
    int fireProtection = 0;
    int featherFalling = 0;
    int blastProtection = 0;
    int projectileProtection = 0;
    int thorns = 0;
    int respiration = 0;
    int depthStrider = 0;
    int aquaAffinity = 0;
    int unbreaking = 0;
    int frostWalker = 0;
    int mending = 0;
    int curseOfBinding = 0;
    int curseOfVanishing = 0;
    int soulSpeed = 0;
    int swiftSneak = 0;
    // Enchantments with no field of their own are still counted here, so
    // "keep anything enchanted" sees Soul Speed only-on-boots, Respiration,
    // Lure-style exotics and anything a future build adds.
    int otherCount = 0;

    void applyEnchant(int id, int level) noexcept {
        if (level <= 0) return;
        const int clamped = std::min(level, 255);
        switch (id) {
            case kEnchantProtection:           protection = std::max(protection, clamped); break;
            case kEnchantFireProtection:       fireProtection = std::max(fireProtection, clamped); break;
            case kEnchantFeatherFalling:       featherFalling = std::max(featherFalling, clamped); break;
            case kEnchantBlastProtection:      blastProtection = std::max(blastProtection, clamped); break;
            case kEnchantProjectileProtection: projectileProtection = std::max(projectileProtection, clamped); break;
            case kEnchantThorns:               thorns = std::max(thorns, clamped); break;
            case kEnchantRespiration:          respiration = std::max(respiration, clamped); break;
            case kEnchantDepthStrider:         depthStrider = std::max(depthStrider, clamped); break;
            case kEnchantAquaAffinity:         aquaAffinity = std::max(aquaAffinity, clamped); break;
            case kEnchantUnbreaking:           unbreaking = std::max(unbreaking, clamped); break;
            case kEnchantFrostWalker:          frostWalker = std::max(frostWalker, clamped); break;
            case kEnchantMending:              mending = std::max(mending, clamped); break;
            case kEnchantCurseOfBinding:       curseOfBinding = std::max(curseOfBinding, clamped); break;
            case kEnchantCurseOfVanishing:     curseOfVanishing = std::max(curseOfVanishing, clamped); break;
            case kEnchantSoulSpeed:            soulSpeed = std::max(soulSpeed, clamped); break;
            case kEnchantSwiftSneak:           swiftSneak = std::max(swiftSneak, clamped); break;
            default:                           ++otherCount; break;
        }
    }
};

struct ArmorPiece {
    std::string rawNameId{};
    ArmorSlot slot = ArmorSlot::None;
    ArmorTier tier = ArmorTier::None;
    int defense = 0;
    double toughness = 0.0;
    double knockbackResistance = 0.0;
    int maxDurability = 0;
    int damage = 0;
    ArmorEnchants enchants{};
    bool valid = false;

    bool isWearableArmor() const noexcept {
        return valid && slot != ArmorSlot::None &&
               tier != ArmorTier::None &&
               tier != ArmorTier::Elytra &&
               tier != ArmorTier::CarvedPumpkin;
    }

    bool isElytra() const noexcept {
        return valid && tier == ArmorTier::Elytra;
    }

    bool isCarvedPumpkin() const noexcept {
        return valid && tier == ArmorTier::CarvedPumpkin;
    }

    bool hasCurseOfBinding() const noexcept {
        return valid && enchants.curseOfBinding > 0;
    }

    int remainingDurability() const noexcept {
        if (maxDurability <= 0) return 0;
        const int clampedDamage = std::clamp(damage, 0, maxDurability);
        return maxDurability - clampedDamage;
    }

    double durabilityRatio() const noexcept {
        if (maxDurability <= 0) return 1.0;
        return static_cast<double>(remainingDurability()) / static_cast<double>(maxDurability);
    }

    double durabilityPercent() const noexcept {
        return durabilityRatio() * 100.0;
    }
};

// Which armor the Clean Up rule is allowed to give away.
enum class DisposalScope : int {
    // Only what arrived from the container this session, plus a piece Auto
    // Armor itself took off. Armor the player gathered earlier is never
    // touched. This is the default and the safe one.
    SessionLoot = 0,
    // Any piece in the inventory that loses to what is worn.
    AnyWeaker = 1,
    // Every armor piece that is not the one being worn: spares, downgrades and
    // pieces kept for another slot all go. This is the only scope that also
    // runs on the player's own inventory screen, because - unlike the two above
    // - it does not need to know what arrived from a container.
    AllSpare = 2,
};

// Where a piece the Clean Up rule gives away ends up.
enum class DisposalTarget : int {
    // Back into the open container's grid (the original behaviour: a chest raid
    // ends with nothing left filling the inventory).
    OpenContainer = 0,
    // Onto the ground, through the game's own drop transfer - the same
    // ItemStackRequest the player's drop gesture produces.
    Drop = 1,
};

struct Config {
    OperatingMode mode = OperatingMode::Smart;
    int equipDelayMs = kDefaultEquipDelayMs;
    int minDurabilityPercent = kDefaultMinDurabilityPercent;
    EnchantPriority enchantPriority = EnchantPriority::Balanced;
    bool keepElytra = true;
    bool keepCarvedPumpkin = true;
    bool avoidCurseOfBinding = true;
    bool restoreHotbarSlot = true;
    bool equipWhileUsingItem = false;
    bool preferThorns = true;
    // Clean Up Armor: hand spare armor back to the open container once it is
    // clearly beaten by what the player wears. Off by default - it gives items
    // away, so it is never something a user gets without asking for it.
    bool cleanUpArmor = false;
    // A feature of its own, not a mode of Clean Up. Clean Up is a rule that
    // decides whether a piece is a clear loss and may hand it to an open
    // container; this is the separate thing the player asked for: on their own
    // inventory screen, put every piece that is not being worn on the ground.
    // Keeping the two independent means neither can switch on the other, and a
    // player who only wants the drop never has to enable a container rule.
    bool dropArmorOnGround = false;
    DisposalScope disposalScope = DisposalScope::SessionLoot;
    bool keepEnchantedArmor = true;
    // Where a Clean Up piece goes when that rule fires. Open Container is the
    // original behaviour; Drop puts it on the ground. This only affects the
    // Clean Up rule -- dropArmorOnGround does not read it.
    DisposalTarget disposalTarget = DisposalTarget::OpenContainer;
    // Keep anything enchanted at all, not only Mending / Thorns / Protection
    // III+. AllSpare reaches armor the player deliberately owns, so a broader
    // guard is offered.
    bool keepAnyEnchanted = true;
};

struct EquipAction {
    bool valid = false;
    ArmorSlot targetArmorSlot = ArmorSlot::None;
    int sourceInventorySlot = -1; // 0..8 = hotbar, 9..35 = main inventory
    bool targetWasEmpty = false;
    bool isDurabilityRescue = false;
    double currentScore = 0.0;
    double candidateScore = 0.0;
    std::string expectedRawNameId{};
};

inline int clampEquipDelayMs(int ms) noexcept {
    return std::clamp(ms, kMinEquipDelayMs, kMaxEquipDelayMs);
}

inline int clampMinDurabilityPercent(int pct) noexcept {
    return std::clamp(pct, kMinDurabilityPercentMin, kMinDurabilityPercentMax);
}

inline std::string_view stripNamespace(std::string_view name) noexcept {
    constexpr std::string_view prefix = "minecraft:";
    if (name.size() > prefix.size() && name.substr(0, prefix.size()) == prefix) {
        return name.substr(prefix.size());
    }
    return name;
}

inline std::string_view modeLabel(OperatingMode mode) noexcept {
    switch (mode) {
        case OperatingMode::InventoryOnly: return "Inventory Only";
        case OperatingMode::HotbarOnly:    return "Hotbar Only";
        case OperatingMode::Smart:
        default:                           return "Smart";
    }
}

inline std::string_view trimRadioToken(std::string_view raw) noexcept {
    const std::size_t comma = raw.find(',');
    std::string_view token = (comma == std::string_view::npos) ? raw : raw.substr(0, comma);
    while (!token.empty() && (token.front() == ' ' || token.front() == '\t')) token.remove_prefix(1);
    while (!token.empty() && (token.back() == ' ' || token.back() == '\t')) token.remove_suffix(1);
    return token;
}

inline int safeOperatingModeIndex(OperatingMode mode) noexcept {
    const int idx = static_cast<int>(mode);
    return (idx >= 0 && idx <= 2) ? idx : 0;
}

inline std::string modeRadioValue(OperatingMode mode) {
    // LeviLauncher ConfigType::Radio encodes "<selectedIndex>,<opt0>,<opt1>,...".
    return std::to_string(safeOperatingModeIndex(mode)) + ",Smart,Inventory Only,Hotbar Only";
}

inline OperatingMode parseModeRadio(std::string_view raw, OperatingMode fallback = OperatingMode::Smart) noexcept {
    const std::string_view token = trimRadioToken(raw);
    if (token == "0" || token == "Smart" || token == "smart") return OperatingMode::Smart;
    if (token == "1" || token == "Inventory Only" || token == "inventory_only" || token == "Inventory") {
        return OperatingMode::InventoryOnly;
    }
    if (token == "2" || token == "Hotbar Only" || token == "hotbar_only" || token == "Hotbar") {
        return OperatingMode::HotbarOnly;
    }
    return fallback;
}

inline std::string_view enchantPriorityLabel(EnchantPriority priority) noexcept {
    switch (priority) {
        case EnchantPriority::Protection: return "Protection";
        case EnchantPriority::Blast:      return "Blast";
        case EnchantPriority::Fire:       return "Fire";
        case EnchantPriority::Projectile: return "Projectile";
        case EnchantPriority::Balanced:
        default:                          return "Balanced";
    }
}

inline int safeEnchantPriorityIndex(EnchantPriority priority) noexcept {
    const int idx = static_cast<int>(priority);
    return (idx >= 0 && idx <= 4) ? idx : 0;
}

inline std::string enchantPriorityRadioValue(EnchantPriority priority) {
    // LeviLauncher ConfigType::Radio encodes "<selectedIndex>,<opt0>,<opt1>,...".
    return std::to_string(safeEnchantPriorityIndex(priority)) + ",Balanced,Protection,Blast,Fire,Projectile";
}

inline EnchantPriority parseEnchantPriorityRadio(
    std::string_view raw,
    EnchantPriority fallback = EnchantPriority::Balanced) noexcept {
    const std::string_view token = trimRadioToken(raw);
    if (token == "0" || token == "Balanced" || token == "balanced") return EnchantPriority::Balanced;
    if (token == "1" || token == "Protection" || token == "protection") return EnchantPriority::Protection;
    if (token == "2" || token == "Blast" || token == "blast") return EnchantPriority::Blast;
    if (token == "3" || token == "Fire" || token == "fire") return EnchantPriority::Fire;
    if (token == "4" || token == "Projectile" || token == "projectile") return EnchantPriority::Projectile;
    return fallback;
}

inline std::string_view disposalScopeLabel(DisposalScope scope) noexcept {
    switch (scope) {
        case DisposalScope::AnyWeaker: return "Any Weaker";
        case DisposalScope::AllSpare:  return "All Spare Armor";
        case DisposalScope::SessionLoot:
        default:                       return "This Chest Only";
    }
}

inline int safeDisposalScopeIndex(DisposalScope scope) noexcept {
    const int idx = static_cast<int>(scope);
    return (idx >= 0 && idx <= 2) ? idx : 0;
}

inline std::string disposalScopeRadioValue(DisposalScope scope) {
    // LeviLauncher ConfigType::Radio encodes "<selectedIndex>,<opt0>,<opt1>,...".
    return std::to_string(safeDisposalScopeIndex(scope)) +
           ",This Chest Only,Any Weaker,All Spare Armor";
}

inline DisposalScope parseDisposalScopeRadio(
    std::string_view raw,
    DisposalScope fallback = DisposalScope::SessionLoot) noexcept {
    const std::string_view token = trimRadioToken(raw);
    if (token == "0" || token == "This Chest Only" || token == "session_loot") {
        return DisposalScope::SessionLoot;
    }
    if (token == "1" || token == "Any Weaker" || token == "any_weaker") {
        return DisposalScope::AnyWeaker;
    }
    if (token == "2" || token == "All Spare Armor" || token == "all_spare" ||
        token == "All Spare") {
        return DisposalScope::AllSpare;
    }
    return fallback;
}

inline std::string_view disposalTargetLabel(DisposalTarget target) noexcept {
    switch (target) {
        case DisposalTarget::Drop: return "Drop On Ground";
        case DisposalTarget::OpenContainer:
        default:                   return "Open Container";
    }
}

inline int safeDisposalTargetIndex(DisposalTarget target) noexcept {
    const int idx = static_cast<int>(target);
    return (idx >= 0 && idx <= 1) ? idx : 0;
}

inline std::string disposalTargetRadioValue(DisposalTarget target) {
    // LeviLauncher ConfigType::Radio encodes "<selectedIndex>,<opt0>,<opt1>,...".
    return std::to_string(safeDisposalTargetIndex(target)) + ",Open Container,Drop On Ground";
}

inline DisposalTarget parseDisposalTargetRadio(
    std::string_view raw,
    DisposalTarget fallback = DisposalTarget::OpenContainer) noexcept {
    const std::string_view token = trimRadioToken(raw);
    if (token == "0" || token == "Open Container" || token == "open_container") {
        return DisposalTarget::OpenContainer;
    }
    if (token == "1" || token == "Drop On Ground" || token == "drop" || token == "Drop") {
        return DisposalTarget::Drop;
    }
    return fallback;
}

inline ArmorPiece classifyArmorItem(std::string_view rawNameId) {
    ArmorPiece piece{};
    const std::string_view id = stripNamespace(rawNameId);
    if (id.empty()) return piece;

    auto setPiece = [&](ArmorSlot slot, ArmorTier tier, int defense,
                        double toughness, double kbRes, int maxDur) -> ArmorPiece {
        piece.rawNameId = std::string(id);
        piece.slot = slot;
        piece.tier = tier;
        piece.defense = defense;
        piece.toughness = toughness;
        piece.knockbackResistance = kbRes;
        piece.maxDurability = maxDur;
        piece.valid = true;
        return piece;
    };

    if (id == "elytra") {
        return setPiece(ArmorSlot::Chestplate, ArmorTier::Elytra, 0, 0.0, 0.0, 432);
    }
    if (id == "carved_pumpkin") {
        return setPiece(ArmorSlot::Helmet, ArmorTier::CarvedPumpkin, 0, 0.0, 0.0, 0);
    }
    if (id == "turtle_helmet") {
        return setPiece(ArmorSlot::Helmet, ArmorTier::Turtle, 2, 0.0, 0.0, 275);
    }

    // Parse "<material>_<slot>" suffixes for all vanilla 1.26.60.X armor sets.
    ArmorSlot slot = ArmorSlot::None;
    std::string_view material{};
    auto trySuffix = [&](std::string_view suffix, ArmorSlot s) -> bool {
        if (id.size() > suffix.size() &&
            id.substr(id.size() - suffix.size()) == suffix) {
            slot = s;
            material = id.substr(0, id.size() - suffix.size());
            return true;
        }
        return false;
    };

    if (!trySuffix("_helmet", ArmorSlot::Helmet) &&
        !trySuffix("_chestplate", ArmorSlot::Chestplate) &&
        !trySuffix("_leggings", ArmorSlot::Leggings) &&
        !trySuffix("_boots", ArmorSlot::Boots)) {
        return piece;
    }

    const std::size_t idx = static_cast<std::size_t>(slot);

    if (material == "netherite") {
        static constexpr std::array<int, 4> kDef{3, 8, 6, 3};
        static constexpr std::array<int, 4> kDur{407, 592, 555, 481};
        return setPiece(slot, ArmorTier::Netherite, kDef[idx], 3.0, 0.10, kDur[idx]);
    }
    if (material == "diamond") {
        static constexpr std::array<int, 4> kDef{3, 8, 6, 3};
        static constexpr std::array<int, 4> kDur{363, 528, 495, 429};
        return setPiece(slot, ArmorTier::Diamond, kDef[idx], 2.0, 0.0, kDur[idx]);
    }
    if (material == "iron") {
        static constexpr std::array<int, 4> kDef{2, 6, 5, 2};
        static constexpr std::array<int, 4> kDur{165, 240, 225, 195};
        return setPiece(slot, ArmorTier::Iron, kDef[idx], 0.0, 0.0, kDur[idx]);
    }
    if (material == "chainmail" || material == "chain") {
        static constexpr std::array<int, 4> kDef{2, 5, 4, 1};
        static constexpr std::array<int, 4> kDur{165, 240, 225, 195};
        return setPiece(slot, ArmorTier::Chain, kDef[idx], 0.0, 0.0, kDur[idx]);
    }
    if (material == "copper") {
        // Minecraft Bedrock 1.21.111 / 1.26.60.X Copper Armor stats:
        // Defense: Helmet 2, Chestplate 4, Leggings 3, Boots 1 (total 10).
        // Durability: 121 / 176 / 165 / 143 (durability multiplier 11).
        static constexpr std::array<int, 4> kDef{2, 4, 3, 1};
        static constexpr std::array<int, 4> kDur{121, 176, 165, 143};
        return setPiece(slot, ArmorTier::Copper, kDef[idx], 0.0, 0.0, kDur[idx]);
    }
    if (material == "golden" || material == "gold") {
        static constexpr std::array<int, 4> kDef{2, 5, 3, 1};
        static constexpr std::array<int, 4> kDur{77, 112, 105, 91};
        return setPiece(slot, ArmorTier::Gold, kDef[idx], 0.0, 0.0, kDur[idx]);
    }
    if (material == "leather") {
        static constexpr std::array<int, 4> kDef{1, 3, 2, 1};
        static constexpr std::array<int, 4> kDur{55, 80, 75, 65};
        return setPiece(slot, ArmorTier::Leather, kDef[idx], 0.0, 0.0, kDur[idx]);
    }

    return piece;
}

inline bool isBelowMinDurability(const ArmorPiece& piece, const Config& cfg) noexcept {
    if (!piece.isWearableArmor()) return false;
    const int threshold = clampMinDurabilityPercent(cfg.minDurabilityPercent);
    if (threshold <= 0 || piece.maxDurability <= 0) return false;
    return piece.durabilityPercent() < static_cast<double>(threshold);
}

inline double tierTieBreakBonus(ArmorTier tier) noexcept {
    switch (tier) {
        case ArmorTier::Leather:   return 0.0;
        case ArmorTier::Gold:      return 0.10;
        case ArmorTier::Copper:    return 0.25;
        case ArmorTier::Chain:     return 0.40;
        case ArmorTier::Iron:      return 0.60;
        case ArmorTier::Turtle:    return 0.85;
        case ArmorTier::Diamond:   return 1.00;
        case ArmorTier::Netherite: return 1.50;
        default:                   return 0.0;
    }
}

inline double scoreArmorPiece(const ArmorPiece& piece, const Config& cfg) noexcept {
    if (!piece.isWearableArmor()) return -1.0;

    double score = 0.0;

    // 1. Base defensive stats: defense points, armor toughness, knockback resistance.
    score += static_cast<double>(piece.defense) * 10.0;
    score += piece.toughness * 3.0;
    score += piece.knockbackResistance * 15.0;
    score += tierTieBreakBonus(piece.tier);

    // 2. Enchantment weights tuned to the user's priority preset.
    double protW = 6.5;
    double blastW = 2.4;
    double fireW = 2.2;
    double projW = 2.2;
    switch (cfg.enchantPriority) {
        case EnchantPriority::Protection:
            protW = 9.0;
            blastW = 1.5;
            fireW = 1.5;
            projW = 1.5;
            break;
        case EnchantPriority::Blast:
            protW = 6.0;
            blastW = 8.5;
            fireW = 1.8;
            projW = 1.8;
            break;
        case EnchantPriority::Fire:
            protW = 6.0;
            blastW = 1.8;
            fireW = 8.5;
            projW = 1.8;
            break;
        case EnchantPriority::Projectile:
            protW = 6.0;
            blastW = 1.8;
            fireW = 1.8;
            projW = 8.5;
            break;
        case EnchantPriority::Balanced:
        default:
            break;
    }

    const ArmorEnchants& e = piece.enchants;
    score += static_cast<double>(e.protection) * protW;
    score += static_cast<double>(e.blastProtection) * blastW;
    score += static_cast<double>(e.fireProtection) * fireW;
    score += static_cast<double>(e.projectileProtection) * projW;
    score += static_cast<double>(e.featherFalling) * 2.5;
    score += static_cast<double>(e.unbreaking) * 1.4;
    score += static_cast<double>(e.mending > 0 ? 1 : 0) * 4.0;
    if (cfg.preferThorns) {
        score += static_cast<double>(e.thorns) * 1.2;
    }
    score += static_cast<double>(e.swiftSneak) * 1.6;
    score += static_cast<double>(e.depthStrider) * 1.5;
    score += static_cast<double>(e.soulSpeed) * 1.0;
    score += static_cast<double>(e.respiration) * 1.0;
    score += static_cast<double>(e.aquaAffinity > 0 ? 1 : 0) * 1.0;
    score += static_cast<double>(e.frostWalker) * 0.8;
    if (e.curseOfVanishing > 0) {
        score -= 0.5;
    }

    // 3. Durability contribution: max durability tie-break + current condition.
    if (piece.maxDurability > 0) {
        score += static_cast<double>(piece.maxDurability) * 0.002;
        score += piece.durabilityRatio() * 1.5;
    }

    return score;
}

inline bool isEquippedSlotLocked(const ArmorPiece& equipped, const Config& cfg) noexcept {
    if (!equipped.valid) return false;
    // Survival cannot unequip Curse of Binding armor; never loop trying to swap it.
    if (equipped.hasCurseOfBinding()) return true;
    if (cfg.keepElytra && equipped.isElytra()) return true;
    if (cfg.keepCarvedPumpkin && equipped.isCarvedPumpkin()) return true;
    return false;
}

inline bool canEquipCandidate(const ArmorPiece& candidate, const Config& cfg) noexcept {
    if (!candidate.isWearableArmor()) return false;
    if (cfg.avoidCurseOfBinding && candidate.hasCurseOfBinding()) return false;
    if (isBelowMinDurability(candidate, cfg)) return false;
    return true;
}

class CooldownTracker {
public:
    void reset() noexcept {
        mLastActionMs = 0;
        mHasLastAction = false;
        mSlotBackoffUntilMs.fill(0);
    }

    void clearSlotBackoffs() noexcept {
        mSlotBackoffUntilMs.fill(0);
    }

    bool canAct(std::uint64_t nowMs, int delayMs) const noexcept {
        if (!mHasLastAction) return true;
        const std::uint64_t required = static_cast<std::uint64_t>(clampEquipDelayMs(delayMs));
        if (required == 0) return true;
        return nowMs >= mLastActionMs && (nowMs - mLastActionMs) >= required;
    }

    void recordAction(std::uint64_t nowMs) noexcept {
        mLastActionMs = nowMs;
        mHasLastAction = true;
    }

    bool isSlotBackedOff(ArmorSlot slot, std::uint64_t nowMs) const noexcept {
        const std::size_t idx = static_cast<std::size_t>(slot);
        if (idx >= kArmorSlotCount) return false;
        return mSlotBackoffUntilMs[idx] > nowMs;
    }

    void recordSlotFailure(ArmorSlot slot, std::uint64_t nowMs) noexcept {
        const std::size_t idx = static_cast<std::size_t>(slot);
        if (idx >= kArmorSlotCount) return;
        mSlotBackoffUntilMs[idx] = nowMs + kFailedSlotBackoffMs;
    }

    std::array<bool, kArmorSlotCount> blockedMask(std::uint64_t nowMs) const noexcept {
        std::array<bool, kArmorSlotCount> mask{};
        for (std::size_t i = 0; i < kArmorSlotCount; ++i) {
            mask[i] = mSlotBackoffUntilMs[i] > nowMs;
        }
        return mask;
    }

private:
    std::uint64_t mLastActionMs = 0;
    bool mHasLastAction = false;
    std::array<std::uint64_t, kArmorSlotCount> mSlotBackoffUntilMs{};
};

// Selects the single highest-priority armor equip/upgrade action from
// inventory[0..scanLimit-1] for equipped[0..3].
// Priority order:
//   1. Empty armor slots (highest candidate score first, e.g. Chestplate -> Leggings -> Helmet -> Boots)
//   2. Durability rescue swaps (currently worn piece < minDurabilityPercent)
//   3. Strict score upgrades (largest score gain first, requiring > kUpgradeEpsilon)
inline EquipAction selectBestAction(
    const std::array<ArmorPiece, kArmorSlotCount>& equipped,
    const std::array<ArmorPiece, kTotalInventorySlots>& inventory,
    std::size_t scanLimit,
    const Config& cfg,
    const std::array<bool, kArmorSlotCount>& blockedArmorSlots = {}) {
    const std::size_t limit = std::min(scanLimit, kTotalInventorySlots);

    // Find the best valid inventory candidate for each of the 4 armor slots.
    std::array<int, kArmorSlotCount> bestInvSlot{-1, -1, -1, -1};
    std::array<double, kArmorSlotCount> bestInvScore{-1.0, -1.0, -1.0, -1.0};

    for (std::size_t invIdx = 0; invIdx < limit; ++invIdx) {
        const ArmorPiece& cand = inventory[invIdx];
        if (!canEquipCandidate(cand, cfg)) continue;
        const std::size_t slotIdx = static_cast<std::size_t>(cand.slot);
        if (slotIdx >= kArmorSlotCount) continue;
        if (blockedArmorSlots[slotIdx]) continue;

        const double candScore = scoreArmorPiece(cand, cfg);
        if (bestInvSlot[slotIdx] < 0 || candScore > bestInvScore[slotIdx] + 1e-6) {
            bestInvSlot[slotIdx] = static_cast<int>(invIdx);
            bestInvScore[slotIdx] = candScore;
        }
    }

    EquipAction chosenEmpty{};
    EquipAction chosenRescue{};
    EquipAction chosenUpgrade{};
    double bestUpgradeGain = 0.0;

    for (std::size_t slotIdx = 0; slotIdx < kArmorSlotCount; ++slotIdx) {
        if (blockedArmorSlots[slotIdx]) continue;
        const int srcIdx = bestInvSlot[slotIdx];
        if (srcIdx < 0) continue;

        const ArmorPiece& worn = equipped[slotIdx];
        if (isEquippedSlotLocked(worn, cfg)) continue;

        const double candScore = bestInvScore[slotIdx];
        const ArmorSlot armorSlot = static_cast<ArmorSlot>(slotIdx);
        const std::string& rawName = inventory[static_cast<std::size_t>(srcIdx)].rawNameId;

        if (!worn.valid) {
            if (!chosenEmpty.valid || candScore > chosenEmpty.candidateScore + 1e-6) {
                chosenEmpty.valid = true;
                chosenEmpty.targetArmorSlot = armorSlot;
                chosenEmpty.sourceInventorySlot = srcIdx;
                chosenEmpty.targetWasEmpty = true;
                chosenEmpty.isDurabilityRescue = false;
                chosenEmpty.currentScore = 0.0;
                chosenEmpty.candidateScore = candScore;
                chosenEmpty.expectedRawNameId = rawName;
            }
            continue;
        }

        const double wornScore = worn.isWearableArmor() ? scoreArmorPiece(worn, cfg) : 0.0;

        // Rescue worn armor that fell below minDurabilityPercent with any healthy replacement.
        if (isBelowMinDurability(worn, cfg)) {
            if (!chosenRescue.valid || candScore > chosenRescue.candidateScore + 1e-6) {
                chosenRescue.valid = true;
                chosenRescue.targetArmorSlot = armorSlot;
                chosenRescue.sourceInventorySlot = srcIdx;
                chosenRescue.targetWasEmpty = false;
                chosenRescue.isDurabilityRescue = true;
                chosenRescue.currentScore = wornScore;
                chosenRescue.candidateScore = candScore;
                chosenRescue.expectedRawNameId = rawName;
            }
            continue;
        }

        // Standard upgrade: require a strict score gain above hysteresis epsilon.
        const double gain = candScore - wornScore;
        if (gain > kUpgradeEpsilon && (!chosenUpgrade.valid || gain > bestUpgradeGain + 1e-6)) {
            bestUpgradeGain = gain;
            chosenUpgrade.valid = true;
            chosenUpgrade.targetArmorSlot = armorSlot;
            chosenUpgrade.sourceInventorySlot = srcIdx;
            chosenUpgrade.targetWasEmpty = false;
            chosenUpgrade.isDurabilityRescue = false;
            chosenUpgrade.currentScore = wornScore;
            chosenUpgrade.candidateScore = candScore;
            chosenUpgrade.expectedRawNameId = rawName;
        }
    }

    if (chosenEmpty.valid) return chosenEmpty;
    if (chosenRescue.valid) return chosenRescue;
    if (chosenUpgrade.valid) return chosenUpgrade;
    return EquipAction{};
}

// --- Clean Up Armor ---------------------------------------------------------
//
// Deciding to give a player's item away is the one thing in this module that
// cannot be undone, so every rule here is written to fail towards keeping the
// piece. A piece leaves the inventory only when all of the following hold:
//   * it really is wearable armor (an elytra, a carved pumpkin or an unknown
//     item is never disposed of);
//   * it is not protected by an enchantment worth keeping;
//   * the slot it belongs to is filled with something that beats it by a clear
//     margin - a near-tie is kept as a spare;
//   * it is in scope: either it arrived from the container this session, or
//     Auto Armor itself took it off.

// Enchantments that keep a piece regardless of score: Mending (it repairs
// itself), Thorns (reflects damage the score does not model) and Protection at
// a level worth re-applying. A low Protection roll does not qualify.
inline bool hasKeepWorthyEnchant(const ArmorPiece& piece) noexcept {
    if (!piece.valid) return false;
    const ArmorEnchants& e = piece.enchants;
    if (e.mending > 0) return true;
    if (e.thorns > 0) return true;
    if (e.protection >= kKeepProtectionAtLeast) return true;
    return false;
}

// Is this piece one the Clean Up rule may ever give away, before any
// comparison with worn armor?
inline bool isDisposable(const ArmorPiece& piece, const Config& cfg) noexcept {
    if (!cfg.cleanUpArmor) return false;
    // Only the four worn slots. An elytra, a carved pumpkin, a mob head or
    // anything that did not classify is not this rule's business.
    if (!piece.isWearableArmor()) return false;
    if (cfg.keepEnchantedArmor && hasKeepWorthyEnchant(piece)) return false;
    // Curse of Vanishing destroys the piece on death anyway, but it is still
    // the player's; it is disposed of only under the same rules as anything
    // else, so nothing special is done here.
    return true;
}

// Does this piece carry any enchantment at all? Used by the wider "keep
// anything enchanted" guard that All Spare Armor offers, where the rule
// reaches pieces the player deliberately owns rather than loot.
inline bool hasAnyEnchant(const ArmorPiece& piece) noexcept {
    if (!piece.valid) return false;
    const ArmorEnchants& e = piece.enchants;
    return e.protection > 0 || e.fireProtection > 0 || e.featherFalling > 0 ||
           e.blastProtection > 0 || e.projectileProtection > 0 || e.thorns > 0 ||
           e.respiration > 0 || e.depthStrider > 0 || e.aquaAffinity > 0 ||
           e.unbreaking > 0 || e.frostWalker > 0 || e.mending > 0 ||
           e.curseOfBinding > 0 || e.curseOfVanishing > 0 || e.soulSpeed > 0 ||
           e.swiftSneak > 0 || e.otherCount > 0;
}

// Why one inventory slot was or was not handed back, so the decision can be
// read in a log and asserted in a test instead of inferred.
enum class DisposalVerdict : std::uint8_t {
    Dispose = 0,
    RuleOff,            // Clean Up Armor is switched off
    NotArmor,           // not a wearable armor piece
    Protected,          // kept by Mending / Thorns / high Protection
    OutOfScope,         // did not arrive this session (SessionLoot scope)
    SlotEmpty,          // nothing worn in that slot - keep it to wear
    NotClearlyBeaten,   // worn piece does not beat it by the margin
};

inline std::string_view describeDisposalVerdict(DisposalVerdict verdict) noexcept {
    switch (verdict) {
        case DisposalVerdict::Dispose:          return "clearly beaten, handed back";
        case DisposalVerdict::RuleOff:          return "Clean Up Armor is off";
        case DisposalVerdict::NotArmor:         return "not wearable armor";
        case DisposalVerdict::Protected:        return "kept: Mending/Thorns/Protection";
        case DisposalVerdict::OutOfScope:       return "not taken this session";
        case DisposalVerdict::SlotEmpty:        return "that armor slot is empty";
        case DisposalVerdict::NotClearlyBeaten: return "not clearly beaten by worn armor";
    }
    return "unknown";
}

// The verdict for one candidate piece. `inScope` is supplied by the caller: it
// knows whether this piece arrived from the container this session.
//
// Nothing here asks which piece the equip path would wear: the comparison with
// the worn piece already answers it. A candidate that beats what is worn (or
// ties with it) is kept, which is exactly the piece the equip path would pick
// for that slot, so the disposal rule can never take away the set the module is
// in the middle of building.
inline DisposalVerdict judgeDisposal(
    const ArmorPiece& candidate,
    const std::array<ArmorPiece, kArmorSlotCount>& equipped,
    bool inScope,
    const Config& cfg) noexcept {
    if (!cfg.cleanUpArmor) return DisposalVerdict::RuleOff;
    if (!candidate.isWearableArmor()) return DisposalVerdict::NotArmor;
    if (cfg.keepEnchantedArmor && hasKeepWorthyEnchant(candidate)) {
        return DisposalVerdict::Protected;
    }
    if (cfg.keepAnyEnchanted && cfg.disposalScope == DisposalScope::AllSpare &&
        hasAnyEnchant(candidate)) {
        return DisposalVerdict::Protected;
    }
    if (cfg.disposalScope == DisposalScope::SessionLoot && !inScope) {
        return DisposalVerdict::OutOfScope;
    }

    const std::size_t slotIdx = static_cast<std::size_t>(candidate.slot);
    if (slotIdx >= kArmorSlotCount) return DisposalVerdict::NotArmor;

    const ArmorPiece& worn = equipped[slotIdx];
    // An empty armor slot means this piece is the best thing available for it;
    // it is about to be equipped, not thrown away.
    if (!worn.isWearableArmor()) return DisposalVerdict::SlotEmpty;

    const double threshold =
        cfg.disposalScope == DisposalScope::AllSpare ? 0.0 : kDisposalMarginScore;

    const double wornScore = scoreArmorPiece(worn, cfg);
    const double candScore = scoreArmorPiece(candidate, cfg);
    if (wornScore - candScore <= threshold) {
        return DisposalVerdict::NotClearlyBeaten;
    }
    return DisposalVerdict::Dispose;
}

struct DisposalAction {
    bool valid = false;
    int sourceInventorySlot = -1;
    DisposalVerdict verdict = DisposalVerdict::RuleOff;
    double wornScore = 0.0;
    double candidateScore = 0.0;
    std::string expectedRawNameId{};
    int expectedCount = 0;
    int expectedDamage = 0;
};

// Picks one piece to dispose of per call - the weakest loser first, so the
// worst junk goes first and a single failed transfer cannot stall the rest.
// `inScope[i]` tells whether inventory[i] is in scope for the SessionLoot rule.
//
// Equipping always wins: when `pendingEquip` is valid its source slot is left
// alone, so a piece is never given away in the same breath as being worn.
inline DisposalAction selectDisposalAction(
    const std::array<ArmorPiece, kArmorSlotCount>& equipped,
    const std::array<ArmorPiece, kTotalInventorySlots>& inventory,
    const std::array<bool, kTotalInventorySlots>& inScope,
    std::size_t scanLimit,
    const Config& cfg,
    const EquipAction& pendingEquip = {}) {
    DisposalAction best{};
    if (!cfg.cleanUpArmor) return best;

    const std::size_t limit = std::min(scanLimit, kTotalInventorySlots);
    double worstScore = 0.0;

    for (std::size_t invIdx = 0; invIdx < limit; ++invIdx) {
        if (pendingEquip.valid &&
            pendingEquip.sourceInventorySlot == static_cast<int>(invIdx)) {
            continue;
        }
        const ArmorPiece& candidate = inventory[invIdx];
        const DisposalVerdict verdict =
            judgeDisposal(candidate, equipped, inScope[invIdx], cfg);
        if (verdict != DisposalVerdict::Dispose) continue;

        const double candScore = scoreArmorPiece(candidate, cfg);
        if (!best.valid || candScore < worstScore - 1e-6) {
            worstScore = candScore;
            best.valid = true;
            best.sourceInventorySlot = static_cast<int>(invIdx);
            best.verdict = verdict;
            best.candidateScore = candScore;
            best.wornScore =
                scoreArmorPiece(equipped[static_cast<std::size_t>(candidate.slot)], cfg);
            best.expectedRawNameId = candidate.rawNameId;
            best.expectedDamage = candidate.damage;
        }
    }
    return best;
}

// Clean 2-tick hotbar equip state machine for server-safe MobEquipmentPacket sync:
//   - If the target armor is already in the active hotbar slot: UseItemNow immediately.
//   - Otherwise:
//       Tick N:   SelectSlot(targetHotbarSlot), remember returnSlot.
//                 Bedrock's LocalPlayer::normalTick naturally sends MobEquipmentPacket.
//       Tick N+1: Verify hotbar[targetHotbarSlot] still holds the armor and player didn't
//                 manually scroll away -> ExecuteUseItem + RestoreSlot(returnSlot).
enum class HotbarStepKind : std::uint8_t {
    None = 0,
    SelectSlot,
    UseItemNow,
    RestoreSlotOnly,
};

struct HotbarStep {
    HotbarStepKind kind = HotbarStepKind::None;
    int slotToSelect = -1;
    int slotToUse = -1;
    int slotToRestore = -1;
    ArmorSlot targetArmorSlot = ArmorSlot::None;
};

class HotbarEquipStateMachine {
public:
    bool isPending() const noexcept {
        return mPhase != Phase::Idle;
    }

    void reset() noexcept {
        mPhase = Phase::Idle;
        mTargetHotbarSlot = -1;
        mReturnHotbarSlot = -1;
        mTargetArmorSlot = ArmorSlot::None;
        mExpectedRawNameId.clear();
    }

    // Call if player opened a screen or started using an item while mid-swap.
    // Returns a RestoreSlotOnly step if we need to put the hotbar back.
    HotbarStep abortAndRestore(int currentSelectedSlot, bool restoreSlot) noexcept {
        HotbarStep step{};
        if (mPhase == Phase::WaitingSelectSync &&
            restoreSlot &&
            mReturnHotbarSlot >= 0 &&
            mReturnHotbarSlot < static_cast<int>(kHotbarSlotCount) &&
            currentSelectedSlot == mTargetHotbarSlot &&
            mReturnHotbarSlot != currentSelectedSlot) {
            step.kind = HotbarStepKind::RestoreSlotOnly;
            step.slotToRestore = mReturnHotbarSlot;
        }
        reset();
        return step;
    }

    // Advance one tick on the hotbar path.
    HotbarStep step(
        int currentSelectedSlot,
        const std::array<ArmorPiece, kTotalInventorySlots>& inventory,
        const EquipAction& plannedAction,
        bool restoreSlot) {
        HotbarStep out{};

        if (mPhase == Phase::WaitingSelectSync) {
            const int target = mTargetHotbarSlot;
            const int ret = mReturnHotbarSlot;
            const ArmorSlot armorSlot = mTargetArmorSlot;
            const std::string expectedName = mExpectedRawNameId;
            reset();

            // Respect manual user hotbar scroll: if user already switched away, do NOT override them.
            if (currentSelectedSlot != target ||
                target < 0 || target >= static_cast<int>(kHotbarSlotCount)) {
                return out;
            }

            // Confirm the expected armor item is still sitting in that hotbar slot.
            const ArmorPiece& cur = inventory[static_cast<std::size_t>(target)];
            if (!cur.isWearableArmor() || cur.slot != armorSlot || cur.rawNameId != expectedName) {
                if (restoreSlot && ret >= 0 && ret < static_cast<int>(kHotbarSlotCount) && ret != currentSelectedSlot) {
                    out.kind = HotbarStepKind::RestoreSlotOnly;
                    out.slotToRestore = ret;
                }
                return out;
            }

            out.kind = HotbarStepKind::UseItemNow;
            out.slotToUse = target;
            out.slotToRestore = (restoreSlot && ret >= 0 && ret < static_cast<int>(kHotbarSlotCount) && ret != target)
                ? ret
                : -1;
            out.targetArmorSlot = armorSlot;
            return out;
        }

        // Idle: start a new hotbar equip if plannedAction targets a valid hotbar slot.
        if (!plannedAction.valid ||
            plannedAction.sourceInventorySlot < 0 ||
            plannedAction.sourceInventorySlot >= static_cast<int>(kHotbarSlotCount)) {
            return out;
        }

        if (plannedAction.sourceInventorySlot == currentSelectedSlot) {
            out.kind = HotbarStepKind::UseItemNow;
            out.slotToUse = currentSelectedSlot;
            out.slotToRestore = -1;
            out.targetArmorSlot = plannedAction.targetArmorSlot;
            return out;
        }

        mPhase = Phase::WaitingSelectSync;
        mTargetHotbarSlot = plannedAction.sourceInventorySlot;
        mReturnHotbarSlot = (currentSelectedSlot >= 0 && currentSelectedSlot < static_cast<int>(kHotbarSlotCount))
            ? currentSelectedSlot
            : -1;
        mTargetArmorSlot = plannedAction.targetArmorSlot;
        mExpectedRawNameId = plannedAction.expectedRawNameId;

        out.kind = HotbarStepKind::SelectSlot;
        out.slotToSelect = mTargetHotbarSlot;
        out.targetArmorSlot = mTargetArmorSlot;
        return out;
    }

private:
    enum class Phase : std::uint8_t {
        Idle = 0,
        WaitingSelectSync,
    };

    Phase mPhase = Phase::Idle;
    int mTargetHotbarSlot = -1;
    int mReturnHotbarSlot = -1;
    ArmorSlot mTargetArmorSlot = ArmorSlot::None;
    std::string mExpectedRawNameId{};
};

} // namespace bedrocktools::autoarmor
