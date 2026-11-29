#pragma once

#include "blockoutline_geometry.hpp"
#include "thick_lines.hpp"

#include <bedrocktools/sdk/Types.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Pure physics, collision, item-classification, and overlay-geometry helpers
// for Trajectory Preview (PTP). Free of Minecraft pointers and Android APIs so
// every projectile arc, DDA block hit, entity intersection, and geometry pass
// can be unit-tested directly on the host.
namespace trajectory {

using bedrocktools::sdk::AABB;
using bedrocktools::sdk::BlockPos;
using bedrocktools::sdk::Vec2;
using bedrocktools::sdk::Vec3;

inline constexpr float kPi = 3.14159265358979323846f;
inline constexpr float kDegToRad = kPi / 180.0f;

// Verified Bedrock 1.26.60.X projectile constants (libminecraftpe.so ARM64
// disassembly + Mojang/bedrock-samples 1.26.50 vanilla entity definitions).
inline constexpr int kBowDefaultMaxUseTicks = 72000;
inline constexpr float kBowFullDrawTicks = 20.0f;
inline constexpr float kBowMinFirePower = 0.1f;
inline constexpr float kBowMaxSpeed = 3.0f;            // arrow.json minecraft:player_arrow
inline constexpr float kCrossbowArrowSpeed = 3.15f;    // arrow.json minecraft:player_crossbow_arrow
inline constexpr float kCrossbowFireworkSpeed = 1.6f;  // CrossbowItem firework velocity
inline constexpr float kCrossbowMultishotSpreadDeg = 10.0f;
inline constexpr float kTridentSpeed = 4.0f;           // thrown_trident.json power=4 (direct getPower())
inline constexpr float kEnderPearlSpeed = 1.5f;        // ender_pearl.json power=1.5
inline constexpr float kThrowableSpeed = 1.5f;         // snowball.json / egg.json / wind_charge_projectile.json
inline constexpr float kPotionSpeed = 0.5f;            // splash_potion.json / lingering_potion.json
inline constexpr float kExperienceBottleSpeed = 0.5f;  // xp_bottle.json power=0.5 (not Java's 0.7)
inline constexpr float kFishingRodSpeed = 1.3f;        // fishing_hook.json default projectile power=1.3

inline constexpr float kArrowGravity = 0.05f;          // arrow.json gravity=0.05
inline constexpr float kTridentGravity = 0.10f;        // thrown_trident.json gravity=0.1
inline constexpr float kEnderPearlGravity = 0.025f;    // ender_pearl.json gravity=0.025
inline constexpr float kThrowableGravity = 0.03f;      // snowball.json / egg.json gravity=0.03
inline constexpr float kPotionGravity = 0.05f;         // splash_potion.json / lingering_potion.json
inline constexpr float kExperienceBottleGravity = 0.05f; // xp_bottle.json gravity=0.05 (not Java's 0.07)
inline constexpr float kFishingRodGravity = 0.03f;

inline constexpr float kDefaultAirDrag = 0.99f;        // minecraft:projectile default inertia=0.99
inline constexpr float kEnderPearlAirDrag = 1.0f;      // ender_pearl.json inertia=1 (zero air drag)
inline constexpr float kFishingRodAirDrag = 0.92f;
inline constexpr float kPotionPitchOffsetDeg = -20.0f; // angle_offset=-20.0 (scaled by cos(pitch))
inline constexpr float kSpawnEyeDrop = 0.1f;           // offset [0, -0.1, 0] for eye_height projectiles
inline constexpr float kEntityHitMargin = 0.3f;

// Bedrock Enchant::Type IDs relevant to projectile behavior.
inline constexpr std::int16_t kEnchantRiptide = 30;
inline constexpr std::int16_t kEnchantMultishot = 33;

inline constexpr float kMinLineThickness = 1.0f;
inline constexpr float kMaxLineThickness = 10.0f;
inline constexpr float kDefaultLineThickness = 3.0f;

enum LineStyle : int {
    StyleSolid = 0,
    StyleDashed = 1,
    StyleDotted = 2,
};

inline constexpr int safeLineStyle(int style) {
    return (style >= StyleSolid && style <= StyleDotted) ? style : StyleSolid;
}

inline std::string formatLineStyleRadio(int style) {
    return std::to_string(safeLineStyle(style)) + ",Solid,Dashed,Dotted";
}

inline int parseLineStyleRadio(std::string_view raw, int fallback = StyleSolid) {
    if (raw.empty()) return safeLineStyle(fallback);

    const std::size_t comma = raw.find(',');
    std::string_view token = (comma == std::string_view::npos) ? raw : raw.substr(0, comma);
    while (!token.empty() && std::isspace(static_cast<unsigned char>(token.front()))) {
        token.remove_prefix(1);
    }
    while (!token.empty() && std::isspace(static_cast<unsigned char>(token.back()))) {
        token.remove_suffix(1);
    }
    if (token.empty()) return safeLineStyle(fallback);

    // Numeric index ("0", "1", "2") — the format sent by the Android launcher.
    bool allDigits = true;
    for (char ch : token) {
        if (!std::isdigit(static_cast<unsigned char>(ch))) {
            allDigits = false;
            break;
        }
    }
    if (allDigits) {
        int index = 0;
        for (char ch : token) {
            index = index * 10 + (ch - '0');
            if (index > 100) break;
        }
        if (index >= StyleSolid && index <= StyleDotted) return index;
        return safeLineStyle(fallback);
    }

    std::string lower;
    lower.reserve(token.size());
    for (char ch : token) {
        lower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    }
    if (lower == "solid") return StyleSolid;
    if (lower == "dashed") return StyleDashed;
    if (lower == "dotted") return StyleDotted;
    return safeLineStyle(fallback);
}

inline std::string formatColorHex(std::uint32_t argb) {
    char buf[16]{};
    std::snprintf(buf, sizeof(buf), "#%06X", argb & 0x00FFFFFFu);
    return buf;
}

inline bool parseColorHex(std::string_view raw, std::uint32_t& outArgb) {
    if (raw.empty()) return false;
    if (raw.front() == '#') raw.remove_prefix(1);
    if (raw.size() != 6 && raw.size() != 8) return false;
    std::uint32_t value = 0;
    for (char ch : raw) {
        std::uint32_t digit = 0;
        if (ch >= '0' && ch <= '9') digit = static_cast<std::uint32_t>(ch - '0');
        else if (ch >= 'a' && ch <= 'f') digit = 10u + static_cast<std::uint32_t>(ch - 'a');
        else if (ch >= 'A' && ch <= 'F') digit = 10u + static_cast<std::uint32_t>(ch - 'A');
        else return false;
        value = (value << 4) | digit;
    }
    outArgb = 0xFF000000u | (value & 0x00FFFFFFu);
    return true;
}

enum class ProjectileKind {
    None = 0,
    Bow,
    CrossbowArrow,
    CrossbowFirework,
    Trident,
    EnderPearl,
    Snowball,
    Egg,
    SplashPotion,
    LingeringPotion,
    ExperienceBottle,
    WindCharge,
    FishingRod,
};

struct ProjectileFilterConfig {
    bool showBowsAndCrossbows = true;
    bool showTridents = true;
    bool showThrowables = true;
    bool showFishingRod = false;
    bool onlyWhenAiming = false;
};

struct HeldItemInfo {
    ProjectileKind baseKind = ProjectileKind::None;
    bool fromOffhand = false;
    bool isDrawing = false;
    int drawTicks = 0;            // Valid when isDrawing == true (maxUseDuration - remainingUseTicks)
    bool crossbowCharged = false;
    bool crossbowLoadedFirework = false;
    bool hasMultishot = false;
    bool hasRiptide = false;
};

struct ProjectileSpec {
    ProjectileKind kind = ProjectileKind::None;
    bool valid = false;
    bool fromOffhand = false;
    bool liveBowDraw = false;
    float baseDrawTicks = 0.0f;   // For smooth sub-tick bow draw interpolation at 60-120 FPS
    float initialSpeed = 0.0f;
    float gravity = 0.0f;
    float airDrag = kDefaultAirDrag;
    float pitchOffsetDeg = 0.0f;
    float spawnOffsetY = -kSpawnEyeDrop; // Vertical offset from eye pos (-0.1 or 0.0 per entity JSON)
    int maxTicks = 160;
    int shotCount = 1;            // 1 normally, 3 for Multishot crossbow
    std::array<float, 3> yawSpreadDeg{0.0f, 0.0f, 0.0f};
};

// Exact Bedrock BowItem::releaseUsing draw power curve:
// f = drawTicks / 20; power = min(1, (f^2 + 2f) / 3).
inline float bowDrawPower(float drawTicks) {
    if (drawTicks <= 0.0f) return 0.0f;
    const float f = drawTicks / kBowFullDrawTicks;
    const float power = (f * f + f * 2.0f) / 3.0f;
    return std::clamp(power, 0.0f, 1.0f);
}

inline std::string toLowerAscii(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (char ch : text) {
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    }
    return out;
}

inline ProjectileKind classifyItemName(std::string_view rawName) {
    if (rawName.empty()) return ProjectileKind::None;
    std::string lower = toLowerAscii(rawName);
    const std::size_t colon = lower.rfind(':');
    if (colon != std::string::npos) {
        lower = lower.substr(colon + 1);
    }

    if (lower == "bow") return ProjectileKind::Bow;
    if (lower == "crossbow") return ProjectileKind::CrossbowArrow;
    if (lower == "trident") return ProjectileKind::Trident;
    if (lower == "ender_pearl") return ProjectileKind::EnderPearl;
    if (lower == "snowball") return ProjectileKind::Snowball;
    if (lower == "egg" || lower == "blue_egg" || lower == "brown_egg") return ProjectileKind::Egg;
    if (lower == "splash_potion") return ProjectileKind::SplashPotion;
    if (lower == "lingering_potion") return ProjectileKind::LingeringPotion;
    if (lower == "experience_bottle") return ProjectileKind::ExperienceBottle;
    if (lower == "wind_charge") return ProjectileKind::WindCharge;
    if (lower == "fishing_rod") return ProjectileKind::FishingRod;
    return ProjectileKind::None;
}

inline ProjectileKind classifyDescriptionId(std::string_view descId) {
    if (descId.empty()) return ProjectileKind::None;
    std::string lower = toLowerAscii(descId);
    if (lower.starts_with("item.")) {
        lower = lower.substr(5);
    }
    const std::size_t dot = lower.find('.');
    if (dot != std::string::npos) {
        lower = lower.substr(0, dot);
    }
    return classifyItemName(lower);
}

inline ProjectileSpec buildProjectileSpec(const HeldItemInfo& item,
                                          const ProjectileFilterConfig& cfg) {
    ProjectileSpec spec{};
    if (item.baseKind == ProjectileKind::None) return spec;

    spec.fromOffhand = item.fromOffhand;

    switch (item.baseKind) {
        case ProjectileKind::Bow: {
            if (!cfg.showBowsAndCrossbows) return spec;
            if (cfg.onlyWhenAiming && !item.isDrawing) return spec;
            spec.kind = ProjectileKind::Bow;
            spec.valid = true;
            spec.gravity = kArrowGravity;
            spec.airDrag = kDefaultAirDrag;
            spec.spawnOffsetY = -kSpawnEyeDrop;
            spec.maxTicks = 240;
            if (item.isDrawing) {
                spec.liveBowDraw = true;
                spec.baseDrawTicks = static_cast<float>(std::max(0, item.drawTicks));
                const float power = std::max(kBowMinFirePower, bowDrawPower(spec.baseDrawTicks));
                spec.initialSpeed = power * kBowMaxSpeed;
            } else {
                spec.initialSpeed = kBowMaxSpeed;
            }
            return spec;
        }

        case ProjectileKind::CrossbowArrow:
        case ProjectileKind::CrossbowFirework: {
            if (!cfg.showBowsAndCrossbows) return spec;
            if (cfg.onlyWhenAiming && !item.crossbowCharged && !item.isDrawing) return spec;
            spec.valid = true;
            spec.spawnOffsetY = -kSpawnEyeDrop;
            if (item.crossbowCharged && item.crossbowLoadedFirework) {
                spec.kind = ProjectileKind::CrossbowFirework;
                spec.initialSpeed = kCrossbowFireworkSpeed;
                spec.gravity = 0.0f;
                spec.airDrag = 1.0f;
                spec.maxTicks = 60;
            } else {
                spec.kind = ProjectileKind::CrossbowArrow;
                spec.initialSpeed = kCrossbowArrowSpeed;
                spec.gravity = kArrowGravity;
                spec.airDrag = kDefaultAirDrag;
                spec.maxTicks = 240;
            }
            if (item.hasMultishot) {
                spec.shotCount = 3;
                spec.yawSpreadDeg = {-kCrossbowMultishotSpreadDeg, 0.0f, kCrossbowMultishotSpreadDeg};
            }
            return spec;
        }

        case ProjectileKind::Trident: {
            if (!cfg.showTridents) return spec;
            if (item.hasRiptide) return spec; // Riptide tridents cannot be thrown.
            if (cfg.onlyWhenAiming && !item.isDrawing) return spec;
            spec.kind = ProjectileKind::Trident;
            spec.valid = true;
            spec.initialSpeed = kTridentSpeed;
            spec.gravity = kTridentGravity;
            spec.airDrag = kDefaultAirDrag;
            spec.spawnOffsetY = -kSpawnEyeDrop;
            spec.maxTicks = 240;
            return spec;
        }

        case ProjectileKind::EnderPearl: {
            if (!cfg.showThrowables) return spec;
            spec.kind = ProjectileKind::EnderPearl;
            spec.valid = true;
            spec.initialSpeed = kEnderPearlSpeed;
            spec.gravity = kEnderPearlGravity;
            spec.airDrag = kEnderPearlAirDrag;
            spec.spawnOffsetY = 0.0f; // ender_pearl.json has no anchor/offset; 0x101bd0c8 spawns at getHeadPos(1.0)
            spec.maxTicks = 240;
            return spec;
        }

        case ProjectileKind::Snowball: {
            if (!cfg.showThrowables) return spec;
            spec.kind = ProjectileKind::Snowball;
            spec.valid = true;
            spec.initialSpeed = kThrowableSpeed;
            spec.gravity = kThrowableGravity;
            spec.airDrag = kDefaultAirDrag;
            spec.spawnOffsetY = -kSpawnEyeDrop; // snowball.json anchor=eye_height, offset=[0, -0.1, 0]
            spec.maxTicks = 180;
            return spec;
        }

        case ProjectileKind::Egg: {
            if (!cfg.showThrowables) return spec;
            spec.kind = ProjectileKind::Egg;
            spec.valid = true;
            spec.initialSpeed = kThrowableSpeed;
            spec.gravity = kThrowableGravity;
            spec.airDrag = kDefaultAirDrag;
            spec.spawnOffsetY = 0.0f; // egg.json has no anchor/offset; 0x101bd0c8 spawns at getHeadPos(1.0)
            spec.maxTicks = 180;
            return spec;
        }

        case ProjectileKind::SplashPotion:
        case ProjectileKind::LingeringPotion: {
            if (!cfg.showThrowables) return spec;
            spec.kind = item.baseKind;
            spec.valid = true;
            spec.initialSpeed = kPotionSpeed;
            spec.gravity = kPotionGravity;
            spec.airDrag = kDefaultAirDrag;
            spec.pitchOffsetDeg = kPotionPitchOffsetDeg;
            spec.spawnOffsetY = 0.0f; // splash_potion.json / lingering_potion.json have no offset
            spec.maxTicks = 140;
            return spec;
        }

        case ProjectileKind::ExperienceBottle: {
            if (!cfg.showThrowables) return spec;
            spec.kind = ProjectileKind::ExperienceBottle;
            spec.valid = true;
            spec.initialSpeed = kExperienceBottleSpeed;
            spec.gravity = kExperienceBottleGravity;
            spec.airDrag = kDefaultAirDrag;
            spec.pitchOffsetDeg = kPotionPitchOffsetDeg;
            spec.spawnOffsetY = 0.0f; // xp_bottle.json has no offset
            spec.maxTicks = 140;
            return spec;
        }

        case ProjectileKind::WindCharge: {
            if (!cfg.showThrowables) return spec;
            spec.kind = ProjectileKind::WindCharge;
            spec.valid = true;
            spec.initialSpeed = kThrowableSpeed;
            spec.gravity = 0.0f;
            spec.airDrag = 1.0f;
            spec.spawnOffsetY = 0.0f; // wind_charge_projectile.json has no offset
            spec.maxTicks = 80;
            return spec;
        }

        case ProjectileKind::FishingRod: {
            if (!cfg.showFishingRod) return spec;
            spec.kind = ProjectileKind::FishingRod;
            spec.valid = true;
            spec.initialSpeed = kFishingRodSpeed;
            spec.gravity = kFishingRodGravity;
            spec.airDrag = kFishingRodAirDrag;
            spec.spawnOffsetY = -kSpawnEyeDrop;
            spec.maxTicks = 100;
            return spec;
        }

        case ProjectileKind::None:
        default:
            return spec;
    }
}

inline float effectiveInitialSpeed(const ProjectileSpec& spec, float subTickSeconds) {
    if (!spec.valid) return 0.0f;
    if (!spec.liveBowDraw) return spec.initialSpeed;
    const float extraTicks = std::clamp(subTickSeconds * 20.0f, 0.0f, 1.0f);
    const float power = std::max(kBowMinFirePower, bowDrawPower(spec.baseDrawTicks + extraTicks));
    return power * kBowMaxSpeed;
}

inline bool finiteVec3(const Vec3& v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

inline bool finiteVec2(const Vec2& v) {
    return std::isfinite(v.x) && std::isfinite(v.y);
}

inline bool validBox(const AABB& box) {
    return finiteVec3(box.min) && finiteVec3(box.max) &&
           box.max.x > box.min.x && box.max.y > box.min.y && box.max.z > box.min.z;
}

inline Vec3 eyePositionFromBox(const AABB& box) {
    if (!validBox(box)) return {0.0f, 0.0f, 0.0f};
    const float height = box.max.y - box.min.y;
    // Bedrock player eye heights: standing 1.62 (box 1.8), sneaking 1.27 (box 1.5),
    // swimming/crawling 0.40 (box 0.6).
    float eyeHeight = 1.62f;
    if (height < 1.75f && height >= 1.35f) {
        eyeHeight = 1.27f;
    } else if (height < 1.35f) {
        eyeHeight = std::max(0.2f, height - 0.2f);
    }
    return {
        (box.min.x + box.max.x) * 0.5f,
        box.min.y + eyeHeight,
        (box.min.z + box.max.z) * 0.5f,
    };
}

inline Vec3 projectileSpawnOrigin(const Vec3& eyePos, float spawnOffsetY = -kSpawnEyeDrop) {
    return {eyePos.x, eyePos.y + spawnOffsetY, eyePos.z};
}

// Exact Bedrock 1.26.60 ProjectileComponent::adjustRotation (0xc3eed54):
// adjustedPitch = pitch + cos(pitch * degToRad) * angleOffsetDeg.
inline float adjustedProjectilePitch(float pitchDeg, float pitchOffsetDeg) {
    if (std::fabs(pitchOffsetDeg) < 1e-6f) return pitchDeg;
    return pitchDeg + std::cos(pitchDeg * kDegToRad) * pitchOffsetDeg;
}

// Unit forward direction in Minecraft Bedrock world space (+X East, +Y Up, +Z South).
// pitchDeg < 0 looks up; yawDeg = 0 looks +Z, 90 looks -X, 180 looks -Z, -90 looks +X.
inline Vec3 directionFromRotation(float pitchDeg, float yawDeg, float pitchOffsetDeg = 0.0f) {
    const float pitchRad = adjustedProjectilePitch(pitchDeg, pitchOffsetDeg) * kDegToRad;
    const float yawRad = yawDeg * kDegToRad;
    const float cosPitch = std::cos(pitchRad);
    Vec3 dir{
        -std::sin(yawRad) * cosPitch,
        -std::sin(pitchRad),
         std::cos(yawRad) * cosPitch,
    };
    const float len = std::sqrt(dir.x * dir.x + dir.y * dir.y + dir.z * dir.z);
    if (len > 1e-6f) {
        dir.x /= len;
        dir.y /= len;
        dir.z /= len;
    }
    return dir;
}

// Horizontal rotation matching Bedrock 1.26.60 CrossbowItem::use (0x107ed928..0x107ed948):
// x' = x*cos(a) + z*sin(a), y' = y, z' = z*cos(a) - x*sin(a).
inline Vec3 rotateDirectionYaw(const Vec3& dir, float yawDeltaDeg) {
    if (std::fabs(yawDeltaDeg) < 1e-5f) return dir;
    const float rad = yawDeltaDeg * kDegToRad;
    const float c = std::cos(rad);
    const float s = std::sin(rad);
    return {
        dir.x * c + dir.z * s,
        dir.y,
        dir.z * c - dir.x * s,
    };
}

// Right-hand horizontal unit vector perpendicular to player yaw (forward x up).
inline Vec3 rightVectorFromYaw(float yawDeg) {
    const float yawRad = yawDeg * kDegToRad;
    return {-std::cos(yawRad), 0.0f, -std::sin(yawRad)};
}

enum class HitKind {
    None = 0,
    Block,
    Entity,
};

struct TargetEntity {
    const void* actor = nullptr;
    AABB box{};
    bool isPlayer = false;
};

struct BlockHit {
    bool hit = false;
    float fraction = 1.0f;
    Vec3 position{};
    BlockPos block{};
    int face = blockoutline::Up;
};

struct EntityHit {
    bool hit = false;
    float fraction = 1.0f;
    Vec3 position{};
    AABB entityBox{};
    bool isPlayer = false;
    const void* actor = nullptr;
};

struct TrajectoryResult {
    std::vector<Vec3> points;
    HitKind hitKind = HitKind::None;
    Vec3 hitPos{};
    BlockPos hitBlock{};
    int hitFace = blockoutline::Up;
    AABB hitEntityBox{};
    bool hitEntityIsPlayer = false;
    const void* hitActor = nullptr;
};

using SolidBlockCallback = bool (*)(const void* context, int x, int y, int z);

struct SolidBlockQuery {
    const void* context = nullptr;
    SolidBlockCallback isSolid = nullptr;

    bool test(int x, int y, int z) const {
        return isSolid != nullptr && isSolid(context, x, y, z);
    }
};

// Exact 3D Amanatides-Woo voxel traversal along segment [p0, p1].
// Returns the first solid block hit, exact sub-block impact coordinate, and
// the entered block face (Bedrock Facing enum 0..5).
inline BlockHit raycastSolidBlock(const Vec3& p0,
                                  const Vec3& p1,
                                  const SolidBlockQuery& query,
                                  bool checkStartVoxel = false) {
    BlockHit result{};
    if (!query.isSolid) return result;

    const double dx = static_cast<double>(p1.x) - static_cast<double>(p0.x);
    const double dy = static_cast<double>(p1.y) - static_cast<double>(p0.y);
    const double dz = static_cast<double>(p1.z) - static_cast<double>(p0.z);

    int bx = static_cast<int>(std::floor(static_cast<double>(p0.x)));
    int by = static_cast<int>(std::floor(static_cast<double>(p0.y)));
    int bz = static_cast<int>(std::floor(static_cast<double>(p0.z)));

    if (checkStartVoxel && query.test(bx, by, bz)) {
        result.hit = true;
        result.fraction = 0.0f;
        result.position = p0;
        result.block = {bx, by, bz};
        // Pick face opposing travel direction as best outward normal.
        const double ax = std::fabs(dx);
        const double ay = std::fabs(dy);
        const double az = std::fabs(dz);
        if (ay >= ax && ay >= az) {
            result.face = (dy <= 0.0) ? blockoutline::Up : blockoutline::Down;
        } else if (ax >= az) {
            result.face = (dx >= 0.0) ? blockoutline::West : blockoutline::East;
        } else {
            result.face = (dz >= 0.0) ? blockoutline::North : blockoutline::South;
        }
        return result;
    }

    const double lenSq = dx * dx + dy * dy + dz * dz;
    if (lenSq < 1e-14) return result;

    constexpr double kInf = std::numeric_limits<double>::infinity();
    const int stepX = (dx > 1e-12) ? 1 : (dx < -1e-12 ? -1 : 0);
    const int stepY = (dy > 1e-12) ? 1 : (dy < -1e-12 ? -1 : 0);
    const int stepZ = (dz > 1e-12) ? 1 : (dz < -1e-12 ? -1 : 0);

    const double tDeltaX = (stepX != 0) ? (1.0 / std::fabs(dx)) : kInf;
    const double tDeltaY = (stepY != 0) ? (1.0 / std::fabs(dy)) : kInf;
    const double tDeltaZ = (stepZ != 0) ? (1.0 / std::fabs(dz)) : kInf;

    double tMaxX = kInf;
    if (stepX > 0) tMaxX = (static_cast<double>(bx + 1) - static_cast<double>(p0.x)) / dx;
    else if (stepX < 0) tMaxX = (static_cast<double>(p0.x) - static_cast<double>(bx)) / -dx;

    double tMaxY = kInf;
    if (stepY > 0) tMaxY = (static_cast<double>(by + 1) - static_cast<double>(p0.y)) / dy;
    else if (stepY < 0) tMaxY = (static_cast<double>(p0.y) - static_cast<double>(by)) / -dy;

    double tMaxZ = kInf;
    if (stepZ > 0) tMaxZ = (static_cast<double>(bz + 1) - static_cast<double>(p0.z)) / dz;
    else if (stepZ < 0) tMaxZ = (static_cast<double>(p0.z) - static_cast<double>(bz)) / -dz;

    // A single projectile tick moves at most ~4.0 blocks (Trident < 12 voxels).
    constexpr int kMaxDdaSteps = 24;
    for (int step = 0; step < kMaxDdaSteps; ++step) {
        double tHit = 0.0;
        int enteredFace = blockoutline::Up;

        if (tMaxX <= tMaxY && tMaxX <= tMaxZ) {
            if (tMaxX > 1.0) break;
            tHit = tMaxX;
            bx += stepX;
            tMaxX += tDeltaX;
            enteredFace = (stepX > 0) ? blockoutline::West : blockoutline::East;
        } else if (tMaxY <= tMaxZ) {
            if (tMaxY > 1.0) break;
            tHit = tMaxY;
            by += stepY;
            tMaxY += tDeltaY;
            enteredFace = (stepY > 0) ? blockoutline::Down : blockoutline::Up;
        } else {
            if (tMaxZ > 1.0) break;
            tHit = tMaxZ;
            bz += stepZ;
            tMaxZ += tDeltaZ;
            enteredFace = (stepZ > 0) ? blockoutline::North : blockoutline::South;
        }

        if (query.test(bx, by, bz)) {
            const float f = std::clamp(static_cast<float>(tHit), 0.0f, 1.0f);
            result.hit = true;
            result.fraction = f;
            result.position = {
                static_cast<float>(static_cast<double>(p0.x) + dx * tHit),
                static_cast<float>(static_cast<double>(p0.y) + dy * tHit),
                static_cast<float>(static_cast<double>(p0.z) + dz * tHit),
            };
            result.block = {bx, by, bz};
            result.face = enteredFace;
            return result;
        }
    }

    return result;
}

// Segment [p0, p1] against an axis-aligned box expanded by `margin`.
inline bool segmentHitsBox(const Vec3& p0,
                           const Vec3& p1,
                           const AABB& box,
                           float margin,
                           float& outFraction) {
    if (!validBox(box)) return false;

    const float dx = p1.x - p0.x;
    const float dy = p1.y - p0.y;
    const float dz = p1.z - p0.z;

    float tmin = 0.0f;
    float tmax = 1.0f;

    auto slab = [&](float origin, float delta, float mn, float mx) -> bool {
        if (std::fabs(delta) < 1e-8f) {
            return origin >= mn && origin <= mx;
        }
        const float inv = 1.0f / delta;
        float t1 = (mn - origin) * inv;
        float t2 = (mx - origin) * inv;
        if (t1 > t2) std::swap(t1, t2);
        if (t1 > tmin) tmin = t1;
        if (t2 < tmax) tmax = t2;
        return tmin <= tmax;
    };

    if (!slab(p0.x, dx, box.min.x - margin, box.max.x + margin)) return false;
    if (!slab(p0.y, dy, box.min.y - margin, box.max.y + margin)) return false;
    if (!slab(p0.z, dz, box.min.z - margin, box.max.z + margin)) return false;

    if (tmax < 0.0f || tmin > 1.0f) return false;
    outFraction = std::clamp(tmin, 0.0f, 1.0f);
    return true;
}

inline EntityHit raycastEntities(const Vec3& p0,
                                 const Vec3& p1,
                                 const std::vector<TargetEntity>& entities,
                                 float margin = kEntityHitMargin) {
    EntityHit best{};
    best.fraction = 2.0f;

    for (const auto& entity : entities) {
        float frac = 0.0f;
        if (!segmentHitsBox(p0, p1, entity.box, margin, frac)) continue;
        if (!best.hit || frac < best.fraction) {
            best.hit = true;
            best.fraction = frac;
            best.position = {
                p0.x + (p1.x - p0.x) * frac,
                p0.y + (p1.y - p0.y) * frac,
                p0.z + (p1.z - p0.z) * frac,
            };
            best.entityBox = entity.box;
            best.isPlayer = entity.isPlayer;
            best.actor = entity.actor;
        }
    }
    return best;
}

// Simulates one projectile arc from exact spawn position and look rotation.
inline TrajectoryResult simulateTrajectory(const ProjectileSpec& spec,
                                           const Vec3& spawnOrigin,
                                           const Vec2& rotationDeg,
                                           float yawSpreadDeg,
                                           float speedOverride,
                                           const SolidBlockQuery& blocks,
                                           const std::vector<TargetEntity>& entities) {
    TrajectoryResult result{};
    if (!spec.valid || !finiteVec3(spawnOrigin) || !finiteVec2(rotationDeg)) return result;

    const float speed = (speedOverride > 0.0f) ? speedOverride : spec.initialSpeed;
    if (speed <= 1e-4f) return result;

    const Vec3 baseDir = directionFromRotation(rotationDeg.x, rotationDeg.y, spec.pitchOffsetDeg);
    const Vec3 dir = rotateDirectionYaw(baseDir, yawSpreadDeg);

    Vec3 pos = spawnOrigin;
    Vec3 vel{dir.x * speed, dir.y * speed, dir.z * speed};

    const int maxTicks = std::clamp(spec.maxTicks, 1, 300);
    result.points.reserve(static_cast<std::size_t>(maxTicks) + 1);
    result.points.push_back(pos);

    for (int tick = 0; tick < maxTicks; ++tick) {
        const Vec3 nextPos{pos.x + vel.x, pos.y + vel.y, pos.z + vel.z};

        const BlockHit blockHit = raycastSolidBlock(pos, nextPos, blocks, tick > 0);
        const EntityHit entityHit = raycastEntities(pos, nextPos, entities);

        if (entityHit.hit && (!blockHit.hit || entityHit.fraction <= blockHit.fraction)) {
            result.hitKind = HitKind::Entity;
            result.hitPos = entityHit.position;
            result.hitEntityBox = entityHit.entityBox;
            result.hitEntityIsPlayer = entityHit.isPlayer;
            result.hitActor = entityHit.actor;
            result.points.push_back(entityHit.position);
            return result;
        }

        if (blockHit.hit) {
            result.hitKind = HitKind::Block;
            result.hitPos = blockHit.position;
            result.hitBlock = blockHit.block;
            result.hitFace = blockHit.face;
            result.points.push_back(blockHit.position);
            return result;
        }

        pos = nextPos;
        result.points.push_back(pos);

        // Bedrock per-tick velocity update (drag then gravity).
        vel.x *= spec.airDrag;
        vel.y = vel.y * spec.airDrag - spec.gravity;
        vel.z *= spec.airDrag;

        if (pos.y < -128.0f || pos.y > 512.0f) break;
    }

    return result;
}

// Smoothly offsets ONLY the rendered near-eye start of the polyline toward the
// player's held hand so the line flows cleanly out of the item without clipping
// through the center crosshair. The final point is NEVER moved, so the visual
// arc always lands on the exact physical impact coordinate.
inline std::vector<Vec3> applyHandStartBlend(const std::vector<Vec3>& physicsPoints,
                                             const Vec2& rotationDeg,
                                             bool fromOffhand) {
    if (physicsPoints.size() < 2) return physicsPoints;

    const Vec3 right = rightVectorFromYaw(rotationDeg.y);
    const Vec3 forward = directionFromRotation(rotationDeg.x, rotationDeg.y, 0.0f);
    const float handSign = fromOffhand ? -1.0f : 1.0f;
    const Vec3 handOffset{
        right.x * (0.18f * handSign) + forward.x * 0.22f,
        -0.06f + forward.y * 0.22f,
        right.z * (0.18f * handSign) + forward.z * 0.22f,
    };

    std::vector<float> cumDist(physicsPoints.size(), 0.0f);
    for (std::size_t i = 1; i < physicsPoints.size(); ++i) {
        const float dx = physicsPoints[i].x - physicsPoints[i - 1].x;
        const float dy = physicsPoints[i].y - physicsPoints[i - 1].y;
        const float dz = physicsPoints[i].z - physicsPoints[i - 1].z;
        cumDist[i] = cumDist[i - 1] + std::sqrt(dx * dx + dy * dy + dz * dz);
    }

    const float totalDist = cumDist.back();
    if (totalDist < 0.25f) return physicsPoints;

    const float blendDistance = std::min(5.0f, totalDist);
    std::vector<Vec3> visual = physicsPoints;
    for (std::size_t i = 0; i + 1 < physicsPoints.size(); ++i) {
        const float d = cumDist[i];
        if (d >= blendDistance) break;
        const float u = 1.0f - (d / blendDistance);
        const float weight = u * u;
        visual[i].x += handOffset.x * weight;
        visual[i].y += handOffset.y * weight;
        visual[i].z += handOffset.z * weight;
    }
    // Pin final point to exact impact coordinate.
    visual.back() = physicsPoints.back();
    return visual;
}

inline std::vector<std::pair<Vec3, Vec3>> buildSolidSegments(const std::vector<Vec3>& points) {
    std::vector<std::pair<Vec3, Vec3>> out;
    if (points.size() < 2) return out;
    out.reserve(points.size() - 1);
    for (std::size_t i = 0; i + 1 < points.size(); ++i) {
        out.emplace_back(points[i], points[i + 1]);
    }
    return out;
}

// Walks the polyline by arc length and emits evenly spaced dash segments.
inline std::vector<std::pair<Vec3, Vec3>> buildDashedSegments(const std::vector<Vec3>& points,
                                                              float dashLength = 0.45f,
                                                              float gapLength = 0.30f) {
    std::vector<std::pair<Vec3, Vec3>> out;
    if (points.size() < 2 || dashLength <= 1e-4f || gapLength < 0.0f) return out;

    const float period = dashLength + gapLength;
    float traversed = 0.0f;

    for (std::size_t i = 0; i + 1 < points.size(); ++i) {
        const Vec3& a = points[i];
        const Vec3& b = points[i + 1];
        const float dx = b.x - a.x;
        const float dy = b.y - a.y;
        const float dz = b.z - a.z;
        const float segLen = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (segLen < 1e-5f) continue;

        float localPos = 0.0f;
        while (localPos < segLen - 1e-5f) {
            const float phase = std::fmod(traversed + localPos, period);
            if (phase < dashLength) {
                const float remDash = dashLength - phase;
                const float step = std::min(remDash, segLen - localPos);
                const float t0 = localPos / segLen;
                const float t1 = (localPos + step) / segLen;
                out.emplace_back(
                    Vec3{a.x + dx * t0, a.y + dy * t0, a.z + dz * t0},
                    Vec3{a.x + dx * t1, a.y + dy * t1, a.z + dz * t1});
                localPos += step;
            } else {
                const float remGap = period - phase;
                localPos += std::min(remGap, segLen - localPos);
            }
        }
        traversed += segLen;
    }

    return out;
}

// Walks the polyline by arc length and emits evenly spaced dot centers.
inline std::vector<Vec3> buildDottedPoints(const std::vector<Vec3>& points,
                                           float spacing = 0.50f) {
    std::vector<Vec3> out;
    if (points.size() < 2 || spacing <= 1e-4f) return out;

    float nextSample = spacing * 0.6f;
    float traversed = 0.0f;

    for (std::size_t i = 0; i + 1 < points.size(); ++i) {
        const Vec3& a = points[i];
        const Vec3& b = points[i + 1];
        const float dx = b.x - a.x;
        const float dy = b.y - a.y;
        const float dz = b.z - a.z;
        const float segLen = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (segLen < 1e-5f) continue;

        while (nextSample <= traversed + segLen) {
            const float t = (nextSample - traversed) / segLen;
            out.push_back(Vec3{a.x + dx * t, a.y + dy * t, a.z + dz * t});
            nextSample += spacing;
        }
        traversed += segLen;
    }

    // Always mark the final endpoint if not right on top of the last dot.
    if (out.empty()) {
        out.push_back(points.back());
    } else {
        const Vec3& last = out.back();
        const Vec3& end = points.back();
        const float dx = end.x - last.x;
        const float dy = end.y - last.y;
        const float dz = end.z - last.z;
        if (dx * dx + dy * dy + dz * dz > (spacing * 0.25f) * (spacing * 0.25f)) {
            out.push_back(end);
        }
    }

    return out;
}

// Returns the outward normal and two orthonormal tangent axes for a block face.
inline void faceBasis(int facing, Vec3& normal, Vec3& axisU, Vec3& axisV) {
    switch (facing) {
        case blockoutline::Down:
            normal = {0.0f, -1.0f, 0.0f};
            axisU = {1.0f, 0.0f, 0.0f};
            axisV = {0.0f, 0.0f, 1.0f};
            break;
        case blockoutline::North:
            normal = {0.0f, 0.0f, -1.0f};
            axisU = {1.0f, 0.0f, 0.0f};
            axisV = {0.0f, 1.0f, 0.0f};
            break;
        case blockoutline::South:
            normal = {0.0f, 0.0f, 1.0f};
            axisU = {1.0f, 0.0f, 0.0f};
            axisV = {0.0f, 1.0f, 0.0f};
            break;
        case blockoutline::West:
            normal = {-1.0f, 0.0f, 0.0f};
            axisU = {0.0f, 1.0f, 0.0f};
            axisV = {0.0f, 0.0f, 1.0f};
            break;
        case blockoutline::East:
            normal = {1.0f, 0.0f, 0.0f};
            axisU = {0.0f, 1.0f, 0.0f};
            axisV = {0.0f, 0.0f, 1.0f};
            break;
        case blockoutline::Up:
        default:
            normal = {0.0f, 1.0f, 0.0f};
            axisU = {1.0f, 0.0f, 0.0f};
            axisV = {0.0f, 0.0f, 1.0f};
            break;
    }
}

// Builds a surface-aligned ring + center cross marker at a block impact point,
// lifted slightly off the block face along its outward normal to avoid Z-fighting.
inline std::vector<std::pair<Vec3, Vec3>> buildBlockImpactMarker(const Vec3& hitPos,
                                                                 int facing,
                                                                 float radius = 0.26f,
                                                                 int ringSegments = 16) {
    std::vector<std::pair<Vec3, Vec3>> segs;
    if (ringSegments < 4 || radius <= 1e-4f) return segs;

    Vec3 normal{};
    Vec3 axisU{};
    Vec3 axisV{};
    faceBasis(facing, normal, axisU, axisV);

    constexpr float kNormalLift = 0.015f;
    const Vec3 center{
        hitPos.x + normal.x * kNormalLift,
        hitPos.y + normal.y * kNormalLift,
        hitPos.z + normal.z * kNormalLift,
    };

    segs.reserve(static_cast<std::size_t>(ringSegments) + 2);
    const float step = (2.0f * kPi) / static_cast<float>(ringSegments);
    Vec3 prev{};
    for (int i = 0; i <= ringSegments; ++i) {
        const float angle = step * static_cast<float>(i);
        const float c = std::cos(angle) * radius;
        const float s = std::sin(angle) * radius;
        const Vec3 pt{
            center.x + axisU.x * c + axisV.x * s,
            center.y + axisU.y * c + axisV.y * s,
            center.z + axisU.z * c + axisV.z * s,
        };
        if (i > 0) segs.emplace_back(prev, pt);
        prev = pt;
    }

    const float crossHalf = radius * 0.45f;
    segs.emplace_back(
        Vec3{center.x - axisU.x * crossHalf, center.y - axisU.y * crossHalf, center.z - axisU.z * crossHalf},
        Vec3{center.x + axisU.x * crossHalf, center.y + axisU.y * crossHalf, center.z + axisU.z * crossHalf});
    segs.emplace_back(
        Vec3{center.x - axisV.x * crossHalf, center.y - axisV.y * crossHalf, center.z - axisV.z * crossHalf},
        Vec3{center.x + axisV.x * crossHalf, center.y + axisV.y * crossHalf, center.z + axisV.z * crossHalf});
    return segs;
}

// Builds a camera-facing targeting diamond + crosshair at an entity impact point.
inline std::vector<std::pair<Vec3, Vec3>> buildEntityImpactMarker(const Vec3& hitPos,
                                                                  const Vec3& camera,
                                                                  float radius = 0.22f) {
    std::vector<std::pair<Vec3, Vec3>> segs;
    if (radius <= 1e-4f) return segs;

    Vec3 right{};
    Vec3 up{};
    thicklines::cameraPlaneBasis(hitPos, camera, right, up);

    const Vec3 top{hitPos.x + up.x * radius, hitPos.y + up.y * radius, hitPos.z + up.z * radius};
    const Vec3 bottom{hitPos.x - up.x * radius, hitPos.y - up.y * radius, hitPos.z - up.z * radius};
    const Vec3 left{hitPos.x - right.x * radius, hitPos.y - right.y * radius, hitPos.z - right.z * radius};
    const Vec3 rightPt{hitPos.x + right.x * radius, hitPos.y + right.y * radius, hitPos.z + right.z * radius};

    segs.reserve(6);
    segs.emplace_back(top, rightPt);
    segs.emplace_back(rightPt, bottom);
    segs.emplace_back(bottom, left);
    segs.emplace_back(left, top);
    segs.emplace_back(
        Vec3{hitPos.x - right.x * (radius * 0.45f), hitPos.y - right.y * (radius * 0.45f), hitPos.z - right.z * (radius * 0.45f)},
        Vec3{hitPos.x + right.x * (radius * 0.45f), hitPos.y + right.y * (radius * 0.45f), hitPos.z + right.z * (radius * 0.45f)});
    segs.emplace_back(
        Vec3{hitPos.x - up.x * (radius * 0.45f), hitPos.y - up.y * (radius * 0.45f), hitPos.z - up.z * (radius * 0.45f)},
        Vec3{hitPos.x + up.x * (radius * 0.45f), hitPos.y + up.y * (radius * 0.45f), hitPos.z + up.z * (radius * 0.45f)});
    return segs;
}

// Fail-closed local-world gate that allows Trajectory Preview ONLY while an
// in-process integrated server (`ServerPlayer`) is actively ticking alongside
// the client's `LocalPlayer`. Remote multiplayer servers (featured servers,
// external/BDS/Geyser/PocketMine servers, Realms, friends' worlds, and remote
// LAN servers) never instantiate a `ServerPlayer` inside the client process,
// so the gate stays closed across every network transport (RakNet and
// NetherNet/WebRTC) and even at 0 ms ping.
class LocalWorldGate {
public:
    static constexpr int kMaxLocalTicksWithoutServer = 60;

    void onServerPlayerTick(const void* serverPlayer) {
        if (!serverPlayer) return;
        std::lock_guard lock(m_mutex);
        if (std::find(m_activeServerPlayers.begin(), m_activeServerPlayers.end(), serverPlayer) ==
            m_activeServerPlayers.end()) {
            m_activeServerPlayers.push_back(serverPlayer);
        }
        ++m_serverTickSeq;
        if (m_lastLocalLevel != nullptr && m_hasObservedLocalTick) {
            m_seenServerTickSeq = m_serverTickSeq;
            m_localTicksWithoutServer = 0;
            m_confirmed = true;
            m_allowed.store(true, std::memory_order_release);
        }
    }

    bool onServerPlayerDestroyed(const void* serverPlayer) {
        std::lock_guard lock(m_mutex);
        if (serverPlayer) {
            m_activeServerPlayers.erase(
                std::remove(m_activeServerPlayers.begin(), m_activeServerPlayers.end(), serverPlayer),
                m_activeServerPlayers.end());
        } else {
            m_activeServerPlayers.clear();
        }
        if (m_activeServerPlayers.empty()) {
            m_confirmed = false;
            m_localTicksWithoutServer = kMaxLocalTicksWithoutServer;
            m_allowed.store(false, std::memory_order_release);
            return true;
        }
        return false;
    }

    void onLevelDestroyed() {
        std::lock_guard lock(m_mutex);
        m_activeServerPlayers.clear();
        m_lastLocalLevel = nullptr;
        m_hasObservedLocalTick = false;
        m_seenServerTickSeq = m_serverTickSeq;
        m_localTicksWithoutServer = kMaxLocalTicksWithoutServer;
        m_confirmed = false;
        m_allowed.store(false, std::memory_order_release);
    }

    bool onLocalPlayerTick(const void* clientLevel) {
        std::lock_guard lock(m_mutex);
        if (!clientLevel) {
            m_confirmed = false;
            m_allowed.store(false, std::memory_order_release);
            return false;
        }

        if (m_lastLocalLevel != clientLevel) {
            const bool switchedFromPreviousLevel = (m_lastLocalLevel != nullptr);
            m_lastLocalLevel = clientLevel;
            m_hasObservedLocalTick = true;

            if (switchedFromPreviousLevel) {
                // Switched directly to a different ClientLevel* without a
                // prior LevelDtor callback: drop stale ServerPlayers and wait
                // for a fresh ServerPlayer tick from the new world.
                m_activeServerPlayers.clear();
                m_seenServerTickSeq = m_serverTickSeq;
                m_localTicksWithoutServer = kMaxLocalTicksWithoutServer;
                m_confirmed = false;
            } else if (!m_activeServerPlayers.empty() && m_serverTickSeq != m_seenServerTickSeq) {
                m_seenServerTickSeq = m_serverTickSeq;
                m_localTicksWithoutServer = 0;
                m_confirmed = true;
            } else {
                m_seenServerTickSeq = m_serverTickSeq;
                m_localTicksWithoutServer = kMaxLocalTicksWithoutServer;
                m_confirmed = false;
            }

            const bool allowed = m_confirmed && !m_activeServerPlayers.empty();
            m_allowed.store(allowed, std::memory_order_release);
            return allowed;
        }

        m_hasObservedLocalTick = true;
        if (m_serverTickSeq != m_seenServerTickSeq && !m_activeServerPlayers.empty()) {
            m_seenServerTickSeq = m_serverTickSeq;
            m_localTicksWithoutServer = 0;
            m_confirmed = true;
        } else if (m_activeServerPlayers.empty()) {
            m_confirmed = false;
            m_localTicksWithoutServer = kMaxLocalTicksWithoutServer;
        } else {
            if (m_localTicksWithoutServer < kMaxLocalTicksWithoutServer) {
                ++m_localTicksWithoutServer;
            }
            if (m_localTicksWithoutServer >= kMaxLocalTicksWithoutServer) {
                m_confirmed = false;
            }
        }

        const bool allowed = m_confirmed && !m_activeServerPlayers.empty();
        m_allowed.store(allowed, std::memory_order_release);
        return allowed;
    }

    bool isAllowed() const noexcept {
        return m_allowed.load(std::memory_order_acquire);
    }

    void reset() {
        std::lock_guard lock(m_mutex);
        m_activeServerPlayers.clear();
        m_lastLocalLevel = nullptr;
        m_hasObservedLocalTick = false;
        m_serverTickSeq = 0;
        m_seenServerTickSeq = 0;
        m_localTicksWithoutServer = kMaxLocalTicksWithoutServer;
        m_confirmed = false;
        m_allowed.store(false, std::memory_order_release);
    }

private:
    mutable std::mutex m_mutex;
    std::vector<const void*> m_activeServerPlayers;
    const void* m_lastLocalLevel = nullptr;
    bool m_hasObservedLocalTick = false;
    std::uint64_t m_serverTickSeq = 0;
    std::uint64_t m_seenServerTickSeq = 0;
    int m_localTicksWithoutServer = kMaxLocalTicksWithoutServer;
    bool m_confirmed = false;
    std::atomic<bool> m_allowed{false};
};

} // namespace trajectory
