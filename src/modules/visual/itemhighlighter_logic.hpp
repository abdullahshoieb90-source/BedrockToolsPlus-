#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace bedrocktools::itemhighlighter {

inline constexpr std::size_t HotbarSlotCount = 9;
inline constexpr std::size_t MainInventorySlotCount = 27;
inline constexpr std::size_t TotalInventorySlots = HotbarSlotCount + MainInventorySlotCount; // 36

enum IconPosition : int {
    IconUpperLeft = 0,
    IconUpperRight = 1,
    IconLowerLeft = 2,
    IconLowerRight = 3,
    IconPositionCount = 4,
};

struct Config {
    bool clearOnClose = true;
    bool clearOnHover = true;
    bool clearOnSelect = true;
    bool showOnHotbar = true;
    bool useItemNameColor = false;
    int iconPosition = IconUpperLeft;
};

inline int safeIconPosition(int value) noexcept {
    return (value >= 0 && value < IconPositionCount) ? value : IconUpperLeft;
}

inline int iconPositionIndex(std::string_view value, int fallback = IconUpperLeft) noexcept {
    // Radio configs may arrive either as a single option ("Upper Left") or as a
    // full comma-delimited radio string ("Upper Left,Upper Left,...").
    const std::size_t comma = value.find(',');
    const std::string_view token = comma == std::string_view::npos ? value : value.substr(0, comma);
    if (token == "Upper Left" || token == "UpperLeft" || token == "0") return IconUpperLeft;
    if (token == "Upper Right" || token == "UpperRight" || token == "1") return IconUpperRight;
    if (token == "Lower Left" || token == "LowerLeft" || token == "2") return IconLowerLeft;
    if (token == "Lower Right" || token == "LowerRight" || token == "3") return IconLowerRight;
    return safeIconPosition(fallback);
}

inline std::string iconPositionRadioValue(int pos) {
    // LeviLauncher ConfigType::Radio encodes "<selectedIndex>,<opt0>,<opt1>,...".
    return std::to_string(safeIconPosition(pos)) + ",Upper Left,Upper Right,Lower Left,Lower Right";
}

// ---------------------------------------------------------------------------
// Player inventory collection mapping (Classic UI + Pocket UI)
// ---------------------------------------------------------------------------
enum class CollectionKind : std::uint8_t {
    Unknown = 0,
    Hotbar,
    Inventory,
    Combined,
};

inline CollectionKind classifyCollection(std::string_view collectionName) noexcept {
    if (collectionName == "hotbar_items") return CollectionKind::Hotbar;
    if (collectionName == "inventory_items") return CollectionKind::Inventory;
    if (collectionName == "combined_hotbar_and_inventory_items") return CollectionKind::Combined;
    return CollectionKind::Unknown;
}

// Returns true for UI collections that only exist inside an open inventory or
// container screen (Survival/Creative inventory, chests, crafting, furnaces,
// armor/offhand slots inside inventory, etc.) and never on the normal HUD.
inline bool isContainerOnlyCollection(std::string_view collectionName) noexcept {
    if (collectionName.empty()) return false;
    if (collectionName == "hotbar_items" || collectionName == "offhand_items") return false;
    return true;
}

// Tracks whether an inventory/container screen is open (or just interacted with /
// closed) using both controller hooks and UI render passes so subclasses that
// skip ContainerScreenController::onOpen (such as InventoryScreenController)
// never misclassify manual item moves as newly picked-up items.
inline constexpr std::uint64_t kContainerUiTimeoutMs = 250ULL;
inline constexpr std::uint64_t kContainerEditGraceMs = 450ULL;
inline constexpr int kHudOnlyFramesBeforeUiClose = 6;

class ContainerActivityState {
public:
    void reset() noexcept {
        mControllerOpen = false;
        mUiOpen = false;
        mLastUiMs = 0;
        mLastInteractionMs = 0;
        mLastCloseMs = 0;
        mHudOnlyFrames = 0;
    }

    void onControllerObserved(std::uint64_t nowMs) noexcept {
        mControllerOpen = true;
        mLastInteractionMs = nowMs;
        mHudOnlyFrames = 0;
    }

    bool onControllerClosed(std::uint64_t nowMs) noexcept {
        const bool wasOpen = mControllerOpen || mUiOpen;
        mControllerOpen = false;
        mUiOpen = false;
        mLastUiMs = 0;
        mHudOnlyFrames = 0;
        mLastCloseMs = nowMs;
        return wasOpen;
    }

    void onContainerUiFrame(std::uint64_t nowMs) noexcept {
        mUiOpen = true;
        mLastUiMs = nowMs;
        mHudOnlyFrames = 0;
    }

    void onContainerInteraction(std::uint64_t nowMs) noexcept {
        mLastInteractionMs = nowMs;
        mHudOnlyFrames = 0;
    }

    // Invoked when the HUD hotbar finishes rendering with no container
    // collections on that context. While a container screen is open, HUD and
    // container frames alternate (hud -> container -> hud), so mHudOnlyFrames
    // resets to 0 every frame even across lag spikes. Once a container UI that
    // WAS rendering disappears for >= kHudOnlyFramesBeforeUiClose consecutive
    // HUD-only frames and > kContainerUiTimeoutMs, we know the screen closed
    // even if a subclass bypassed ContainerScreenControllerDtor. When mUiOpen
    // was never set (e.g. controller-only detection), mControllerOpen stays
    // open until onControllerClosed() so pausing mid-move never expires it.
    bool onHudOnlyFrame(std::uint64_t nowMs) noexcept {
        if (!mUiOpen) return false;
        ++mHudOnlyFrames;
        const bool uiTimedOut = nowMs >= mLastUiMs && (nowMs - mLastUiMs) > kContainerUiTimeoutMs;
        if (mHudOnlyFrames >= kHudOnlyFramesBeforeUiClose && uiTimedOut) {
            mUiOpen = false;
            mControllerOpen = false;
            mLastUiMs = 0;
            mHudOnlyFrames = 0;
            mLastCloseMs = nowMs;
            return true;
        }
        return false;
    }

    bool isOpen(std::uint64_t nowMs) const noexcept {
        if (mControllerOpen) return true;
        if (mUiOpen && nowMs >= mLastUiMs && (nowMs - mLastUiMs) <= kContainerUiTimeoutMs) {
            return true;
        }
        return false;
    }

    bool shouldSuppressNewMarks(std::uint64_t nowMs) const noexcept {
        if (isOpen(nowMs)) return true;
        if (mLastInteractionMs != 0 && nowMs >= mLastInteractionMs &&
            (nowMs - mLastInteractionMs) <= kContainerEditGraceMs) {
            return true;
        }
        if (mLastCloseMs != 0 && nowMs >= mLastCloseMs &&
            (nowMs - mLastCloseMs) <= kContainerEditGraceMs) {
            return true;
        }
        return false;
    }

private:
    bool mControllerOpen = false;
    bool mUiOpen = false;
    std::uint64_t mLastUiMs = 0;
    std::uint64_t mLastInteractionMs = 0;
    std::uint64_t mLastCloseMs = 0;
    int mHudOnlyFrames = 0;
};

// Maps a Bedrock UI collection name + index into the canonical 0..35 player
// inventory slot index (0..8 hotbar, 9..35 main inventory), or -1 if the
// collection does not belong to the player's 36 inventory slots.
inline int mapCollectionSlot(std::string_view collectionName, int collectionIndex) noexcept {
    if (collectionIndex < 0) return -1;
    switch (classifyCollection(collectionName)) {
        case CollectionKind::Hotbar:
            return collectionIndex < static_cast<int>(HotbarSlotCount) ? collectionIndex : -1;
        case CollectionKind::Inventory:
            return collectionIndex < static_cast<int>(MainInventorySlotCount)
                ? static_cast<int>(HotbarSlotCount) + collectionIndex
                : -1;
        case CollectionKind::Combined:
            return collectionIndex < static_cast<int>(TotalInventorySlots) ? collectionIndex : -1;
        case CollectionKind::Unknown:
        default:
            return -1;
    }
}

// ---------------------------------------------------------------------------
// 36-slot new-item tracker
// ---------------------------------------------------------------------------
struct SlotSnapshot {
    std::uintptr_t itemPtr = 0;
    std::uint8_t count = 0;
    bool valid = false;
};

class InventoryMarkTracker {
public:
    void reset() noexcept {
        mBaselineInitialized = false;
        mMarked.fill(false);
        mPrevious.fill({});
        mLastSelectedHotbarSlot = -1;
    }

    void clearAll() noexcept {
        mMarked.fill(false);
    }

    void clearSlot(int slot) noexcept {
        if (slot >= 0 && slot < static_cast<int>(TotalInventorySlots)) {
            mMarked[static_cast<std::size_t>(slot)] = false;
        }
    }

    bool isMarked(int slot) const noexcept {
        if (slot < 0 || slot >= static_cast<int>(TotalInventorySlots)) return false;
        return mMarked[static_cast<std::size_t>(slot)];
    }

    std::size_t markedCount() const noexcept {
        std::size_t total = 0;
        for (bool m : mMarked) {
            if (m) ++total;
        }
        return total;
    }

    bool anyMarked() const noexcept {
        for (bool m : mMarked) {
            if (m) return true;
        }
        return false;
    }

    bool initialized() const noexcept {
        return mBaselineInitialized;
    }

    std::array<bool, TotalInventorySlots> markedSnapshot() const noexcept {
        return mMarked;
    }

    // Updates marks from a fresh 36-slot inventory snapshot.
    void onTick(
        const std::array<SlotSnapshot, TotalInventorySlots>& current,
        int selectedHotbarSlot,
        bool inContainer,
        const Config& cfg) noexcept {
        const int safeSelected = (selectedHotbarSlot >= 0 && selectedHotbarSlot < static_cast<int>(HotbarSlotCount))
            ? selectedHotbarSlot
            : -1;

        if (!mBaselineInitialized) {
            mPrevious = current;
            mMarked.fill(false);
            mLastSelectedHotbarSlot = safeSelected;
            mBaselineInitialized = true;
            return;
        }

        if (!inContainer) {
            for (std::size_t i = 0; i < TotalInventorySlots; ++i) {
                const auto& cur = current[i];
                const auto& prev = mPrevious[i];
                if (!cur.valid) {
                    mMarked[i] = false;
                } else if (!prev.valid || cur.itemPtr != prev.itemPtr || cur.count > prev.count) {
                    mMarked[i] = true;
                }
            }
            if (cfg.clearOnSelect && safeSelected >= 0) {
                mMarked[static_cast<std::size_t>(safeSelected)] = false;
            }
        } else {
            // While an inventory/container screen is open, never create marks
            // from manual rearranging or creative picking — only clear marks
            // whose item disappeared or was swapped out.
            for (std::size_t i = 0; i < TotalInventorySlots; ++i) {
                const auto& cur = current[i];
                const auto& prev = mPrevious[i];
                if (!cur.valid || (prev.valid && cur.itemPtr != prev.itemPtr)) {
                    mMarked[i] = false;
                }
            }
            if (cfg.clearOnSelect && safeSelected >= 0 && safeSelected != mLastSelectedHotbarSlot) {
                mMarked[static_cast<std::size_t>(safeSelected)] = false;
            }
        }

        mPrevious = current;
        mLastSelectedHotbarSlot = safeSelected;
    }

    void onSlotClicked(std::string_view collectionName, int collectionIndex) noexcept {
        const int slot = mapCollectionSlot(collectionName, collectionIndex);
        if (slot >= 0) clearSlot(slot);
    }

    void onSlotHovered(std::string_view collectionName, int collectionIndex, const Config& cfg) noexcept {
        if (!cfg.clearOnHover) return;
        const int slot = mapCollectionSlot(collectionName, collectionIndex);
        if (slot >= 0) clearSlot(slot);
    }

    void onContainerClosed(const Config& cfg) noexcept {
        if (cfg.clearOnClose) {
            clearAll();
        }
    }

private:
    bool mBaselineInitialized = false;
    int mLastSelectedHotbarSlot = -1;
    std::array<bool, TotalInventorySlots> mMarked{};
    std::array<SlotSnapshot, TotalInventorySlots> mPrevious{};
};

// ---------------------------------------------------------------------------
// Exact AHilyard/Highlighter animated star sprite (newitemmarks.png 8x8 tile)
// ---------------------------------------------------------------------------
// Pixel layout decoded verbatim from AHilyard/Highlighter's
// textures/gui/newitemmarks.png (16x16):
//   y=2:             (3,2)
//   y=3:  (1,3) (2,3)(3,3) (4,3) (5,3)
//   y=4:        (2,4)(3,4) (4,4)
//   y=5:        (2,5)      (4,5)
struct StarSpan {
    std::uint8_t px;
    std::uint8_t py;
    std::uint8_t pw;
    std::uint32_t goldRgb;
    std::uint8_t grayscaleShade; // 0..255 from right 8x8 tile
};

inline constexpr std::array<StarSpan, 10> kStarSpans{{
    {3, 2, 1, 0xFFEE55u, 255},
    {1, 3, 1, 0xFFEE55u, 255},
    {2, 3, 2, 0xFFCC22u, 216}, // merged (2,3) and (3,3)
    {4, 3, 1, 0xF2A90Cu, 191},
    {5, 3, 1, 0xFFCC22u, 216},
    {2, 4, 1, 0xFFCC22u, 216},
    {3, 4, 1, 0xF2A90Cu, 191},
    {4, 4, 1, 0xE08300u, 168},
    {2, 5, 1, 0xF2A90Cu, 191},
    {4, 5, 1, 0xF2A90Cu, 191},
}};

struct StarRect {
    float x0 = 0.0f;
    float y0 = 0.0f;
    float x1 = 0.0f;
    float y1 = 0.0f;
    float r = 1.0f;
    float g = 1.0f;
    float b = 1.0f;
};

// Smooth 2-second vertical bobbing matching Highlighter.java:
//   timeOffset = |((millis % 2000) / 1000.0f) - 1.0f|
//   eased = smooth ease-in-out in [0, 1]
inline float bobOffsetNormalized(std::uint64_t timeMs) noexcept {
    const float phase = static_cast<float>(timeMs % 2000ULL) / 1000.0f;
    const float t = std::clamp(std::fabs(phase - 1.0f), 0.0f, 1.0f);
    // Cubic Hermite smoothstep (0 at endpoints, 0 slope at reversal peaks).
    return t * t * (3.0f - 2.0f * t);
}

inline std::array<StarRect, kStarSpans.size()> buildStarRects(
    float slotX,
    float slotY,
    float slotW,
    float slotH,
    int iconPosition,
    std::uint64_t timeMs,
    bool useItemNameColor,
    std::uint32_t itemRgb) noexcept {
    std::array<StarRect, kStarSpans.size()> out{};
    const float iconSize = std::max(1.0f, std::min(slotW, slotH));
    const float pxScale = iconSize / 16.0f;
    const float originX = slotX + (slotW - iconSize) * 0.5f;
    const float originY = slotY + (slotH - iconSize) * 0.5f;

    float cornerX = originX;
    float cornerY = originY;
    switch (safeIconPosition(iconPosition)) {
        case IconUpperRight:
            cornerX += 8.0f * pxScale;
            break;
        case IconLowerLeft:
            cornerY += 8.0f * pxScale;
            break;
        case IconLowerRight:
            cornerX += 8.0f * pxScale;
            cornerY += 8.0f * pxScale;
            break;
        case IconUpperLeft:
        default:
            break;
    }

    const float bobY = -bobOffsetNormalized(timeMs) * pxScale;
    const float tintR = static_cast<float>((itemRgb >> 16) & 0xFFu) / 255.0f;
    const float tintG = static_cast<float>((itemRgb >> 8) & 0xFFu) / 255.0f;
    const float tintB = static_cast<float>(itemRgb & 0xFFu) / 255.0f;

    for (std::size_t i = 0; i < kStarSpans.size(); ++i) {
        const auto& span = kStarSpans[i];
        StarRect rect{};
        rect.x0 = cornerX + static_cast<float>(span.px) * pxScale;
        rect.y0 = cornerY + static_cast<float>(span.py) * pxScale + bobY;
        rect.x1 = rect.x0 + static_cast<float>(span.pw) * pxScale;
        rect.y1 = rect.y0 + pxScale;
        if (useItemNameColor) {
            const float shade = static_cast<float>(span.grayscaleShade) / 255.0f;
            rect.r = tintR * shade;
            rect.g = tintG * shade;
            rect.b = tintB * shade;
        } else {
            rect.r = static_cast<float>((span.goldRgb >> 16) & 0xFFu) / 255.0f;
            rect.g = static_cast<float>((span.goldRgb >> 8) & 0xFFu) / 255.0f;
            rect.b = static_cast<float>(span.goldRgb & 0xFFu) / 255.0f;
        }
        out[i] = rect;
    }
    return out;
}

// ---------------------------------------------------------------------------
// Item name / rarity color (for useItemNameColor)
// ---------------------------------------------------------------------------
enum class ItemRarity : std::uint8_t {
    Common = 0,   // White  #FFFFFF (§f)
    Uncommon = 1, // Yellow #FFFF55 (§e)
    Rare = 2,     // Aqua   #55FFFF (§b)
    Epic = 3,     // Light Purple #FF55FF (§d)
};

inline bool minecraftFormatCodeRgb(char code, std::uint32_t& outRgb) noexcept {
    switch (code) {
        case '0': outRgb = 0x000000u; return true;
        case '1': outRgb = 0x0000AAu; return true;
        case '2': outRgb = 0x00AA00u; return true;
        case '3': outRgb = 0x00AAAAu; return true;
        case '4': outRgb = 0xAA0000u; return true;
        case '5': outRgb = 0xAA00AAu; return true;
        case '6': outRgb = 0xFFAA00u; return true;
        case '7': outRgb = 0xAAAAAAu; return true;
        case '8': outRgb = 0x555555u; return true;
        case '9': outRgb = 0x5555FFu; return true;
        case 'a': case 'A': outRgb = 0x55FF55u; return true;
        case 'b': case 'B': outRgb = 0x55FFFFu; return true;
        case 'c': case 'C': outRgb = 0xFF5555u; return true;
        case 'd': case 'D': outRgb = 0xFF55FFu; return true;
        case 'e': case 'E': outRgb = 0xFFFF55u; return true;
        case 'f': case 'F': outRgb = 0xFFFFFFu; return true;
        case 'g': case 'G': outRgb = 0xDDD605u; return true; // Bedrock Minecoin Gold
        default: return false;
    }
}

// Extracts the first leading §<color> formatting code from a UTF-8 Minecraft
// display string (e.g. "§cExcalibur" or "§l§6King Sword"). Returns false when
// no leading color code precedes visible text.
inline bool parseLeadingMinecraftColor(std::string_view text, std::uint32_t& outRgb) noexcept {
    std::size_t i = 0;
    while (i < text.size()) {
        // UTF-8 section sign U+00A7 = 0xC2 0xA7
        if (i + 2 < text.size() &&
            static_cast<unsigned char>(text[i]) == 0xC2u &&
            static_cast<unsigned char>(text[i + 1]) == 0xA7u) {
            const char code = text[i + 2];
            if (minecraftFormatCodeRgb(code, outRgb)) return true;
            // Style-only code (§k/§l/§m/§n/§o/§r) — keep scanning leading prefix.
            i += 3;
            continue;
        }
        // Single-byte Latin-1 section sign fallback (0xA7)
        if (i + 1 < text.size() && static_cast<unsigned char>(text[i]) == 0xA7u) {
            const char code = text[i + 1];
            if (minecraftFormatCodeRgb(code, outRgb)) return true;
            i += 2;
            continue;
        }
        if (text[i] == ' ') {
            ++i;
            continue;
        }
        break;
    }
    return false;
}

inline ItemRarity vanillaItemRarity(std::string_view rawNameId) noexcept {
    if (rawNameId.rfind("minecraft:", 0) == 0) {
        rawNameId.remove_prefix(10);
    }
    if (rawNameId.empty()) return ItemRarity::Common;

    // Epic items (§d #FF55FF)
    if (rawNameId == "dragon_egg" ||
        rawNameId == "elytra" ||
        rawNameId == "heavy_core" ||
        rawNameId == "mace" ||
        rawNameId == "enchanted_golden_apple" ||
        rawNameId == "appleEnchanted" ||
        rawNameId == "command_block" ||
        rawNameId == "chain_command_block" ||
        rawNameId == "repeating_command_block" ||
        rawNameId == "command_block_minecart" ||
        rawNameId == "barrier" ||
        rawNameId == "structure_block" ||
        rawNameId == "jigsaw" ||
        rawNameId == "debug_stick" ||
        rawNameId == "silence_armor_trim_smithing_template" ||
        rawNameId == "music_disc_creator" ||
        rawNameId == "music_disc_otherside" ||
        rawNameId == "music_disc_pigstep" ||
        rawNameId == "music_disc_5" ||
        rawNameId == "music_disc_relic" ||
        rawNameId == "music_disc_precipice" ||
        rawNameId.rfind("light_block", 0) == 0) {
        return ItemRarity::Epic;
    }

    // Rare items (§b #55FFFF)
    if (rawNameId == "beacon" ||
        rawNameId == "conduit" ||
        rawNameId == "end_crystal" ||
        rawNameId == "golden_apple" ||
        rawNameId == "trident" ||
        rawNameId == "nether_star" ||
        rawNameId == "heart_of_the_sea" ||
        rawNameId == "totem_of_undying" ||
        rawNameId == "ominous_bottle" ||
        rawNameId == "ominous_trial_key" ||
        rawNameId == "spire_armor_trim_smithing_template" ||
        rawNameId == "ward_armor_trim_smithing_template" ||
        rawNameId == "eye_armor_trim_smithing_template" ||
        rawNameId == "vex_armor_trim_smithing_template" ||
        rawNameId == "flow_armor_trim_smithing_template" ||
        rawNameId == "bolt_armor_trim_smithing_template" ||
        rawNameId == "wither_skeleton_skull" ||
        rawNameId == "dragon_head" ||
        rawNameId == "piglin_head" ||
        rawNameId == "creeper_head" ||
        rawNameId == "zombie_head" ||
        rawNameId == "skeleton_skull" ||
        rawNameId == "player_head" ||
        rawNameId == "skull" ||
        rawNameId.rfind("music_disc_", 0) == 0) {
        return ItemRarity::Rare;
    }

    // Uncommon items (§e #FFFF55)
    if (rawNameId == "experience_bottle" ||
        rawNameId == "dragon_breath" ||
        rawNameId == "enchanted_book" ||
        rawNameId == "netherite_upgrade_smithing_template" ||
        rawNameId == "goat_horn" ||
        rawNameId == "recovery_compass" ||
        rawNameId == "disc_fragment_5" ||
        rawNameId == "echo_shard" ||
        rawNameId == "sniffer_egg" ||
        rawNameId == "breeze_rod" ||
        rawNameId == "wind_charge" ||
        rawNameId == "trial_key" ||
        rawNameId == "spawner" ||
        rawNameId == "mob_spawner" ||
        rawNameId == "vault" ||
        rawNameId == "trial_spawner" ||
        rawNameId == "creeper_banner_pattern" ||
        rawNameId == "skull_banner_pattern" ||
        rawNameId == "mojang_banner_pattern" ||
        rawNameId == "globe_banner_pattern" ||
        rawNameId == "piglin_banner_pattern" ||
        rawNameId == "flow_banner_pattern" ||
        rawNameId == "guster_banner_pattern" ||
        rawNameId.rfind("chainmail_", 0) == 0 ||
        rawNameId.ends_with("_armor_trim_smithing_template") ||
        rawNameId.ends_with("_pottery_sherd") ||
        rawNameId.ends_with("_banner_pattern")) {
        return ItemRarity::Uncommon;
    }

    return ItemRarity::Common;
}

inline std::uint32_t rarityColorRgb(ItemRarity rarity) noexcept {
    switch (rarity) {
        case ItemRarity::Uncommon: return 0xFFFF55u;
        case ItemRarity::Rare:     return 0x55FFFFu;
        case ItemRarity::Epic:     return 0xFF55FFu;
        case ItemRarity::Common:
        default:                   return 0xFFFFFFu;
    }
}

inline std::uint32_t itemNameColorRgb(
    std::string_view rawNameId,
    bool enchanted,
    std::string_view customDisplayName = {}) noexcept {
    std::uint32_t customRgb = 0;
    if (!customDisplayName.empty() && parseLeadingMinecraftColor(customDisplayName, customRgb)) {
        return customRgb;
    }
    ItemRarity rarity = vanillaItemRarity(rawNameId);
    if (enchanted) {
        if (rarity == ItemRarity::Common || rarity == ItemRarity::Uncommon) {
            rarity = ItemRarity::Rare;
        } else if (rarity == ItemRarity::Rare) {
            rarity = ItemRarity::Epic;
        }
    }
    return rarityColorRgb(rarity);
}

// ---------------------------------------------------------------------------
// Hotbar & container slot geometry helpers (3-tier resolver)
// ---------------------------------------------------------------------------
struct UiRect {
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;

    bool valid() const noexcept {
        return std::isfinite(x) && std::isfinite(y) &&
               std::isfinite(w) && std::isfinite(h) &&
               w >= 4.0f && h >= 4.0f;
    }

    bool contains(float px, float py) const noexcept {
        return valid() && px >= x && px <= (x + w) && py >= y && py <= (y + h);
    }
};

// Projects an item icon rect onto the 9-slot HUD hotbar bounds captured from
// HotBarSlotsRenderer::render. Returns 0..8 if the item lies inside the hotbar,
// or -1 otherwise.
inline int resolveHotbarSlotFromBounds(const UiRect& hotbar, const UiRect& itemRect) noexcept {
    if (!hotbar.valid() || !itemRect.valid() || hotbar.w < 36.0f) return -1;
    const float cx = itemRect.x + itemRect.w * 0.5f;
    const float cy = itemRect.y + itemRect.h * 0.5f;
    const float padY = std::max(4.0f, hotbar.h * 0.35f);
    if (cx < hotbar.x - 2.0f || cx > hotbar.x + hotbar.w + 2.0f) return -1;
    if (cy < hotbar.y - padY || cy > hotbar.y + hotbar.h + padY) return -1;
    const float stride = hotbar.w / static_cast<float>(HotbarSlotCount);
    const int idx = static_cast<int>(std::floor((cx - hotbar.x) / stride));
    return std::clamp(idx, 0, static_cast<int>(HotbarSlotCount) - 1);
}

// Computes the vanilla 16/20-inset icon rect for HUD hotbar slot `slot` (0..8)
// directly from HotBarSlotsRenderer's bounding box.
inline UiRect hotbarSlotIconRect(const UiRect& hotbar, int slot) noexcept {
    if (!hotbar.valid() || slot < 0 || slot >= static_cast<int>(HotbarSlotCount)) return {};
    const float stride = hotbar.w / static_cast<float>(HotbarSlotCount);
    const float iconSize = std::min(stride, hotbar.h) * (16.0f / 20.0f);
    const float insetX = (stride - iconSize) * 0.5f;
    const float insetY = (hotbar.h - iconSize) * 0.5f;
    return UiRect{
        hotbar.x + static_cast<float>(slot) * stride + insetX,
        hotbar.y + insetY,
        iconSize,
        iconSize,
    };
}

// Fallback slot resolver for container screens when an InventoryItemRenderer
// control carries `#collection_name` ("hotbar_items" / "inventory_items" /
// "combined_hotbar_and_inventory_items") without `#collection_index` on its own
// PropertyBag. Uses unique (itemPtr, count) matches first, then grid alignment
// relative to already-matched slots.
struct UnresolvedSlotCandidate {
    UiRect rect{};
    CollectionKind collection = CollectionKind::Unknown;
    std::uintptr_t itemPtr = 0;
    std::uint8_t count = 0;
    int resolvedSlot = -1;
};

inline void resolveCollectionFallbackSlots(
    std::vector<UnresolvedSlotCandidate>& candidates,
    const std::array<SlotSnapshot, TotalInventorySlots>& inventory) noexcept {
    std::array<bool, TotalInventorySlots> claimed{};
    for (const auto& c : candidates) {
        if (c.resolvedSlot >= 0 && c.resolvedSlot < static_cast<int>(TotalInventorySlots)) {
            claimed[static_cast<std::size_t>(c.resolvedSlot)] = true;
        }
    }

    auto slotRangeFor = [](CollectionKind kind, int& lo, int& hi) noexcept {
        switch (kind) {
            case CollectionKind::Hotbar:
                lo = 0; hi = static_cast<int>(HotbarSlotCount); return true;
            case CollectionKind::Inventory:
                lo = static_cast<int>(HotbarSlotCount); hi = static_cast<int>(TotalInventorySlots); return true;
            case CollectionKind::Combined:
                lo = 0; hi = static_cast<int>(TotalInventorySlots); return true;
            default:
                lo = 0; hi = 0; return false;
        }
    };

    // Pass 1: unique (itemPtr, count) match within the collection's slot range.
    for (auto& c : candidates) {
        if (c.resolvedSlot >= 0 || c.itemPtr == 0) continue;
        int lo = 0, hi = 0;
        if (!slotRangeFor(c.collection, lo, hi)) continue;
        int match = -1;
        int matchCount = 0;
        for (int s = lo; s < hi; ++s) {
            const auto& inv = inventory[static_cast<std::size_t>(s)];
            if (claimed[static_cast<std::size_t>(s)] || !inv.valid) continue;
            if (inv.itemPtr == c.itemPtr && (c.count == 0 || inv.count == c.count)) {
                match = s;
                ++matchCount;
            }
        }
        if (matchCount == 1) {
            c.resolvedSlot = match;
            claimed[static_cast<std::size_t>(match)] = true;
        }
    }

    // Pass 2: grid projection per collection using any already-resolved anchor
    // (or left-to-right, top-to-bottom ordering across matching inventory slots).
    for (CollectionKind kind : {CollectionKind::Hotbar, CollectionKind::Inventory, CollectionKind::Combined}) {
        int lo = 0, hi = 0;
        slotRangeFor(kind, lo, hi);

        // Estimate 9-column stride from the first candidate's icon width
        // (vanilla Bedrock slot stride is 18px for a 16px icon -> 1.125x).
        float iconW = 0.0f;
        int anchorIdx = -1;
        for (std::size_t i = 0; i < candidates.size(); ++i) {
            if (candidates[i].collection != kind || !candidates[i].rect.valid()) continue;
            if (iconW <= 0.0f) iconW = candidates[i].rect.w;
            if (anchorIdx < 0 && candidates[i].resolvedSlot >= lo && candidates[i].resolvedSlot < hi) {
                anchorIdx = static_cast<int>(i);
            }
        }
        if (iconW <= 0.0f) continue;

        const float stride = iconW * (18.0f / 16.0f);
        if (anchorIdx >= 0) {
            const auto& anchor = candidates[static_cast<std::size_t>(anchorIdx)];
            const int anchorRel = anchor.resolvedSlot - lo;
            const int anchorCol = anchorRel % 9;
            const int anchorRow = anchorRel / 9;
            const float gridOriginX = anchor.rect.x - static_cast<float>(anchorCol) * stride;
            const float gridOriginY = anchor.rect.y - static_cast<float>(anchorRow) * stride;

            for (auto& c : candidates) {
                if (c.collection != kind || c.resolvedSlot >= 0 || !c.rect.valid()) continue;
                const int col = static_cast<int>(std::lround((c.rect.x - gridOriginX) / stride));
                const int row = static_cast<int>(std::lround((c.rect.y - gridOriginY) / stride));
                if (col < 0 || col >= 9 || row < 0) continue;
                const int slot = lo + row * 9 + col;
                if (slot >= lo && slot < hi && !claimed[static_cast<std::size_t>(slot)]) {
                    const auto& inv = inventory[static_cast<std::size_t>(slot)];
                    if (inv.valid && (c.itemPtr == 0 || inv.itemPtr == c.itemPtr)) {
                        c.resolvedSlot = slot;
                        claimed[static_cast<std::size_t>(slot)] = true;
                    }
                }
            }
        }

        // Pass 3: deterministic visual reading-order fallback (top-to-bottom,
        // left-to-right) matched against remaining unclaimed slots of the same item.
        std::vector<std::size_t> remaining;
        for (std::size_t i = 0; i < candidates.size(); ++i) {
            if (candidates[i].collection == kind && candidates[i].resolvedSlot < 0 && candidates[i].rect.valid()) {
                remaining.push_back(i);
            }
        }
        if (remaining.empty()) continue;

        const float rowTol = iconW * 0.5f;
        std::sort(remaining.begin(), remaining.end(), [&](std::size_t a, std::size_t b) {
            const auto& ra = candidates[a].rect;
            const auto& rb = candidates[b].rect;
            if (std::fabs(ra.y - rb.y) > rowTol) return ra.y < rb.y;
            return ra.x < rb.x;
        });

        for (std::size_t idx : remaining) {
            auto& c = candidates[idx];
            if (c.itemPtr == 0) continue;
            for (int s = lo; s < hi; ++s) {
                if (claimed[static_cast<std::size_t>(s)]) continue;
                const auto& inv = inventory[static_cast<std::size_t>(s)];
                if (inv.valid && inv.itemPtr == c.itemPtr && (c.count == 0 || inv.count == c.count)) {
                    c.resolvedSlot = s;
                    claimed[static_cast<std::size_t>(s)] = true;
                    break;
                }
            }
        }
    }
}

} // namespace bedrocktools::itemhighlighter
