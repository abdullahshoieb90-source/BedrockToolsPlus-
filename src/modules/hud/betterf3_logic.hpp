#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

namespace bedrocktools::betterf3 {

// ---------------------------------------------------------------------------
// Authentic BetterF3 color palette (TreyRuffy/BetterF3 defaults, 0xRRGGBB).
// ---------------------------------------------------------------------------
inline constexpr std::uint32_t kColorMinecraftName  = 0xA0522Du; // Sienna
inline constexpr std::uint32_t kColorMinecraftValue = 0x00AA00u; // Dark Green

inline constexpr std::uint32_t kColorFpsHigh        = 0x55FF55u; // Green (>= 60 fps)
inline constexpr std::uint32_t kColorFpsMedium      = 0xFFFF55u; // Yellow (30..59 fps)
inline constexpr std::uint32_t kColorFpsLow         = 0xFF5555u; // Red (< 30 fps)

inline constexpr std::uint32_t kColorCoordsName     = 0xFF5555u; // Red
inline constexpr std::uint32_t kColorCoordX         = 0xFF5555u; // Red
inline constexpr std::uint32_t kColorCoordY         = 0x55FF55u; // Green
inline constexpr std::uint32_t kColorCoordZ         = 0x55FFFFu; // Aqua

inline constexpr std::uint32_t kColorLocationName   = 0x00AA00u; // Dark Green
inline constexpr std::uint32_t kColorLocationValue  = 0x55FFFFu; // Aqua

inline constexpr std::uint32_t kColorGraphicsName   = 0xFFAA00u; // Gold
inline constexpr std::uint32_t kColorGraphicsValue  = 0x55FFFFu; // Aqua

inline constexpr std::uint32_t kColorChunksName     = 0x00AAFFu; // Sky Blue
inline constexpr std::uint32_t kColorChunksValue    = 0xFFFF55u; // Yellow

inline constexpr std::uint32_t kColorEntityName     = 0xFF5555u; // Red
inline constexpr std::uint32_t kColorEntityValue    = 0xFFFF55u; // Yellow
inline constexpr std::uint32_t kColorEntityTotal    = 0xFFAA00u; // Gold

inline constexpr std::uint32_t kColorServerName     = 0xAAAAAAu; // Gray
inline constexpr std::uint32_t kColorServerValue    = 0xFFFF55u; // Yellow

inline constexpr std::uint32_t kColorSystemName     = 0xFFAA00u; // Gold
inline constexpr std::uint32_t kColorSystemValue    = 0x55FFFFu; // Aqua

inline constexpr std::uint32_t kColorTargetName     = 0x00AAFFu; // Sky Blue
inline constexpr std::uint32_t kColorTargetValue    = 0xFFFF55u; // Yellow

inline constexpr std::uint32_t kColorDefaultBgRgb   = 0x505050u; // BetterF3 0x6F505050
inline constexpr float         kDefaultBgOpacity    = 0.44f;

inline constexpr int kAndroidKeyCodeF3 = 133;

// ---------------------------------------------------------------------------
// Exact 1/8-em glyph advance widths extracted from resources/minecraft.ttf
// for printable ASCII characters 0x20 (' ') .. 0x7E ('~').
// Every glyph advance in minecraft.ttf is an exact multiple of unitsPerEm / 8.
// ---------------------------------------------------------------------------
inline constexpr std::array<std::uint8_t, 95> kMinecraftGlyphEighths{{
    2, 2, 4, 6, 6, 6, 6, 2, 5, 5, 5, 6, 2, 6, 2, 6,
    6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 2, 2, 5, 6, 5, 6,
    7, 6, 6, 6, 6, 6, 6, 6, 6, 4, 6, 6, 6, 6, 6, 6,
    6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 4, 6, 4, 6, 6,
    3, 6, 6, 6, 6, 6, 5, 6, 6, 2, 6, 5, 3, 6, 6, 6,
    6, 6, 6, 6, 4, 6, 6, 6, 6, 6, 6, 5, 2, 5, 7,
}};

inline float measureTextWidth(std::string_view text, float fontSize) noexcept {
    if (text.empty() || !(fontSize > 0.0f)) return 0.0f;
    std::uint32_t totalEighths = 0;
    for (unsigned char ch : text) {
        if (ch >= 32u && ch <= 126u) {
            totalEighths += kMinecraftGlyphEighths[ch - 32u];
        } else if (ch >= 0xC0u || ch < 0x80u) {
            // Count UTF-8 lead bytes (skip continuation bytes 0x80..0xBF).
            totalEighths += 6u;
        }
    }
    return static_cast<float>(totalEighths) * (fontSize * 0.125f);
}

inline std::uint32_t withAlpha(std::uint32_t rgb, float alpha) noexcept {
    const float clamped = std::clamp(alpha, 0.0f, 1.0f);
    const auto a = static_cast<std::uint32_t>(std::lround(clamped * 255.0f)) & 0xFFu;
    return (a << 24) | (rgb & 0x00FFFFFFu);
}

// Minecraft's canonical drop-shadow color: (color & 0xFCFCFC) >> 2, preserving alpha.
inline std::uint32_t shadowColor(std::uint32_t argb) noexcept {
    const std::uint32_t alpha = argb & 0xFF000000u;
    const std::uint32_t rgb = (argb & 0x00FCFCFCu) >> 2;
    return alpha | rgb;
}

inline std::uint32_t parseHexRgb(std::string_view text, std::uint32_t fallback) noexcept {
    if (!text.empty() && text.front() == '#') text.remove_prefix(1);
    if (text.size() == 8) text.remove_prefix(2); // accept #AARRGGBB -> RRGGBB
    if (text.size() != 6) return fallback & 0x00FFFFFFu;
    std::uint32_t out = 0;
    for (char c : text) {
        std::uint32_t digit = 0;
        if (c >= '0' && c <= '9') digit = static_cast<std::uint32_t>(c - '0');
        else if (c >= 'a' && c <= 'f') digit = static_cast<std::uint32_t>(10 + c - 'a');
        else if (c >= 'A' && c <= 'F') digit = static_cast<std::uint32_t>(10 + c - 'A');
        else return fallback & 0x00FFFFFFu;
        out = (out << 4) | digit;
    }
    return out & 0x00FFFFFFu;
}

inline std::string formatHexRgb(std::uint32_t rgb) {
    char buf[16];
    std::snprintf(buf, sizeof(buf), "#%06X", rgb & 0x00FFFFFFu);
    return std::string(buf);
}

// ---------------------------------------------------------------------------
// FPS & frame-time ring buffer (current FPS, 1% low FPS, average ms).
// ---------------------------------------------------------------------------
class FpsTracker {
public:
    static constexpr std::size_t kCapacity = 128;

    void reset() noexcept {
        mCount = 0;
        mCursor = 0;
        mCurrentFps = 0;
        mOnePercentLowFps = 0;
        mFrameMs = 0.0f;
    }

    void recordFrame(float dtSeconds) noexcept {
        if (!std::isfinite(dtSeconds) || dtSeconds <= 0.0001f || dtSeconds > 2.0f) return;
        mSamples[mCursor] = dtSeconds;
        mCursor = (mCursor + 1) % kCapacity;
        if (mCount < kCapacity) ++mCount;

        // Compute average frame time over the recent window (up to ~1s or kCapacity).
        float sum = 0.0f;
        std::size_t used = 0;
        std::array<float, kCapacity> sorted{};
        for (std::size_t i = 0; i < mCount; ++i) {
            const std::size_t idx = (mCursor + kCapacity - 1 - i) % kCapacity;
            const float s = mSamples[idx];
            sorted[used] = s;
            sum += s;
            ++used;
            if (sum >= 1.0f && used >= 12) break;
        }
        if (used == 0 || !(sum > 0.0f)) return;

        const float avgDt = sum / static_cast<float>(used);
        mFrameMs = avgDt * 1000.0f;
        mCurrentFps = static_cast<int>(std::lround(1.0f / avgDt));

        // 1% low FPS = reciprocal of the 99th-percentile slowest frame time.
        std::sort(sorted.begin(), sorted.begin() + static_cast<std::ptrdiff_t>(used));
        const std::size_t p99Index = std::min(used - 1, (used * 99) / 100);
        const float slowDt = sorted[p99Index];
        mOnePercentLowFps = slowDt > 0.0001f
            ? static_cast<int>(std::lround(1.0f / slowDt))
            : mCurrentFps;
    }

    int currentFps() const noexcept { return mCurrentFps; }
    int onePercentLowFps() const noexcept { return mOnePercentLowFps; }
    float frameMs() const noexcept { return mFrameMs; }

private:
    std::array<float, kCapacity> mSamples{};
    std::size_t mCount = 0;
    std::size_t mCursor = 0;
    int mCurrentFps = 0;
    int mOnePercentLowFps = 0;
    float mFrameMs = 0.0f;
};

inline std::uint32_t fpsColor(int fps) noexcept {
    if (fps >= 60) return kColorFpsHigh;
    if (fps >= 30) return kColorFpsMedium;
    return kColorFpsLow;
}

inline std::uint32_t memoryUsageColor(float percent, bool colorToggle) noexcept {
    if (!colorToggle) return kColorSystemValue;
    if (percent >= 85.0f) return kColorFpsLow;
    if (percent >= 60.0f) return kColorFpsMedium;
    return kColorFpsHigh;
}

// ---------------------------------------------------------------------------
// BetterF3 slide-in / slide-out animation controller.
// ---------------------------------------------------------------------------
struct SlideAnimator {
    float progress = 0.0f; // 0 = hidden off-screen, 1 = fully visible

    float update(bool targetOpen, float dtSeconds, bool enabled, float speed) noexcept {
        const float target = targetOpen ? 1.0f : 0.0f;
        if (!enabled) {
            progress = target;
            return progress;
        }
        const float clampedDt = std::clamp(dtSeconds, 0.0f, 0.1f);
        const float clampedSpeed = std::clamp(speed, 0.2f, 3.0f);
        const float step = clampedDt * clampedSpeed * 5.0f;
        if (progress < target) {
            progress = std::min(target, progress + step);
        } else if (progress > target) {
            progress = std::max(target, progress - step);
        }
        return eased();
    }

    float eased() const noexcept {
        const float t = std::clamp(progress, 0.0f, 1.0f);
        const float inv = 1.0f - t;
        return 1.0f - inv * inv * inv; // cubic ease-out
    }

    bool visible() const noexcept { return progress > 0.001f; }
};

// ---------------------------------------------------------------------------
// World & coordinate formatting helpers.
// ---------------------------------------------------------------------------
struct ChunkCoords {
    int bx = 0, by = 0, bz = 0;
    int cx = 0, cy = 0, cz = 0;
    int rx = 0, ry = 0, rz = 0;
    int regionX = 0, regionZ = 0;
};

inline int floorDiv16(int v) noexcept {
    return (v >= 0) ? (v >> 4) : -(((-v - 1) >> 4) + 1);
}

inline int floorDiv32(int v) noexcept {
    return (v >= 0) ? (v >> 5) : -(((-v - 1) >> 5) + 1);
}

inline ChunkCoords computeChunkCoords(float x, float y, float z) noexcept {
    ChunkCoords out{};
    out.bx = static_cast<int>(std::floor(x));
    out.by = static_cast<int>(std::floor(y));
    out.bz = static_cast<int>(std::floor(z));
    out.cx = floorDiv16(out.bx);
    out.cy = floorDiv16(out.by);
    out.cz = floorDiv16(out.bz);
    out.rx = out.bx & 15;
    out.ry = out.by & 15;
    out.rz = out.bz & 15;
    out.regionX = floorDiv32(out.cx);
    out.regionZ = floorDiv32(out.cz);
    return out;
}

inline float wrapYaw(float yawDeg) noexcept {
    if (!std::isfinite(yawDeg)) return 0.0f;
    float y = std::fmod(yawDeg, 360.0f);
    if (y >= 180.0f) y -= 360.0f;
    if (y < -180.0f) y += 360.0f;
    return y;
}

struct FacingInfo {
    const char* direction = "South";
    const char* axis = "Towards positive Z";
};

// Minecraft yaw convention: 0 = South (+Z), 90 = West (-X), +-180 = North (-Z), -90 = East (+X).
inline FacingInfo facingFromYaw(float yawDeg) noexcept {
    const float y = wrapYaw(yawDeg);
    if (y >= -45.0f && y < 45.0f)   return {"South", "Towards positive Z"};
    if (y >= 45.0f && y < 135.0f)   return {"West",  "Towards negative X"};
    if (y >= -135.0f && y < -45.0f) return {"East",  "Towards positive X"};
    return {"North", "Towards negative Z"};
}

inline const char* dimensionName(int dimId) noexcept {
    switch (dimId) {
        case 0:  return "minecraft:overworld";
        case 1:  return "minecraft:the_nether";
        case 2:  return "minecraft:the_end";
        default: return "minecraft:custom";
    }
}

inline const char* blockFaceName(int face) noexcept {
    switch (face) {
        case 0:  return "Down";
        case 1:  return "Up";
        case 2:  return "North";
        case 3:  return "South";
        case 4:  return "West";
        case 5:  return "East";
        default: return "Unknown";
    }
}

inline const char* perspectiveName(int perspective) noexcept {
    switch (perspective) {
        case 0:  return "First Person";
        case 1:  return "Third Person (Back)";
        case 2:  return "Third Person (Front)";
        default: return "Unknown";
    }
}

// Invert Bedrock's BrightnessRamp: b = ambient + (1 - ambient) * (f / (3 - 2*f)), f = L / 15.
inline int brightnessToLightLevel(float brightness, int dimId) noexcept {
    if (!std::isfinite(brightness)) return 0;
    const float ambient = (dimId == 1) ? 0.1f : 0.0f;
    float norm = (brightness - ambient) / (1.0f - ambient);
    norm = std::clamp(norm, 0.0f, 1.0f);
    const float f = (3.0f * norm) / (1.0f + 2.0f * norm);
    return std::clamp(static_cast<int>(std::lround(f * 15.0f)), 0, 15);
}

struct WorldClock {
    int days = 0;
    int dayTicks = 0;
    int hour = 6;
    int minute = 0;
};

inline WorldClock computeWorldClock(std::int64_t totalTicks) noexcept {
    if (totalTicks < 0) totalTicks = 0;
    WorldClock out{};
    out.days = static_cast<int>(totalTicks / 24000);
    out.dayTicks = static_cast<int>(totalTicks % 24000);
    // Tick 0 = 06:00, Tick 6000 = 12:00, Tick 12000 = 18:00, Tick 18000 = 00:00.
    const int shifted = (out.dayTicks + 6000) % 24000;
    out.hour = shifted / 1000;
    out.minute = ((shifted % 1000) * 60) / 1000;
    return out;
}

inline const char* weatherName(float rainLevel, float lightningLevel) noexcept {
    if (lightningLevel > 0.2f) return "Thunder";
    if (rainLevel > 0.2f) return "Rain";
    return "Clear";
}

inline std::string formatBiomeId(std::string_view raw) {
    if (raw.empty()) return {};
    if (raw.find(':') != std::string_view::npos) return std::string(raw);
    return std::string("minecraft:") + std::string(raw);
}

// ---------------------------------------------------------------------------
// Configuration & Snapshot structs
// ---------------------------------------------------------------------------
struct Config {
    bool autoStart = true;
    bool showF3Button = true;
    bool shadowText = true;
    bool spaceModules = true;
    bool enableAnimations = true;
    float animationSpeed = 1.0f;
    float fontScale = 1.0f;
    std::uint32_t backgroundColorRgb = kColorDefaultBgRgb;
    float backgroundOpacity = kDefaultBgOpacity;
    bool hideInContainer = true;
    bool memoryColorToggle = true;

    // Individual BetterF3 module toggles.
    bool showMinecraft = true;
    bool showFps = true;
    bool showCoords = true;
    bool showLocation = true;
    bool showEntities = true;
    bool showServer = true;
    bool showGraphics = true;
    bool showSystem = true;
    bool showTarget = true;
};

struct DebugSnapshot {
    // Version
    std::string minecraftVersion = "1.26.60";

    // Performance
    int fps = 0;
    int onePercentLowFps = 0;
    float frameMs = 0.0f;

    // Player / Coordinates
    bool hasPlayer = false;
    float posX = 0.0f, posY = 0.0f, posZ = 0.0f;
    float velX = 0.0f, velY = 0.0f, velZ = 0.0f; // blocks / sec
    float yaw = 0.0f, pitch = 0.0f;

    // Location
    int dimensionId = 0;
    bool hasLight = false;
    int lightLevel = 0;
    float brightness = 0.0f;
    bool hasHighestBlock = false;
    int highestBlockY = 0;
    std::string biomeId;
    bool hasBiomeTemp = false;
    float biomeTemp = 0.0f;
    bool hasWorldTime = false;
    std::int64_t worldTicks = 0;
    bool hasWeather = false;
    float rainLevel = 0.0f;
    float lightningLevel = 0.0f;

    // Entities (nearby sorted scan)
    bool hasEntities = false;
    int entityTotal = 0;
    int entityPlayers = 0;
    int entityMonsters = 0;
    int entityCreatures = 0;
    int entityItems = 0;
    int entityProjectiles = 0;

    // Server / Network
    bool isIntegratedServer = false;
    bool hasServerTickMs = false;
    float serverTickMs = 0.0f;
    bool hasClientTickMs = false;
    float clientTickMs = 0.0f;
    bool hasPing = false;
    int pingMs = 0;
    int packetsSentPerSec = 0;

    // Graphics
    bool hasFov = false;
    float fov = 70.0f;
    bool hasPerspective = false;
    int perspective = 0;
    bool hasRenderDistance = false;
    int renderDistanceChunks = 0;
    float guiScale = 1.0f;

    // System
    std::string clockText;
    std::string osLabel = "Android ARM64";
    std::uint64_t memUsedMb = 0;
    std::uint64_t memTotalMb = 0;
    std::uint64_t processRssMb = 0;
    int cpuCores = 0;
    std::string cpuModel;
    int displayWidth = 0;
    int displayHeight = 0;
    std::string gpuRenderer;
    std::string glVersion;

    // Targeted Block & Entity
    bool hasTargetedBlock = false;
    int targetBlockX = 0, targetBlockY = 0, targetBlockZ = 0;
    int targetBlockFace = 0;
    std::string targetBlockId;
    int targetBlockLight = 0;

    bool hasTargetedEntity = false;
    std::string targetEntityName;
    std::string targetEntityType;
    float targetEntityDistance = 0.0f;
    bool hasTargetEntityHealth = false;
    float targetEntityHealth = 0.0f;
};

// ---------------------------------------------------------------------------
// Multi-colored text line model
// ---------------------------------------------------------------------------
struct DebugSpan {
    std::string text;
    std::uint32_t rgb = 0xFFFFFFu;
};

struct DebugLine {
    std::vector<DebugSpan> spans;

    bool empty() const noexcept { return spans.empty(); }

    void add(std::string text, std::uint32_t rgb) {
        if (text.empty()) return;
        spans.push_back(DebugSpan{std::move(text), rgb & 0x00FFFFFFu});
    }

    float measureWidth(float fontSize) const noexcept {
        float w = 0.0f;
        for (const auto& s : spans) w += measureTextWidth(s.text, fontSize);
        return w;
    }

    std::string plainText() const {
        std::string out;
        for (const auto& s : spans) out += s.text;
        return out;
    }
};

inline DebugLine makeKeyValueLine(std::string name, std::uint32_t nameRgb,
                                  std::string value, std::uint32_t valueRgb) {
    DebugLine line;
    line.add(std::move(name) + ": ", nameRgb);
    line.add(std::move(value), valueRgb);
    return line;
}

inline void appendModuleSpacer(std::vector<DebugLine>& lines, bool spaceModules) {
    if (spaceModules && !lines.empty() && !lines.back().empty()) {
        lines.emplace_back();
    }
}

// ---------------------------------------------------------------------------
// Left & right column builders (authentic BetterF3 layout)
// ---------------------------------------------------------------------------
inline std::vector<DebugLine> buildLeftLines(const DebugSnapshot& s, const Config& cfg) {
    std::vector<DebugLine> lines;
    lines.reserve(32);

    // 1. Minecraft Module
    if (cfg.showMinecraft) {
        DebugLine line;
        line.add("Minecraft ", kColorMinecraftName);
        std::string ver = s.minecraftVersion.empty() ? "1.26.60" : s.minecraftVersion;
        line.add(ver + " (Bedrock)", kColorMinecraftValue);
        lines.push_back(std::move(line));
    }

    // 2. FPS Module
    if (cfg.showFps) {
        appendModuleSpacer(lines, cfg.spaceModules);
        char buf[96];
        if (s.onePercentLowFps > 0 && s.frameMs > 0.0f) {
            std::snprintf(buf, sizeof(buf), "%d fps (1%% low: %d | %.1f ms)",
                          s.fps, s.onePercentLowFps, s.frameMs);
        } else {
            std::snprintf(buf, sizeof(buf), "%d fps", s.fps);
        }
        DebugLine line;
        line.add(buf, fpsColor(s.fps));
        lines.push_back(std::move(line));
    }

    // 3. Coordinates Module
    if (cfg.showCoords && s.hasPlayer) {
        appendModuleSpacer(lines, cfg.spaceModules);
        const ChunkCoords cc = computeChunkCoords(s.posX, s.posY, s.posZ);

        char sx[32], sy[32], sz[32];
        {
            std::snprintf(sx, sizeof(sx), "%.3f", s.posX);
            std::snprintf(sy, sizeof(sy), "%.3f", s.posY);
            std::snprintf(sz, sizeof(sz), "%.3f", s.posZ);
            DebugLine line;
            line.add("XYZ: ", kColorCoordsName);
            line.add(std::string(sx) + "  ", kColorCoordX);
            line.add(std::string(sy) + "  ", kColorCoordY);
            line.add(sz, kColorCoordZ);
            lines.push_back(std::move(line));
        }
        {
            std::snprintf(sx, sizeof(sx), "%d", cc.bx);
            std::snprintf(sy, sizeof(sy), "%d", cc.by);
            std::snprintf(sz, sizeof(sz), "%d", cc.bz);
            DebugLine line;
            line.add("Block: ", kColorCoordsName);
            line.add(std::string(sx) + "  ", kColorCoordX);
            line.add(std::string(sy) + "  ", kColorCoordY);
            line.add(sz, kColorCoordZ);
            lines.push_back(std::move(line));
        }
        {
            std::snprintf(sx, sizeof(sx), "%d", cc.rx);
            std::snprintf(sy, sizeof(sy), "%d", cc.ry);
            std::snprintf(sz, sizeof(sz), "%d", cc.rz);
            DebugLine line;
            line.add("Chunk Relative: ", kColorCoordsName);
            line.add(std::string(sx) + "  ", kColorCoordX);
            line.add(std::string(sy) + "  ", kColorCoordY);
            line.add(sz, kColorCoordZ);
            lines.push_back(std::move(line));
        }
        {
            std::snprintf(sx, sizeof(sx), "%d", cc.cx);
            std::snprintf(sy, sizeof(sy), "%d", cc.cy);
            std::snprintf(sz, sizeof(sz), "%d", cc.cz);
            DebugLine line;
            line.add("Chunk: ", kColorCoordsName);
            line.add(std::string(sx) + "  ", kColorCoordX);
            line.add(std::string(sy) + "  ", kColorCoordY);
            line.add(sz, kColorCoordZ);
            lines.push_back(std::move(line));
        }
        {
            const float horiz = std::sqrt(s.velX * s.velX + s.velZ * s.velZ);
            const float absVel = std::sqrt(s.velX * s.velX + s.velY * s.velY + s.velZ * s.velZ);
            char vbuf[64];
            std::snprintf(vbuf, sizeof(vbuf), "%.2f m/s (H: %.2f)", absVel, horiz);
            lines.push_back(makeKeyValueLine("Velocity", kColorCoordsName, vbuf, kColorLocationValue));
        }
    }

    // 4. Location Module
    if (cfg.showLocation && s.hasPlayer) {
        appendModuleSpacer(lines, cfg.spaceModules);
        lines.push_back(makeKeyValueLine(
            "Dimension", kColorLocationName, dimensionName(s.dimensionId), kColorLocationValue));

        const FacingInfo facing = facingFromYaw(s.yaw);
        lines.push_back(makeKeyValueLine(
            "Facing", kColorLocationName,
            std::string(facing.direction) + " (" + facing.axis + ")",
            kColorLocationValue));

        {
            char rbuf[64];
            std::snprintf(rbuf, sizeof(rbuf), "Yaw: %.1f  Pitch: %.1f", wrapYaw(s.yaw), s.pitch);
            lines.push_back(makeKeyValueLine("Rotation", kColorLocationName, rbuf, kColorLocationValue));
        }
        if (!s.biomeId.empty()) {
            std::string bval = formatBiomeId(s.biomeId);
            if (s.hasBiomeTemp && std::isfinite(s.biomeTemp)) {
                char tbuf[32];
                std::snprintf(tbuf, sizeof(tbuf), " (%.2f)", s.biomeTemp);
                bval += tbuf;
            }
            lines.push_back(makeKeyValueLine("Biome", kColorLocationName, std::move(bval), kColorLocationValue));
        }
        if (s.hasLight) {
            char lbuf[48];
            std::snprintf(lbuf, sizeof(lbuf), "%d (%.0f%%)", s.lightLevel, std::clamp(s.brightness, 0.0f, 1.0f) * 100.0f);
            lines.push_back(makeKeyValueLine("Light", kColorLocationName, lbuf, kColorLocationValue));
        }
        if (s.hasHighestBlock) {
            lines.push_back(makeKeyValueLine(
                "Highest Block", kColorLocationName, std::to_string(s.highestBlockY), kColorLocationValue));
        }
        if (s.hasWorldTime) {
            const WorldClock wc = computeWorldClock(s.worldTicks);
            char tbuf[64];
            std::snprintf(tbuf, sizeof(tbuf), "Day %d (%02d:%02d | %d ticks)",
                          wc.days, wc.hour, wc.minute, wc.dayTicks);
            lines.push_back(makeKeyValueLine("World Time", kColorLocationName, tbuf, kColorLocationValue));
        }
        if (s.hasWeather) {
            lines.push_back(makeKeyValueLine(
                "Weather", kColorLocationName, weatherName(s.rainLevel, s.lightningLevel), kColorLocationValue));
        }
    }

    // 5. Entities Module
    if (cfg.showEntities && s.hasEntities) {
        appendModuleSpacer(lines, cfg.spaceModules);
        {
            DebugLine line;
            line.add("Entities (Nearby): ", kColorEntityName);
            line.add(std::to_string(s.entityTotal), kColorEntityTotal);
            lines.push_back(std::move(line));
        }
        {
            char ebuf[96];
            std::snprintf(ebuf, sizeof(ebuf), "P:%d  M:%d  C:%d  I:%d",
                          s.entityPlayers, s.entityMonsters, s.entityCreatures, s.entityItems);
            lines.push_back(makeKeyValueLine("Breakdown", kColorEntityName, ebuf, kColorEntityValue));
        }
    }

    // 6. Server / Network Module
    if (cfg.showServer && s.hasPlayer) {
        appendModuleSpacer(lines, cfg.spaceModules);
        {
            char sbuf[80];
            if (s.isIntegratedServer) {
                if (s.hasServerTickMs) {
                    std::snprintf(sbuf, sizeof(sbuf), "Integrated Server at %.1f ms ticks", s.serverTickMs);
                } else {
                    std::snprintf(sbuf, sizeof(sbuf), "Integrated Server");
                }
            } else {
                std::snprintf(sbuf, sizeof(sbuf), "Multiplayer Server");
            }
            DebugLine line;
            line.add(sbuf, kColorServerName);
            lines.push_back(std::move(line));
        }
        if (s.hasPing) {
            lines.push_back(makeKeyValueLine(
                "Ping", kColorServerName, std::to_string(s.pingMs) + " ms", kColorServerValue));
        }
        if (s.hasClientTickMs) {
            char cbuf[32];
            std::snprintf(cbuf, sizeof(cbuf), "%.1f ms", s.clientTickMs);
            lines.push_back(makeKeyValueLine("Client Tick", kColorServerName, cbuf, kColorServerValue));
        }
        lines.push_back(makeKeyValueLine(
            "Packets Sent", kColorServerName, std::to_string(s.packetsSentPerSec) + "/s", kColorServerValue));
    }

    // 7. Graphics Module
    if (cfg.showGraphics) {
        appendModuleSpacer(lines, cfg.spaceModules);
        if (s.hasFov) {
            char fbuf[32];
            std::snprintf(fbuf, sizeof(fbuf), "%.1f deg", s.fov);
            lines.push_back(makeKeyValueLine("FOV", kColorGraphicsName, fbuf, kColorGraphicsValue));
        }
        if (s.hasPerspective) {
            lines.push_back(makeKeyValueLine(
                "Perspective", kColorGraphicsName, perspectiveName(s.perspective), kColorGraphicsValue));
        }
        if (s.hasRenderDistance && s.renderDistanceChunks > 0) {
            lines.push_back(makeKeyValueLine(
                "Render Distance", kColorGraphicsName,
                std::to_string(s.renderDistanceChunks) + " chunks", kColorGraphicsValue));
        }
        if (s.guiScale > 0.0f) {
            char gbuf[24];
            std::snprintf(gbuf, sizeof(gbuf), "%.1fx", s.guiScale);
            lines.push_back(makeKeyValueLine("GUI Scale", kColorGraphicsName, gbuf, kColorGraphicsValue));
        }
    }

    return lines;
}

inline std::vector<DebugLine> buildRightLines(const DebugSnapshot& s, const Config& cfg) {
    std::vector<DebugLine> lines;
    lines.reserve(24);

    // 1. System Module
    if (cfg.showSystem) {
        if (!s.clockText.empty()) {
            lines.push_back(makeKeyValueLine("Current Time", kColorSystemName, s.clockText, kColorSystemValue));
        }
        if (!s.osLabel.empty()) {
            lines.push_back(makeKeyValueLine("System", kColorSystemName, s.osLabel, kColorSystemValue));
        }
        if (s.memTotalMb > 0) {
            const float pct = std::clamp(
                (static_cast<float>(s.memUsedMb) / static_cast<float>(s.memTotalMb)) * 100.0f,
                0.0f, 100.0f);
            char mbuf[64];
            std::snprintf(mbuf, sizeof(mbuf), "%.0f%% %llu/%llu MB",
                          pct,
                          static_cast<unsigned long long>(s.memUsedMb),
                          static_cast<unsigned long long>(s.memTotalMb));
            lines.push_back(makeKeyValueLine(
                "Memory Usage", kColorSystemName, mbuf, memoryUsageColor(pct, cfg.memoryColorToggle)));
        }
        if (s.processRssMb > 0) {
            lines.push_back(makeKeyValueLine(
                "Allocated Memory", kColorSystemName,
                std::to_string(s.processRssMb) + " MB", kColorSystemValue));
        }
        if (s.cpuCores > 0) {
            std::string cpu = std::to_string(s.cpuCores) + "x";
            if (!s.cpuModel.empty()) cpu += " " + s.cpuModel;
            else cpu += " ARM64";
            lines.push_back(makeKeyValueLine("CPU", kColorSystemName, std::move(cpu), kColorSystemValue));
        }
        if (s.displayWidth > 0 && s.displayHeight > 0) {
            lines.push_back(makeKeyValueLine(
                "Display", kColorSystemName,
                std::to_string(s.displayWidth) + "x" + std::to_string(s.displayHeight),
                kColorSystemValue));
        }
        if (!s.gpuRenderer.empty()) {
            lines.push_back(makeKeyValueLine("GPU", kColorSystemName, s.gpuRenderer, kColorSystemValue));
        }
        if (!s.glVersion.empty()) {
            lines.push_back(makeKeyValueLine("Graphics API", kColorSystemName, s.glVersion, kColorSystemValue));
        }
    }

    // 2. Targeted Block & Entity Module
    if (cfg.showTarget && (s.hasTargetedBlock || s.hasTargetedEntity)) {
        appendModuleSpacer(lines, cfg.spaceModules);
        if (s.hasTargetedBlock) {
            char bbuf[64];
            std::snprintf(bbuf, sizeof(bbuf), "%d, %d, %d (%s)",
                          s.targetBlockX, s.targetBlockY, s.targetBlockZ,
                          blockFaceName(s.targetBlockFace));
            lines.push_back(makeKeyValueLine("Targeted Block", kColorTargetName, bbuf, kColorTargetValue));
            if (!s.targetBlockId.empty()) {
                lines.push_back(makeKeyValueLine("Block ID", kColorTargetName, s.targetBlockId, kColorTargetValue));
            }
            if (s.targetBlockLight > 0) {
                lines.push_back(makeKeyValueLine(
                    "Block Light", kColorTargetName, std::to_string(s.targetBlockLight), kColorTargetValue));
            }
        }
        if (s.hasTargetedEntity) {
            if (s.hasTargetedBlock) lines.emplace_back();
            std::string desc = !s.targetEntityName.empty()
                ? s.targetEntityName
                : (!s.targetEntityType.empty() ? s.targetEntityType : "Entity");
            char extra[64];
            if (s.hasTargetEntityHealth && s.targetEntityHealth > 0.0f) {
                std::snprintf(extra, sizeof(extra), " (%.1f HP | %.1fm)",
                              s.targetEntityHealth, s.targetEntityDistance);
            } else {
                std::snprintf(extra, sizeof(extra), " (%.1fm)", s.targetEntityDistance);
            }
            desc += extra;
            lines.push_back(makeKeyValueLine("Targeted Entity", kColorTargetName, std::move(desc), kColorTargetValue));
        }
    }

    return lines;
}

// ---------------------------------------------------------------------------
// Pure layout engine (host-testable, emitted directly into DrawCommands)
// ---------------------------------------------------------------------------
struct OverlayRect {
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;
    std::uint32_t color = 0;
};

struct OverlayText {
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;
    float size = 0.0f;
    std::uint32_t color = 0;
    std::string text;
};

struct LayoutOutput {
    std::vector<OverlayRect> rects;
    std::vector<OverlayText> texts;
};

inline LayoutOutput buildLayout(const std::vector<DebugLine>& leftLines,
                                const std::vector<DebugLine>& rightLines,
                                float surfaceWidth,
                                float surfaceHeight,
                                const Config& cfg,
                                float animEased) {
    LayoutOutput out;
    if (!(surfaceWidth > 16.0f) || !(surfaceHeight > 16.0f) || animEased <= 0.001f) {
        return out;
    }

    const float scale = std::clamp(cfg.fontScale, 0.5f, 2.5f);
    // Reference scale for landscape mobile/tablet overlays (~1080p baseline).
    const float baseFontSize = 14.0f * scale;
    const float lineHeight = std::ceil(baseFontSize * 1.38f);
    const float padX = std::max(3.0f, baseFontSize * 0.28f);
    const float marginX = std::max(6.0f, baseFontSize * 0.5f);
    const float marginY = std::max(6.0f, baseFontSize * 0.5f);
    const float shadowOffset = std::max(1.0f, baseFontSize * 0.09f);

    const float slidePx = std::min(surfaceWidth * 0.35f, 360.0f) * (1.0f - std::clamp(animEased, 0.0f, 1.0f));
    const float fadeAlpha = std::clamp(animEased, 0.0f, 1.0f);
    const std::uint32_t bgColor = withAlpha(cfg.backgroundColorRgb, cfg.backgroundOpacity * fadeAlpha);
    const bool drawBg = (cfg.backgroundOpacity * fadeAlpha) > 0.01f;

    auto emitColumn = [&](const std::vector<DebugLine>& col, bool rightAlign) {
        float y = marginY;
        for (const auto& line : col) {
            if (y + lineHeight > surfaceHeight - marginY * 0.5f) break;
            if (line.empty()) {
                y += lineHeight * 0.55f;
                continue;
            }
            const float textW = line.measureWidth(baseFontSize);
            if (!(textW > 0.0f)) {
                y += lineHeight;
                continue;
            }

            const float startX = rightAlign
                ? (surfaceWidth - marginX - textW - padX + slidePx)
                : (marginX + padX - slidePx);

            if (drawBg) {
                out.rects.push_back(OverlayRect{
                    startX - padX,
                    y,
                    textW + padX * 2.0f,
                    lineHeight,
                    bgColor
                });
            }

            float cursorX = startX;
            for (const auto& span : line.spans) {
                const float spanW = measureTextWidth(span.text, baseFontSize);
                const std::uint32_t fgColor = withAlpha(span.rgb, fadeAlpha);
                const float boxW = spanW + baseFontSize * 2.0f;

                if (cfg.shadowText) {
                    out.texts.push_back(OverlayText{
                        cursorX + shadowOffset,
                        y + shadowOffset,
                        boxW,
                        lineHeight,
                        baseFontSize,
                        shadowColor(fgColor),
                        span.text
                    });
                }
                out.texts.push_back(OverlayText{
                    cursorX,
                    y,
                    boxW,
                    lineHeight,
                    baseFontSize,
                    fgColor,
                    span.text
                });
                cursorX += spanW;
            }
            y += lineHeight;
        }
    };

    emitColumn(leftLines, false);
    emitColumn(rightLines, true);
    return out;
}

} // namespace bedrocktools::betterf3
