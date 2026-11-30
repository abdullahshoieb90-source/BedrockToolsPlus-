#pragma once

#include "immersiveportals_math.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace immersiveportals {

enum class BlockRenderKind : std::uint8_t {
    Air = 0,
    Portal = 1,
    Opaque = 2,
    Translucent = 3,
    Emissive = 4,
};

struct BlockVisual {
    BlockRenderKind kind = BlockRenderKind::Air;
    std::uint32_t rgb = 0x808080u;
    float alpha = 1.0f;
    float selfLight = 0.0f; // 0..1 extra emissive boost
    std::uint32_t topRgb = 0; // Optional +Y top-face color (0 = same as rgb)
};

// Strips the "minecraft:" prefix if present.
inline std::string_view stripNamespace(std::string_view fullName) noexcept {
    constexpr std::string_view kPrefix = "minecraft:";
    if (fullName.size() >= kPrefix.size() &&
        fullName.compare(0, kPrefix.size(), kPrefix) == 0) {
        return fullName.substr(kPrefix.size());
    }
    const std::size_t colon = fullName.find(':');
    if (colon != std::string_view::npos && colon + 1 < fullName.size()) {
        return fullName.substr(colon + 1);
    }
    return fullName;
}

inline bool containsAny(std::string_view hay, std::string_view needle) noexcept {
    return hay.find(needle) != std::string_view::npos;
}

inline std::uint32_t hashBlockFallbackColor(std::string_view name) noexcept {
    std::uint32_t h = 2166136261u;
    for (char c : name) {
        h ^= static_cast<std::uint8_t>(c);
        h *= 16777619u;
    }
    const std::uint32_t r = 75u + (h & 0x7Fu);
    const std::uint32_t g = 75u + ((h >> 8) & 0x7Fu);
    const std::uint32_t b = 75u + ((h >> 16) & 0x7Fu);
    return (r << 16) | (g << 8) | b;
}

// Classifies a Minecraft Bedrock block identifier into its visual material and
// authentic vanilla color.
inline BlockVisual classifyBlock(std::string_view fullName, std::uint8_t lightEmission = 0) noexcept {
    if (fullName.empty()) return {};
    const std::string_view id = stripNamespace(fullName);

    // Air & invisible barriers/structure blocks.
    if (id == "air" || id == "cave_air" || id == "void_air" ||
        id == "light_block" || id == "structure_void" || id == "barrier" ||
        containsAny(id, "light_block_")) {
        return {BlockRenderKind::Air, 0, 0.0f, 0.0f};
    }

    // Portal surface itself: treated separately so destination aperture stays transparent.
    if (id == "portal" || id == "end_portal" || id == "end_gateway") {
        return {BlockRenderKind::Portal, 0x7A2CE0u, 0.5f, 0.85f};
    }

    // Non-full air-like small decor we skip so portal view stays crisp and uncluttered.
    if (id == "short_grass" || id == "tall_grass" || id == "fern" || id == "large_fern" ||
        id == "deadbush" || id == "crimson_roots" || id == "warped_roots" ||
        id == "nether_sprouts" || id == "weeping_vines" || id == "twisting_vines" ||
        id == "vine" || id == "snow_layer" || id == "rail" || id == "golden_rail" ||
        id == "detector_rail" || id == "activator_rail" || id == "redstone_wire" ||
        id == "trip_wire" || id == "web" || id == "string" || id == "button" ||
        containsAny(id, "_button") || containsAny(id, "pressure_plate") ||
        containsAny(id, "flower") || id == "poppy" || id == "dandelion" ||
        id == "brown_mushroom" || id == "red_mushroom" ||
        id == "crimson_fungus" || id == "warped_fungus") {
        return {BlockRenderKind::Air, 0, 0.0f, 0.0f};
    }

    // Emissive / glowing blocks.
    if (id == "lava" || id == "flowing_lava") {
        return {BlockRenderKind::Emissive, 0xEA5A10u, 0.96f, 1.0f};
    }
    if (id == "fire") {
        return {BlockRenderKind::Emissive, 0xFF9C28u, 0.85f, 1.0f};
    }
    if (id == "soul_fire") {
        return {BlockRenderKind::Emissive, 0x3ADBF2u, 0.85f, 1.0f};
    }
    if (id == "glowstone") {
        return {BlockRenderKind::Emissive, 0xF2CE74u, 1.0f, 1.0f};
    }
    if (id == "shroomlight") {
        return {BlockRenderKind::Emissive, 0xF59F47u, 1.0f, 0.98f};
    }
    if (id == "magma") {
        return {BlockRenderKind::Emissive, 0x9C3D19u, 1.0f, 0.82f};
    }
    if (id == "sea_lantern") {
        return {BlockRenderKind::Emissive, 0xBCE3DCu, 1.0f, 1.0f};
    }
    if (id == "lantern" || id == "torch" || id == "campfire" || id == "lit_pumpkin" ||
        id == "jack_o_lantern" || id == "redstone_lamp" || id == "lit_redstone_lamp" ||
        id == "ochre_froglight" || id == "verdant_froglight" || id == "pearlescent_froglight") {
        return {BlockRenderKind::Emissive, 0xF7BE59u, 1.0f, 0.95f};
    }
    if (id == "soul_lantern" || id == "soul_torch" || id == "soul_campfire") {
        return {BlockRenderKind::Emissive, 0x4CE2F5u, 1.0f, 0.95f};
    }
    if (id == "crying_obsidian" || id == "respawn_anchor") {
        return {BlockRenderKind::Emissive, 0x381959u, 1.0f, 0.65f};
    }
    if (id == "beacon") {
        return {BlockRenderKind::Emissive, 0x7CEEE8u, 1.0f, 1.0f};
    }

    // Translucent liquids & glass & ice.
    if (id == "water" || id == "flowing_water") {
        return {BlockRenderKind::Translucent, 0x2F6FD1u, 0.68f, 0.0f};
    }
    if (id == "ice" || id == "frosted_ice") {
        return {BlockRenderKind::Translucent, 0x8CB8F5u, 0.72f, 0.0f};
    }
    if (id == "glass" || id == "glass_pane" || id == "tinted_glass") {
        return {BlockRenderKind::Translucent, 0xC8E0E8u, 0.35f, 0.0f};
    }
    if (containsAny(id, "stained_glass")) {
        return {BlockRenderKind::Translucent, 0x9CBAD8u, 0.48f, 0.0f};
    }
    if (id == "slime") {
        return {BlockRenderKind::Translucent, 0x6EC458u, 0.78f, 0.0f};
    }
    if (id == "honey_block") {
        return {BlockRenderKind::Translucent, 0xE8A028u, 0.80f, 0.0f};
    }

    // Nether terrain & structures.
    if (id == "netherrack") return {BlockRenderKind::Opaque, 0x6A2A2Au, 1.0f, 0.0f};
    if (id == "crimson_nylium") return {BlockRenderKind::Opaque, 0x6A2A2Au, 1.0f, 0.0f, 0x9C2128u};
    if (id == "warped_nylium") return {BlockRenderKind::Opaque, 0x6A2A2Au, 1.0f, 0.0f, 0x26897Eu};
    if (id == "nether_wart_block") return {BlockRenderKind::Opaque, 0x7B080Cu, 1.0f, 0.0f};
    if (id == "warped_wart_block") return {BlockRenderKind::Opaque, 0x167E86u, 1.0f, 0.0f};
    if (id == "soul_sand") return {BlockRenderKind::Opaque, 0x523E32u, 1.0f, 0.0f};
    if (id == "soul_soil") return {BlockRenderKind::Opaque, 0x4B392Eu, 1.0f, 0.0f};
    if (id == "basalt" || id == "polished_basalt" || id == "smooth_basalt") {
        return {BlockRenderKind::Opaque, 0x4F4E54u, 1.0f, 0.0f};
    }
    if (containsAny(id, "gilded_blackstone")) {
        return {BlockRenderKind::Opaque, 0x5B4A30u, 1.0f, 0.1f};
    }
    if (containsAny(id, "blackstone")) {
        return {BlockRenderKind::Opaque, 0x2B252Cu, 1.0f, 0.0f};
    }
    if (containsAny(id, "red_nether_brick")) {
        return {BlockRenderKind::Opaque, 0x4A080Bu, 1.0f, 0.0f};
    }
    if (containsAny(id, "nether_brick")) {
        return {BlockRenderKind::Opaque, 0x31181Du, 1.0f, 0.0f};
    }
    if (id == "quartz_ore" || id == "nether_quartz_ore") {
        return {BlockRenderKind::Opaque, 0x915753u, 1.0f, 0.0f};
    }
    if (id == "nether_gold_ore") {
        return {BlockRenderKind::Opaque, 0x8F4E2Bu, 1.0f, 0.05f};
    }
    if (id == "ancient_debris") {
        return {BlockRenderKind::Opaque, 0x624940u, 1.0f, 0.0f};
    }
    if (id == "bone_block") {
        return {BlockRenderKind::Opaque, 0xDDD8C5u, 1.0f, 0.0f};
    }
    if (containsAny(id, "crimson_")) {
        return {BlockRenderKind::Opaque, 0x6F2D49u, 1.0f, 0.0f};
    }
    if (containsAny(id, "warped_")) {
        return {BlockRenderKind::Opaque, 0x2B6F6Du, 1.0f, 0.0f};
    }
    if (id == "obsidian") return {BlockRenderKind::Opaque, 0x160E21u, 1.0f, 0.0f};
    if (id == "bedrock") return {BlockRenderKind::Opaque, 0x3D3D3Du, 1.0f, 0.0f};

    // Overworld terrain.
    if (id == "grass_block" || id == "grass") return {BlockRenderKind::Opaque, 0x7A5E42u, 1.0f, 0.0f, 0x5E9E3Bu};
    if (id == "podzol") return {BlockRenderKind::Opaque, 0x7E5B3Eu, 1.0f, 0.0f, 0x6A4E2Au};
    if (id == "mycelium") return {BlockRenderKind::Opaque, 0x7E5B3Eu, 1.0f, 0.0f, 0x726470u};
    if (id == "moss_block" || id == "moss_carpet") return {BlockRenderKind::Opaque, 0x5B7630u, 1.0f, 0.0f};
    if (id == "dirt" || id == "coarse_dirt" || id == "rooted_dirt" || id == "farmland" || id == "grass_path" || id == "dirt_with_roots") {
        return {BlockRenderKind::Opaque, 0x866043u, 1.0f, 0.0f};
    }
    if (id == "mud" || id == "packed_mud" || id == "mud_bricks") {
        return {BlockRenderKind::Opaque, 0x453E42u, 1.0f, 0.0f};
    }
    if (id == "sand" || id == "sandstone" || containsAny(id, "sandstone")) {
        if (containsAny(id, "red_sand")) return {BlockRenderKind::Opaque, 0xBA6325u, 1.0f, 0.0f};
        return {BlockRenderKind::Opaque, 0xDDD3A2u, 1.0f, 0.0f};
    }
    if (id == "red_sand") return {BlockRenderKind::Opaque, 0xBA6325u, 1.0f, 0.0f};
    if (id == "gravel") return {BlockRenderKind::Opaque, 0x837F7Eu, 1.0f, 0.0f};
    if (id == "clay") return {BlockRenderKind::Opaque, 0x9FA6B3u, 1.0f, 0.0f};
    if (id == "snow" || id == "powder_snow") return {BlockRenderKind::Opaque, 0xEFF7F8u, 1.0f, 0.0f};
    if (id == "packed_ice" || id == "blue_ice") return {BlockRenderKind::Opaque, 0x7DA8F0u, 1.0f, 0.0f};
    if (id == "stone" || id == "andesite" || id == "smooth_stone" || id == "tuff") {
        return {BlockRenderKind::Opaque, 0x7D7D7Du, 1.0f, 0.0f};
    }
    if (id == "granite" || id == "polished_granite") return {BlockRenderKind::Opaque, 0x9A6B59u, 1.0f, 0.0f};
    if (id == "diorite" || id == "polished_diorite" || id == "calcite") {
        return {BlockRenderKind::Opaque, 0xC8C8CCu, 1.0f, 0.0f};
    }
    if (containsAny(id, "deepslate")) return {BlockRenderKind::Opaque, 0x4B4B50u, 1.0f, 0.0f};
    if (containsAny(id, "cobblestone") || containsAny(id, "stonebrick") || containsAny(id, "stone_brick")) {
        if (containsAny(id, "mossy")) return {BlockRenderKind::Opaque, 0x6B7963u, 1.0f, 0.0f};
        return {BlockRenderKind::Opaque, 0x747474u, 1.0f, 0.0f};
    }
    if (containsAny(id, "brick")) return {BlockRenderKind::Opaque, 0x965A48u, 1.0f, 0.0f};

    // Ores & precious blocks.
    if (id == "gold_block" || id == "raw_gold_block") return {BlockRenderKind::Opaque, 0xF5D23Cu, 1.0f, 0.08f};
    if (id == "diamond_block") return {BlockRenderKind::Opaque, 0x5CE0DAu, 1.0f, 0.06f};
    if (id == "emerald_block") return {BlockRenderKind::Opaque, 0x2DCA5Eu, 1.0f, 0.06f};
    if (id == "iron_block") return {BlockRenderKind::Opaque, 0xD8D8D8u, 1.0f, 0.0f};
    if (id == "redstone_block") return {BlockRenderKind::Opaque, 0xC21D14u, 1.0f, 0.2f};
    if (id == "lapis_block") return {BlockRenderKind::Opaque, 0x20489Du, 1.0f, 0.0f};
    if (id == "netherite_block") return {BlockRenderKind::Opaque, 0x413B3Eu, 1.0f, 0.0f};
    if (containsAny(id, "copper")) return {BlockRenderKind::Opaque, 0xB8684Cu, 1.0f, 0.0f};
    if (containsAny(id, "amethyst")) return {BlockRenderKind::Opaque, 0x8F62C4u, 1.0f, 0.12f};
    if (containsAny(id, "quartz")) return {BlockRenderKind::Opaque, 0xEAE4DAu, 1.0f, 0.0f};
    if (containsAny(id, "diamond_ore")) return {BlockRenderKind::Opaque, 0x6BA6A8u, 1.0f, 0.05f};
    if (containsAny(id, "gold_ore")) return {BlockRenderKind::Opaque, 0x9D8D5Cu, 1.0f, 0.0f};
    if (containsAny(id, "iron_ore")) return {BlockRenderKind::Opaque, 0x8E8277u, 1.0f, 0.0f};
    if (containsAny(id, "coal_ore")) return {BlockRenderKind::Opaque, 0x595959u, 1.0f, 0.0f};
    if (containsAny(id, "redstone_ore")) return {BlockRenderKind::Opaque, 0x8E6060u, 1.0f, 0.1f};
    if (containsAny(id, "emerald_ore")) return {BlockRenderKind::Opaque, 0x629674u, 1.0f, 0.05f};
    if (containsAny(id, "lapis_ore")) return {BlockRenderKind::Opaque, 0x626F96u, 1.0f, 0.0f};

    // Trees, wood, foliage.
    if (containsAny(id, "leaves")) {
        if (containsAny(id, "cherry")) return {BlockRenderKind::Opaque, 0xE69DB8u, 1.0f, 0.0f};
        if (containsAny(id, "spruce")) return {BlockRenderKind::Opaque, 0x3B5E3Cu, 1.0f, 0.0f};
        if (containsAny(id, "birch")) return {BlockRenderKind::Opaque, 0x5E8244u, 1.0f, 0.0f};
        return {BlockRenderKind::Opaque, 0x457C2Eu, 1.0f, 0.0f};
    }
    if (containsAny(id, "birch_")) return {BlockRenderKind::Opaque, 0xC8B67Cu, 1.0f, 0.0f};
    if (containsAny(id, "spruce_") || containsAny(id, "dark_oak_")) return {BlockRenderKind::Opaque, 0x614428u, 1.0f, 0.0f};
    if (containsAny(id, "acacia_")) return {BlockRenderKind::Opaque, 0xA85B33u, 1.0f, 0.0f};
    if (containsAny(id, "cherry_")) return {BlockRenderKind::Opaque, 0xDFA8B0u, 1.0f, 0.0f};
    if (containsAny(id, "mangrove_")) return {BlockRenderKind::Opaque, 0x763932u, 1.0f, 0.0f};
    if (containsAny(id, "bamboo_")) return {BlockRenderKind::Opaque, 0xC4B04Au, 1.0f, 0.0f};
    if (containsAny(id, "log") || containsAny(id, "wood") || containsAny(id, "bark")) {
        return {BlockRenderKind::Opaque, 0x6D5435u, 1.0f, 0.0f};
    }
    if (containsAny(id, "planks") || containsAny(id, "oak_") || containsAny(id, "jungle_") ||
        id == "chest" || id == "barrel" || id == "crafting_table" || id == "bookshelf") {
        return {BlockRenderKind::Opaque, 0xA2824Eu, 1.0f, 0.0f};
    }

    // End / Prismarine / Building blocks.
    if (id == "end_stone" || containsAny(id, "end_bricks")) return {BlockRenderKind::Opaque, 0xDBD9A2u, 1.0f, 0.0f};
    if (containsAny(id, "purpur")) return {BlockRenderKind::Opaque, 0xA87BA8u, 1.0f, 0.0f};
    if (containsAny(id, "prismarine")) return {BlockRenderKind::Opaque, 0x5B9B8Eu, 1.0f, 0.0f};
    if (containsAny(id, "terracotta") || id == "hardened_clay") return {BlockRenderKind::Opaque, 0x9B5C45u, 1.0f, 0.0f};
    if (containsAny(id, "concrete") || containsAny(id, "wool")) {
        if (containsAny(id, "white")) return {BlockRenderKind::Opaque, 0xE2E5E6u, 1.0f, 0.0f};
        if (containsAny(id, "black")) return {BlockRenderKind::Opaque, 0x1D1E23u, 1.0f, 0.0f};
        if (containsAny(id, "red")) return {BlockRenderKind::Opaque, 0x9D2824u, 1.0f, 0.0f};
        if (containsAny(id, "blue") || containsAny(id, "cyan")) return {BlockRenderKind::Opaque, 0x2F549Cu, 1.0f, 0.0f};
        if (containsAny(id, "green") || containsAny(id, "lime")) return {BlockRenderKind::Opaque, 0x548E2Cu, 1.0f, 0.0f};
        if (containsAny(id, "yellow") || containsAny(id, "orange")) return {BlockRenderKind::Opaque, 0xE2A525u, 1.0f, 0.0f};
        if (containsAny(id, "purple") || containsAny(id, "magenta") || containsAny(id, "pink")) {
            return {BlockRenderKind::Opaque, 0x8E3AA4u, 1.0f, 0.0f};
        }
        return {BlockRenderKind::Opaque, 0xB8B8BCu, 1.0f, 0.0f};
    }

    // Fallback: deterministic readable color + respect block light emission.
    const float glow = lightEmission > 0 ? std::clamp(static_cast<float>(lightEmission) / 15.0f, 0.0f, 1.0f) : 0.0f;
    return {
        glow >= 0.6f ? BlockRenderKind::Emissive : BlockRenderKind::Opaque,
        hashBlockFallbackColor(id),
        1.0f,
        glow,
    };
}

struct PortalQuad {
    // 4 vertices in virtual source-world space.
    std::array<Vec3f, 4> verts{};
    // Face center and outward unit normal in virtual source-world space.
    Vec3f center{};
    Vec3f normal{};
    std::uint32_t rgb = 0xFFFFFFu;
    float alpha = 1.0f;
    float depthBehindPortal = 0.0f;
    bool translucent = false;
};

struct VoxelCell {
    BlockRenderKind kind = BlockRenderKind::Air;
    std::uint32_t rgb = 0;
    float alpha = 1.0f;
    float light = 0.75f; // 0..1 effective brightness
    std::uint32_t topRgb = 0; // Optional +Y top-face color (0 = same as rgb)
};

// Compact 8-byte representation used to cache real 3D world terrain around
// visited portals across dimension transitions (so portals remain live 3D
// windows even after Bedrock unloads the opposite dimension's chunks).
struct PackedVoxelCell {
    std::uint32_t sideAndKind = 0; // [31:24]=kind, [23:0]=rgb
    std::uint32_t topAndLight = 0; // [31:28]=alpha4, [27:24]=light4, [23:0]=topRgb

    static PackedVoxelCell pack(const VoxelCell& c) noexcept {
        const auto k = static_cast<std::uint32_t>(c.kind) & 0xFFu;
        const auto a4 = static_cast<std::uint32_t>(
            std::clamp(c.alpha, 0.0f, 1.0f) * 15.0f + 0.5f) & 0xFu;
        const auto l4 = static_cast<std::uint32_t>(
            std::clamp(c.light, 0.0f, 1.0f) * 15.0f + 0.5f) & 0xFu;
        return {
            (k << 24) | (c.rgb & 0xFFFFFFu),
            (a4 << 28) | (l4 << 24) | (c.topRgb & 0xFFFFFFu),
        };
    }

    VoxelCell unpack() const noexcept {
        VoxelCell c{};
        c.kind = static_cast<BlockRenderKind>((sideAndKind >> 24) & 0xFFu);
        c.rgb = sideAndKind & 0xFFFFFFu;
        c.topRgb = topAndLight & 0xFFFFFFu;
        c.light = static_cast<float>((topAndLight >> 24) & 0xFu) / 15.0f;
        c.alpha = static_cast<float>((topAndLight >> 28) & 0xFu) / 15.0f;
        return c;
    }
};

inline float defaultSkyLight(int dimId, bool skyExposed) noexcept {
    if (dimId == kDimensionNether) return skyExposed ? 0.72f : 0.62f;
    if (dimId == kDimensionEnd) return 0.68f;
    return skyExposed ? 0.94f : 0.56f;
}

struct CapturedPortalVolume {
    int dimension = kDimensionOverworld;
    PortalFrame frame{};
    int originX = 0;
    int originY = 0;
    int originZ = 0;
    int sizeX = 0;
    int sizeY = 0;
    int sizeZ = 0;
    int nonAirBlocks = 0;
    std::vector<PackedVoxelCell> cells;

    bool valid() const noexcept {
        return sizeX > 0 && sizeY > 0 && sizeZ > 0 && !cells.empty() && nonAirBlocks > 0;
    }

    bool containsWorld(int wx, int wy, int wz) const noexcept {
        return wx >= originX && wx < originX + sizeX &&
               wy >= originY && wy < originY + sizeY &&
               wz >= originZ && wz < originZ + sizeZ;
    }

    VoxelCell sampleWorld(int wx, int wy, int wz, float defaultAirLight) const noexcept {
        if (!containsWorld(wx, wy, wz)) {
            VoxelCell empty{};
            empty.kind = BlockRenderKind::Air;
            empty.light = defaultAirLight;
            return empty;
        }
        const std::size_t idx =
            (static_cast<std::size_t>(wy - originY) * static_cast<std::size_t>(sizeZ) +
             static_cast<std::size_t>(wz - originZ)) *
                static_cast<std::size_t>(sizeX) +
            static_cast<std::size_t>(wx - originX);
        return cells[idx].unpack();
    }

    template <typename SampleFn>
    static CapturedPortalVolume capture(int dimId,
                                        const PortalFrame& portalFrame,
                                        int radiusXZ,
                                        int downY,
                                        int upY,
                                        SampleFn&& sampleFn) {
        CapturedPortalVolume vol{};
        vol.dimension = dimId;
        vol.frame = portalFrame;
        const Vec3f anchor = portalFrame.floorAnchor();
        const int cx = static_cast<int>(std::floor(anchor.x));
        const int cy = portalFrame.minY;
        const int cz = static_cast<int>(std::floor(anchor.z));

        const int rx = std::clamp(radiusXZ, 6, 18);
        const int dyDown = std::clamp(downY, 3, 10);
        const int dyUp = std::clamp(upY, 6, 16);

        vol.originX = cx - rx;
        vol.originY = cy - dyDown;
        vol.originZ = cz - rx;
        vol.sizeX = rx * 2 + 1;
        vol.sizeY = dyDown + dyUp + 1;
        vol.sizeZ = rx * 2 + 1;

        const std::size_t total =
            static_cast<std::size_t>(vol.sizeX) * vol.sizeY * vol.sizeZ;
        std::vector<VoxelCell> raw(total);
        auto cellIdx = [&](int dx, int dy, int dz) noexcept -> std::size_t {
            return (static_cast<std::size_t>(dy) * static_cast<std::size_t>(vol.sizeZ) +
                    static_cast<std::size_t>(dz)) *
                       static_cast<std::size_t>(vol.sizeX) +
                   static_cast<std::size_t>(dx);
        };

        bool needsAutoLight = false;
        std::size_t idx = 0;
        for (int dy = 0; dy < vol.sizeY; ++dy) {
            const int wy = vol.originY + dy;
            for (int dz = 0; dz < vol.sizeZ; ++dz) {
                const int wz = vol.originZ + dz;
                for (int dx = 0; dx < vol.sizeX; ++dx) {
                    const int wx = vol.originX + dx;
                    const VoxelCell c = sampleFn(wx, wy, wz);
                    if (c.kind == BlockRenderKind::Opaque ||
                        c.kind == BlockRenderKind::Emissive ||
                        c.kind == BlockRenderKind::Translucent) {
                        ++vol.nonAirBlocks;
                    }
                    if (c.light < 0.0f) needsAutoLight = true;
                    raw[idx++] = c;
                }
            }
        }

        // Pure-C++ voxel lighting (sky exposure + nearby emissive glow) when
        // the sampler leaves `light < 0.0f` — avoids calling engine lighting
        // APIs on the server thread while keeping outdoor/cave/lava contrast!
        if (needsAutoLight) {
            for (int dz = 0; dz < vol.sizeZ; ++dz) {
                for (int dx = 0; dx < vol.sizeX; ++dx) {
                    bool skyOpen = true;
                    for (int dy = vol.sizeY - 1; dy >= 0; --dy) {
                        VoxelCell& c = raw[cellIdx(dx, dy, dz)];
                        if (c.kind == BlockRenderKind::Opaque || c.kind == BlockRenderKind::Emissive) {
                            skyOpen = false;
                        } else if (c.light < 0.0f) {
                            c.light = defaultSkyLight(dimId, skyOpen);
                        }
                    }
                }
            }
            for (int dy = 0; dy < vol.sizeY; ++dy) {
                for (int dz = 0; dz < vol.sizeZ; ++dz) {
                    for (int dx = 0; dx < vol.sizeX; ++dx) {
                        if (raw[cellIdx(dx, dy, dz)].kind != BlockRenderKind::Emissive) continue;
                        for (int oy = -2; oy <= 2; ++oy) {
                            const int ny = dy + oy;
                            if (ny < 0 || ny >= vol.sizeY) continue;
                            for (int oz = -2; oz <= 2; ++oz) {
                                const int nz = dz + oz;
                                if (nz < 0 || nz >= vol.sizeZ) continue;
                                for (int ox = -2; ox <= 2; ++ox) {
                                    const int nx = dx + ox;
                                    if (nx < 0 || nx >= vol.sizeX) continue;
                                    const int dist = std::abs(ox) + std::abs(oy) + std::abs(oz);
                                    if (dist == 0 || dist > 2) continue;
                                    VoxelCell& nb = raw[cellIdx(nx, ny, nz)];
                                    if (nb.kind == BlockRenderKind::Air ||
                                        nb.kind == BlockRenderKind::Portal ||
                                        nb.kind == BlockRenderKind::Translucent) {
                                        const float glow = 1.0f - static_cast<float>(dist) * 0.14f;
                                        if (glow > nb.light) nb.light = glow;
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }

        vol.cells.resize(total);
        for (std::size_t i = 0; i < total; ++i) {
            vol.cells[i] = PackedVoxelCell::pack(raw[i]);
        }
        return vol;
    }
};

inline bool isOpaqueCell(const VoxelCell& c) noexcept {
    return c.kind == BlockRenderKind::Opaque || c.kind == BlockRenderKind::Emissive;
}

inline bool isVisibleCell(const VoxelCell& c) noexcept {
    return c.kind == BlockRenderKind::Opaque ||
           c.kind == BlockRenderKind::Emissive ||
           c.kind == BlockRenderKind::Translucent;
}

inline std::uint32_t packRgb(float r, float g, float b) noexcept {
    const auto cr = static_cast<std::uint32_t>(std::clamp(r, 0.0f, 1.0f) * 255.0f + 0.5f);
    const auto cg = static_cast<std::uint32_t>(std::clamp(g, 0.0f, 1.0f) * 255.0f + 0.5f);
    const auto cb = static_cast<std::uint32_t>(std::clamp(b, 0.0f, 1.0f) * 255.0f + 0.5f);
    return (cr << 16) | (cg << 8) | cb;
}

inline std::uint32_t shadeAndFogColor(std::uint32_t baseRgb,
                                      float shadeFactor,
                                      std::uint32_t fogRgb,
                                      float fogFactor) noexcept {
    const float br = static_cast<float>((baseRgb >> 16) & 0xFFu) / 255.0f * shadeFactor;
    const float bg = static_cast<float>((baseRgb >> 8) & 0xFFu) / 255.0f * shadeFactor;
    const float bb = static_cast<float>(baseRgb & 0xFFu) / 255.0f * shadeFactor;

    const float fr = static_cast<float>((fogRgb >> 16) & 0xFFu) / 255.0f;
    const float fg = static_cast<float>((fogRgb >> 8) & 0xFFu) / 255.0f;
    const float fb = static_cast<float>(fogRgb & 0xFFu) / 255.0f;

    const float f = std::clamp(fogFactor, 0.0f, 1.0f);
    const float inv = 1.0f - f;
    return packRgb(br * inv + fr * f, bg * inv + fg * f, bb * inv + fb * f);
}

// Deterministic +-4.5% luminance variation per block coordinate so flat walls
// read cleanly as distinct Minecraft blocks.
inline float blockMicroVariation(int x, int y, int z) noexcept {
    std::uint32_t h = static_cast<std::uint32_t>(x) * 374761393u +
                      static_cast<std::uint32_t>(y) * 668265263u +
                      static_cast<std::uint32_t>(z) * 2147483647u;
    h = (h ^ (h >> 13)) * 1274126177u;
    h ^= (h >> 16);
    const float t = static_cast<float>(h & 0xFFu) / 255.0f; // 0..1
    return 0.955f + t * 0.09f;
}

inline std::uint32_t dimensionFogColor(int destDim) noexcept {
    if (destDim == kDimensionNether) return 0x360A0Bu;    // Deep Nether crimson mist
    if (destDim == kDimensionEnd) return 0x160D24u;       // Void purple mist
    return 0x9EC4F2u;                                     // Overworld daylight sky haze
}

struct MeshSettings {
    int renderDepth = 16;       // 6..28 blocks behind destination portal
    int halfWidth = 9;          // blocks left/right of destination portal center
    int halfHeight = 7;         // blocks above/below destination portal center
    bool fogBlending = true;
    bool ambientOcclusion = true;
    std::size_t maxQuads = 2400;
};

struct MeshedSideResult {
    std::vector<PortalQuad> quads;
    int nonAirBlocks = 0;
};

// Samples and meshes one side of the destination world behind `dstFrame` and
// transforms every visible face into virtual source-world space behind
// `srcFrame` for viewing side `side` (+1 or -1).
//
// `sampleFn(int wx, int wy, int wz) -> VoxelCell` reads one destination block.
template <typename SampleFn>
inline MeshedSideResult meshDestinationSide(
    const PortalFrame& srcFrame,
    const PortalFrame& dstFrame,
    int destDimension,
    int side,
    const MeshSettings& settings,
    SampleFn&& sampleFn) {
    MeshedSideResult result{};
    const int depth = std::clamp(settings.renderDepth, 4, 32);
    const int halfW = std::clamp(settings.halfWidth + srcFrame.width() / 2, 4, 16);
    const int halfH = std::clamp(settings.halfHeight + srcFrame.height() / 2, 4, 14);

    // Local destination portal integer basis:
    //   uStep: along horizontal aperture axis
    //   vStep: +Y
    //   dStep: INTO the destination world (behind destination portal = -dstN)
    const PortalTransform xform = PortalTransform::make(srcFrame, dstFrame, side);
    const int uDirX = static_cast<int>(std::lround(xform.dstU.x));
    const int uDirZ = static_cast<int>(std::lround(xform.dstU.z));
    const int dDirX = static_cast<int>(std::lround(-xform.dstN.x));
    const int dDirZ = static_cast<int>(std::lround(-xform.dstN.z));

    const int originX = static_cast<int>(std::floor(dstFrame.floorAnchor().x));
    const int originY = dstFrame.minY;
    const int originZ = static_cast<int>(std::floor(dstFrame.floorAnchor().z));

    // Grid bounds in local (iu, iv, id) coordinates:
    //   iu in [-halfW, +halfW]
    //   iv in [-halfH, +halfH + srcFrame.height()]
    //   id in [0, depth]  (id = 0 is the destination portal plane itself)
    const int uMin = -halfW;
    const int uMax = halfW;
    const int vMin = -std::max(3, halfH - 2);
    const int vMax = halfH + srcFrame.height();
    const int dMin = 0;
    const int dMax = depth;

    const int sizeU = uMax - uMin + 1;
    const int sizeV = vMax - vMin + 1;
    const int sizeD = dMax - dMin + 1;

    // Pad by 1 on all sides so neighbor face-culling & AO queries never go OOB.
    const int padU = sizeU + 2;
    const int padV = sizeV + 2;
    const int padD = sizeD + 2;
    std::vector<VoxelCell> grid(static_cast<std::size_t>(padU) * padV * padD);

    auto gridIndex = [&](int iu, int iv, int id) noexcept -> std::size_t {
        const int gu = iu - uMin + 1;
        const int gv = iv - vMin + 1;
        const int gd = id - dMin + 1;
        return (static_cast<std::size_t>(gd) * padV + static_cast<std::size_t>(gv)) * padU +
               static_cast<std::size_t>(gu);
    };

    auto localToWorld = [&](int iu, int iv, int id, int& wx, int& wy, int& wz) noexcept {
        wx = originX + iu * uDirX + id * dDirX;
        wy = originY + iv;
        wz = originZ + iu * uDirZ + id * dDirZ;
    };

    // Sample only within an expanding frustum-like pyramid so we don't waste
    // time reading blocks far outside the portal's field of view!
    const int portalHalfW = std::max(1, (srcFrame.width() + 1) / 2);
    const int portalH = std::max(2, srcFrame.height());

    bool needsAutoLight = false;
    for (int id = dMin - 1; id <= dMax + 1; ++id) {
        const int maxSpreadU = std::min(halfW + 1, portalHalfW + 2 + (std::max(0, id) * 3) / 4);
        const int minSpreadV = std::max(vMin - 1, -2 - (std::max(0, id) * 2) / 3);
        const int maxSpreadV = std::min(vMax + 1, portalH + 2 + (std::max(0, id) * 2) / 3);

        for (int iv = minSpreadV; iv <= maxSpreadV; ++iv) {
            for (int iu = -maxSpreadU; iu <= maxSpreadU; ++iu) {
                int wx = 0, wy = 0, wz = 0;
                localToWorld(iu, iv, id, wx, wy, wz);
                VoxelCell cell = sampleFn(wx, wy, wz);

                // Keep the destination portal aperture blocks themselves clear
                // so the player sees straight through the destination frame.
                if (id == 0 && cell.kind == BlockRenderKind::Portal) {
                    cell.kind = BlockRenderKind::Air;
                }

                if (cell.light < 0.0f) needsAutoLight = true;

                if (id >= dMin && id <= dMax && iv >= vMin && iv <= vMax &&
                    iu >= uMin && iu <= uMax && isVisibleCell(cell)) {
                    ++result.nonAirBlocks;
                }
                grid[gridIndex(iu, iv, id)] = cell;
            }
        }
    }

    if (result.nonAirBlocks == 0) return result;

    if (needsAutoLight) {
        // 1. Column sky-exposure check (top-down along +V).
        for (int id = dMin - 1; id <= dMax + 1; ++id) {
            const int maxSpreadU = std::min(halfW + 1, portalHalfW + 2 + (std::max(0, id) * 3) / 4);
            const int minSpreadV = std::max(vMin - 1, -2 - (std::max(0, id) * 2) / 3);
            const int maxSpreadV = std::min(vMax + 1, portalH + 2 + (std::max(0, id) * 2) / 3);
            for (int iu = -maxSpreadU; iu <= maxSpreadU; ++iu) {
                bool skyOpen = true;
                for (int iv = maxSpreadV; iv >= minSpreadV; --iv) {
                    VoxelCell& cell = grid[gridIndex(iu, iv, id)];
                    if (isOpaqueCell(cell)) {
                        skyOpen = false;
                    } else if (cell.light < 0.0f) {
                        cell.light = defaultSkyLight(destDimension, skyOpen);
                    }
                }
            }
        }
        // 2. Local emissive light radius around lava, glowstone, torches, etc.
        for (int id = dMin - 1; id <= dMax + 1; ++id) {
            const int maxSpreadU = std::min(halfW + 1, portalHalfW + 2 + (std::max(0, id) * 3) / 4);
            const int minSpreadV = std::max(vMin - 1, -2 - (std::max(0, id) * 2) / 3);
            const int maxSpreadV = std::min(vMax + 1, portalH + 2 + (std::max(0, id) * 2) / 3);
            for (int iv = minSpreadV; iv <= maxSpreadV; ++iv) {
                for (int iu = -maxSpreadU; iu <= maxSpreadU; ++iu) {
                    if (grid[gridIndex(iu, iv, id)].kind != BlockRenderKind::Emissive) continue;
                    for (int od = -2; od <= 2; ++od) {
                        const int nd = id + od;
                        if (nd < dMin - 1 || nd > dMax + 1) continue;
                        for (int ov = -2; ov <= 2; ++ov) {
                            const int nv = iv + ov;
                            if (nv < vMin - 1 || nv > vMax + 1) continue;
                            for (int ou = -2; ou <= 2; ++ou) {
                                const int nu = iu + ou;
                                if (nu < uMin - 1 || nu > uMax + 1) continue;
                                const int dist = std::abs(ou) + std::abs(ov) + std::abs(od);
                                if (dist == 0 || dist > 2) continue;
                                VoxelCell& nb = grid[gridIndex(nu, nv, nd)];
                                if (!isOpaqueCell(nb)) {
                                    const float glow = 1.0f - static_cast<float>(dist) * 0.14f;
                                    if (glow > nb.light) nb.light = glow;
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    // 6 cardinal world faces (matching Minecraft standard face directions).
    struct FaceDef {
        int nx, ny, nz;
        float shade;
        std::array<Vec3f, 4> corners;
    };
    static constexpr std::array<FaceDef, 6> kFaces{{
        // +Y (Up)
        {0, 1, 0, 1.00f, {{{0, 1, 0}, {0, 1, 1}, {1, 1, 1}, {1, 1, 0}}}},
        // -Y (Down)
        {0, -1, 0, 0.54f, {{{0, 0, 0}, {1, 0, 0}, {1, 0, 1}, {0, 0, 1}}}},
        // +Z (South)
        {0, 0, 1, 0.84f, {{{0, 0, 1}, {1, 0, 1}, {1, 1, 1}, {0, 1, 1}}}},
        // -Z (North)
        {0, 0, -1, 0.84f, {{{1, 0, 0}, {0, 0, 0}, {0, 1, 0}, {1, 1, 0}}}},
        // +X (East)
        {1, 0, 0, 0.70f, {{{1, 0, 1}, {1, 0, 0}, {1, 1, 0}, {1, 1, 1}}}},
        // -X (West)
        {-1, 0, 0, 0.70f, {{{0, 0, 0}, {0, 0, 1}, {0, 1, 1}, {0, 1, 0}}}},
    }};

    const std::uint32_t fogRgb = dimensionFogColor(destDimension);
    const float invDepth = 1.0f / static_cast<float>(std::max(1, depth));
    result.quads.reserve(std::min<std::size_t>(settings.maxQuads, 1024));

    // Iterate front-to-back in depth so if `maxQuads` is ever reached on huge
    // dense caverns, the closest most-visible blocks always take priority!
    for (int id = dMin; id <= dMax && result.quads.size() < settings.maxQuads; ++id) {
        const int maxSpreadU = std::min(halfW, portalHalfW + 1 + (id * 3) / 4);
        const int minSpreadV = std::max(vMin, -1 - (id * 2) / 3);
        const int maxSpreadV = std::min(vMax, portalH + 1 + (id * 2) / 3);

        for (int iv = minSpreadV; iv <= maxSpreadV && result.quads.size() < settings.maxQuads; ++iv) {
            for (int iu = -maxSpreadU; iu <= maxSpreadU && result.quads.size() < settings.maxQuads; ++iu) {
                const VoxelCell& cell = grid[gridIndex(iu, iv, id)];
                if (!isVisibleCell(cell)) continue;

                int wx = 0, wy = 0, wz = 0;
                localToWorld(iu, iv, id, wx, wy, wz);
                const float micro = blockMicroVariation(wx, wy, wz);

                for (const auto& f : kFaces) {
                    // Skip the back-most face facing straight away from the
                    // portal opening (can never be seen through the aperture!).
                    const int localDn = f.nx * dDirX + f.nz * dDirZ;
                    if (localDn > 0) continue; // Faces deeper away from portal!

                    // Neighbor cell in local grid coordinates.
                    const int localDu = f.nx * uDirX + f.nz * uDirZ;
                    const int localDv = f.ny;
                    const VoxelCell& neighbor = grid[gridIndex(iu + localDu, iv + localDv, id + localDn)];

                    // Cull hidden interior faces.
                    if (isOpaqueCell(neighbor)) continue;
                    if (cell.kind == BlockRenderKind::Translucent &&
                        neighbor.kind == BlockRenderKind::Translucent) {
                        continue;
                    }

                    // Simple 4-neighbor voxel AO around the neighbor air voxel.
                    float ao = 1.0f;
                    if (settings.ambientOcclusion && cell.kind != BlockRenderKind::Emissive) {
                        int occluders = 0;
                        const int nu = iu + localDu;
                        const int nv = iv + localDv;
                        const int nd = id + localDn;
                        if (localDv == 0) {
                            if (isOpaqueCell(grid[gridIndex(nu, nv + 1, nd)])) ++occluders;
                            if (isOpaqueCell(grid[gridIndex(nu, nv - 1, nd)])) ++occluders;
                        }
                        if (localDu == 0) {
                            if (isOpaqueCell(grid[gridIndex(nu + 1, nv, nd)])) ++occluders;
                            if (isOpaqueCell(grid[gridIndex(nu - 1, nv, nd)])) ++occluders;
                        }
                        if (localDn == 0) {
                            if (isOpaqueCell(grid[gridIndex(nu, nv, nd + 1)])) ++occluders;
                            if (isOpaqueCell(grid[gridIndex(nu, nv, nd - 1)])) ++occluders;
                        }
                        ao = std::clamp(1.0f - static_cast<float>(occluders) * 0.095f, 0.62f, 1.0f);
                    }

                    // Effective brightness comes from the adjacent open/translucent
                    // space the face looks into (solid blocks hold light 0 in Bedrock).
                    const float minAmbient = (destDimension == kDimensionNether) ? 0.42f : 0.32f;
                    const float envLight = std::clamp(neighbor.light, 0.0f, 1.0f);
                    const float lightVal = (cell.kind == BlockRenderKind::Emissive)
                        ? 1.12f
                        : std::clamp(minAmbient + (1.0f - minAmbient) * envLight, minAmbient, 1.0f);

                    const float shade = std::clamp(f.shade * ao * lightVal * micro, 0.12f, 1.15f);

                    // Transform face corners from destination world space into
                    // virtual source world space.
                    PortalQuad q{};
                    Vec3f sum{0.0f, 0.0f, 0.0f};
                    for (std::size_t k = 0; k < 4; ++k) {
                        const Vec3f pDst{
                            static_cast<float>(wx) + f.corners[k].x,
                            static_cast<float>(wy) + f.corners[k].y,
                            static_cast<float>(wz) + f.corners[k].z,
                        };
                        const Vec3f pSrc = xform.destPointToVirtualSource(pDst);
                        q.verts[k] = pSrc;
                        sum = sum + pSrc;
                    }
                    q.center = sum * 0.25f;
                    q.normal = xform.destNormalToVirtualSource({
                        static_cast<float>(f.nx),
                        static_cast<float>(f.ny),
                        static_cast<float>(f.nz),
                    });

                    const float depthRatio = std::clamp(static_cast<float>(id) * invDepth, 0.0f, 1.0f);
                    const float fogAmount = settings.fogBlending
                        ? (depthRatio * depthRatio * 0.78f)
                        : 0.0f;

                    const std::uint32_t faceBaseRgb =
                        (f.ny > 0 && cell.topRgb != 0) ? cell.topRgb : cell.rgb;
                    q.rgb = shadeAndFogColor(faceBaseRgb, shade, fogRgb, fogAmount);
                    q.alpha = cell.alpha;
                    q.depthBehindPortal = static_cast<float>(id) + 0.5f;
                    q.translucent = (cell.kind == BlockRenderKind::Translucent);

                    result.quads.push_back(q);
                    if (result.quads.size() >= settings.maxQuads) break;
                }
            }
        }
    }

    return result;
}

inline std::uint32_t lerpRgb(std::uint32_t a, std::uint32_t b, float t) noexcept {
    const float u = std::clamp(t, 0.0f, 1.0f);
    const float inv = 1.0f - u;
    const float ar = static_cast<float>((a >> 16) & 0xFFu) / 255.0f;
    const float ag = static_cast<float>((a >> 8) & 0xFFu) / 255.0f;
    const float ab = static_cast<float>(a & 0xFFu) / 255.0f;
    const float br = static_cast<float>((b >> 16) & 0xFFu) / 255.0f;
    const float bg = static_cast<float>((b >> 8) & 0xFFu) / 255.0f;
    const float bb = static_cast<float>(b & 0xFFu) / 255.0f;
    return packRgb(ar * inv + br * u, ag * inv + bg * u, ab * inv + bb * u);
}

// Generates a smooth 16-band 3D perspective-parallax atmospheric vista behind a
// portal (Nether crimson cavern + molten lava horizon glow, or Overworld smooth
// sky gradient + sunlit horizon mist). Rendered behind real 3D blocks and also
// serves as an atmospheric vista when distant terrain hasn't been visited yet.
inline std::vector<PortalQuad> buildDimensionBackdropQuads(
    const PortalFrame& srcFrame,
    int destDimension,
    int side,
    float backdropDepth) {
    std::vector<PortalQuad> quads;
    const Vec3f n = srcFrame.normalForSide(side);
    const Vec3f u = srcFrame.rightForSide(side);
    const Vec3f v{0.0f, 1.0f, 0.0f};
    const Vec3f base = srcFrame.center() - n * std::max(6.0f, backdropDepth);

    // Wide enough to fill the entire portal frustum at any viewing angle.
    const float spanU = std::max(28.0f, backdropDepth * 2.4f);

    struct Stop {
        float y;
        std::uint32_t rgb;
    };

    std::array<Stop, 6> stops{};
    if (destDimension == kDimensionNether) {
        stops = {{
            {-32.0f, 0x7A1E09u}, // Deep molten underglow
            {-6.0f,  0xB83910u}, // Bright lava-sea horizon
            {-1.5f,  0x6E1B12u}, // Warm ember haze
            { 2.5f,  0x3E0E10u}, // Mid crimson fog
            { 9.0f,  0x280709u}, // Upper cavern mist
            {32.0f,  0x190406u}, // Nether ceiling gloom
        }};
    } else if (destDimension == kDimensionEnd) {
        stops = {{
            {-32.0f, 0x07040Eu},
            {-5.0f,  0x130A20u},
            { 0.0f,  0x1F1034u},
            { 4.0f,  0x190D2Au},
            {11.0f,  0x0E0718u},
            {32.0f,  0x06030Cu},
        }};
    } else {
        // Overworld smooth daylight sky + warm horizon haze + distant meadow.
        stops = {{
            {-32.0f, 0x4E7843u}, // Distant meadow foliage
            {-2.2f,  0x6D9468u}, // Meadow horizon mist
            { 0.2f,  0xB8D8F8u}, // Sunlit horizon glow
            { 3.0f,  0x9BC7F7u}, // Lower sky blue
            { 9.0f,  0x78AEF2u}, // Mid sky blue
            {32.0f,  0x548EE6u}, // Zenith sky blue
        }};
    }

    // Subdivide into 16 smooth perspective bands (dense near the horizon!).
    static constexpr std::array<float, 17> kEdges{{
        -32.0f, -12.0f, -6.0f, -3.5f, -2.0f, -1.0f, -0.2f, 0.4f, 1.1f,
         1.9f,   2.8f,  4.0f,  5.6f,  7.8f, 11.0f, 18.0f, 32.0f,
    }};

    auto sampleStops = [&](float yMid) noexcept -> std::uint32_t {
        if (yMid <= stops.front().y) return stops.front().rgb;
        if (yMid >= stops.back().y) return stops.back().rgb;
        for (std::size_t i = 0; i + 1 < stops.size(); ++i) {
            if (yMid >= stops[i].y && yMid <= stops[i + 1].y) {
                const float span = stops[i + 1].y - stops[i].y;
                const float t = span > 1e-4f ? (yMid - stops[i].y) / span : 0.0f;
                return lerpRgb(stops[i].rgb, stops[i + 1].rgb, t);
            }
        }
        return stops.back().rgb;
    };

    quads.reserve(16);
    for (std::size_t i = 0; i + 1 < kEdges.size(); ++i) {
        const float y0 = kEdges[i];
        const float y1 = kEdges[i + 1];
        const float yMid = 0.5f * (y0 + y1);
        PortalQuad q{};
        q.verts = {{
            base - u * spanU + v * y0,
            base + u * spanU + v * y0,
            base + u * spanU + v * y1,
            base - u * spanU + v * y1,
        }};
        q.center = base + v * yMid;
        q.normal = n; // Faces straight toward the camera!
        q.rgb = sampleStops(yMid);
        q.alpha = 1.0f;
        q.depthBehindPortal = backdropDepth + 4.0f;
        q.translucent = false;
        quads.push_back(q);
    }
    return quads;
}

} // namespace immersiveportals
