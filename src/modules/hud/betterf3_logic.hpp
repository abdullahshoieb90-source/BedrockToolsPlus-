#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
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

inline constexpr std::uint32_t kColorWhiteText      = 0xFFFFFFu; // Pure white (vanilla F3 style)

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
        float slowest = 0.0f;
        float secondSlowest = 0.0f;
        for (std::size_t i = 0; i < mCount; ++i) {
            const std::size_t idx = (mCursor + kCapacity - 1 - i) % kCapacity;
            const float s = mSamples[idx];
            if (s >= slowest) {
                secondSlowest = slowest;
                slowest = s;
            } else if (s > secondSlowest) {
                secondSlowest = s;
            }
            sum += s;
            ++used;
            if (sum >= 1.0f && used >= 12) break;
        }
        if (used == 0 || !(sum > 0.0f)) return;

        const float avgDt = sum / static_cast<float>(used);
        mFrameMs = avgDt * 1000.0f;
        mCurrentFps = static_cast<int>(std::lround(1.0f / avgDt));

        // For up to 128 samples, floor(n * 0.99) is the last index for
        // n <= 100, otherwise the second-last. Keep the two largest values
        // instead of sorting the whole window every rendered frame.
        static_assert(kCapacity < 200);
        const float slowDt = used <= 100 ? slowest : secondSlowest;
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

// Incremental highest-solid-block scan. Only the current tick's callback may
// access the world; no game pointer is dereferenced or retained for use later.
// Changing column/source/player/dimension drops the old answer immediately.
class HighestBlockScanner {
public:
    using Clock = std::chrono::steady_clock;
    static constexpr int kQueriesPerTick = 64;

    struct Column {
        const void* player;
        const void* source;
        int dimension;
        int x;
        int z;
        bool operator==(const Column&) const = default;
    };
    struct Result {
        bool hasHighest = false;
        int y = 0;
    };

    void reset() noexcept { *this = HighestBlockScanner{}; }

    template <class IsSolid>
    Result update(const Column& column, Clock::time_point now, IsSolid&& isSolid) {
        if (!mHasColumn || !(column == mColumn)) {
            mColumn = column;
            mHasColumn = true;
            mCompleted = false;
            mHasHighest = false;
            mScanning = false;
        }
        if (!mScanning && (!mCompleted || now < mFinishedAt ||
                           now - mFinishedAt >= std::chrono::seconds(2))) {
            mNextY = column.dimension == 1 ? 127 : 319;
            mMinY = column.dimension == 0 ? -64 : 0;
            mScanning = true;
        }
        int remaining = kQueriesPerTick;
        while (mScanning && remaining-- > 0) {
            const int y = mNextY--;
            if (isSolid(column.x, y, column.z)) {
                mHasHighest = true;
                mHighestY = y;
                mScanning = false;
            } else if (mNextY < mMinY) {
                mHasHighest = false;
                mScanning = false;
            }
            if (!mScanning) {
                mCompleted = true;
                mFinishedAt = now;
            }
        }
        return {mHasHighest, mHighestY};
    }

private:
    Column mColumn{};
    bool mHasColumn = false;
    bool mScanning = false;
    bool mCompleted = false;
    bool mHasHighest = false;
    int mHighestY = 0;
    int mNextY = 0;
    int mMinY = 0;
    Clock::time_point mFinishedAt{};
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
// Native Bedrock coordinates integration (hide forced server coordinates)
// ---------------------------------------------------------------------------
inline constexpr int kNativeCoordsAlwaysHide = 0; // Hide native coords whenever BetterF3 is enabled
inline constexpr int kNativeCoordsOnlyOnF3   = 1; // Hide native coords when F3 is closed; show when F3 is open
inline constexpr int kNativeCoordsVanilla    = 2; // Leave native coords untouched
inline constexpr int kNativeCoordsModeCount  = 3;

inline int safeNativeCoordsMode(int mode) noexcept {
    return (mode >= 0 && mode < kNativeCoordsModeCount) ? mode : kNativeCoordsAlwaysHide;
}

inline std::string nativeCoordsRadioValue(int mode) {
    // LeviLauncher ConfigType::Radio encodes "<selectedIndex>,<opt0>,<opt1>,...".
    return std::to_string(safeNativeCoordsMode(mode)) + ",Always Hide,Only On F3,Vanilla";
}

inline int parseNativeCoordsRadio(std::string_view value, int fallback = kNativeCoordsAlwaysHide) noexcept {
    const std::size_t comma = value.find(',');
    std::string_view token = (comma == std::string_view::npos) ? value : value.substr(0, comma);
    while (!token.empty() && (token.front() == ' ' || token.front() == '\t')) token.remove_prefix(1);
    while (!token.empty() && (token.back() == ' ' || token.back() == '\t')) token.remove_suffix(1);
    if (token == "0" || token == "Always Hide" || token == "always_hide" || token == "AlwaysHide") {
        return kNativeCoordsAlwaysHide;
    }
    if (token == "1" || token == "Only On F3" || token == "only_on_f3" || token == "OnlyOnF3") {
        return kNativeCoordsOnlyOnF3;
    }
    if (token == "2" || token == "Vanilla" || token == "vanilla") {
        return kNativeCoordsVanilla;
    }
    return safeNativeCoordsMode(fallback);
}

inline bool shouldSuppressNativeCoords(bool moduleEnabled, int mode, bool f3OverlayVisible) noexcept {
    if (!moduleEnabled) return false;
    switch (safeNativeCoordsMode(mode)) {
        case kNativeCoordsAlwaysHide: return true;
        case kNativeCoordsOnlyOnF3:   return !f3OverlayVisible;
        case kNativeCoordsVanilla:
        default:                      return false;
    }
}

struct UiRect {
    float x0 = 0.0f;
    float y0 = 0.0f;
    float x1 = 0.0f;
    float y1 = 0.0f;

    float width() const noexcept { return x1 - x0; }
    float height() const noexcept { return y1 - y0; }
    bool valid() const noexcept {
        return std::isfinite(x0) && std::isfinite(y0) &&
               std::isfinite(x1) && std::isfinite(y1) &&
               x1 > x0 && y1 > y0;
    }
};

struct ParsedCoordLine {
    bool valid = false;
    bool hasColon = false;
    bool hasKnownPrefix = false;
    std::int64_t x = 0;
    std::int64_t y = 0;
    std::int64_t z = 0;
};

struct NativeCoordMatchContext {
    bool hasPlayerPos = false;
    int playerBx = 0;
    int playerBy = 0;
    int playerBz = 0;
    bool hasStickyRect = false;
    UiRect stickyRect{};
    int coordTolerance = 5;
};

namespace detail {

inline std::string stripFormattingAndBidiUtf8(std::string_view input) {
    std::string out;
    out.reserve(input.size());
    const std::size_t n = input.size();
    for (std::size_t i = 0; i < n; ) {
        const auto b0 = static_cast<unsigned char>(input[i]);
        // Minecraft UTF-8 section sign '§' (0xC2 0xA7) + format code.
        if (b0 == 0xC2u && i + 1 < n && static_cast<unsigned char>(input[i + 1]) == 0xA7u) {
            i += 2;
            if (i < n) {
                ++i;
                while (i < n && (static_cast<unsigned char>(input[i]) & 0xC0u) == 0x80u) ++i;
            }
            continue;
        }
        // UTF-8 BOM (EF BB BF).
        if (b0 == 0xEFu && i + 2 < n &&
            static_cast<unsigned char>(input[i + 1]) == 0xBBu &&
            static_cast<unsigned char>(input[i + 2]) == 0xBFu) {
            i += 3;
            continue;
        }
        // UTF-8 BiDi formatting marks (LRM/RLM U+200E..200F, LRE..RLO U+202A..202E, LRI..PDI U+2066..2069).
        if (b0 == 0xE2u && i + 2 < n) {
            const auto b1 = static_cast<unsigned char>(input[i + 1]);
            const auto b2 = static_cast<unsigned char>(input[i + 2]);
            if ((b1 == 0x80u && (b2 == 0x8Eu || b2 == 0x8Fu || (b2 >= 0xAAu && b2 <= 0xAEu))) ||
                (b1 == 0x81u && (b2 >= 0xA6u && b2 <= 0xA9u))) {
                i += 3;
                continue;
            }
        }
        out.push_back(static_cast<char>(b0));
        ++i;
    }
    return out;
}

inline std::string_view trimAsciiSpaces(std::string_view s) noexcept {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.remove_suffix(1);
    return s;
}

inline bool isKnownCoordPrefix(std::string_view rawPrefix) {
    const std::string_view trimmed = trimAsciiSpaces(rawPrefix);
    if (trimmed.empty() || trimmed.size() > 40) return false;

    std::string lower;
    lower.reserve(trimmed.size());
    for (unsigned char c : trimmed) {
        if (c >= 'A' && c <= 'Z') lower.push_back(static_cast<char>(c - 'A' + 'a'));
        else lower.push_back(static_cast<char>(c));
    }

    static constexpr std::array<std::string_view, 30> kKnownPrefixes{{
        "position",
        "pos",
        "xyz",
        "coords",
        "coordinates",
        "agent pos",
        "coordenadas",
        "posici\xC3\xB3n",           // posición
        "posici\xC3\xB3n de agent",  // posición de agent
        "posi\xC3\xA7\xC3\xA3o",     // posição
        "posizione",
        "koordinaten",
        "positie",
        "pozycja",
        "konum",
        "sijainti",
        "posisjon",
        "sou\xC5\x99" "adnice",      // souřadnice
        "poz\xC3\xAD" "ci\xC3\xB3",  // pozíció
        "posisi",
        "v\xE1\xBB\x8B tr\xC3\xAD",  // vị trí
        "\xD0\xBF\xD0\xBE\xD0\xB7\xD0\xB8\xD1\x86\xD0\xB8\xD1\x8F", // позиция
        "\xD0\x9F\xD0\xBE\xD0\xB7\xD0\xB8\xD1\x86\xD0\xB8\xD1\x8F", // Позиция
        "\xD0\x9A\xD0\xBE\xD0\xBE\xD1\x80\xD0\xB4\xD0\xB8\xD0\xBD\xD0\xB0\xD1\x82\xD1\x8B", // Координаты
        "\xD8\xA7\xD9\x84\xD9\x85\xD9\x88\xD9\x82\xD8\xB9",         // الموقع
        "\xD8\xA7\xD9\x84\xD8\xA5\xD8\xAD\xD8\xAF\xD8\xA7\xD8\xAB\xD9\x8A\xD8\xA7\xD8\xAA", // الإحداثيات
        "\xE4\xBD\x8D\xE7\xBD\xAE",                                 // 位置
        "\xEC\x9C\x84\xEC\xB9\x98",                                 // 위치
        "\xEC\xA2\x8C\xED\x91\x9C",                                 // 좌표
        "\xCE\x98\xCE\xAD\xCF\x83\xCE\xB7",                         // Θέση
    }};

    for (const auto known : kKnownPrefixes) {
        if (lower == known || trimmed == known) return true;
    }
    return false;
}

inline bool readUtf8Digit(std::string_view s, std::size_t& pos, int& outDigit) noexcept {
    if (pos >= s.size()) return false;
    const auto b0 = static_cast<unsigned char>(s[pos]);
    if (b0 >= '0' && b0 <= '9') {
        outDigit = static_cast<int>(b0 - '0');
        ++pos;
        return true;
    }
    // Arabic-Indic digits U+0660..U+0669 (D9 A0..A9).
    if (b0 == 0xD9u && pos + 1 < s.size()) {
        const auto b1 = static_cast<unsigned char>(s[pos + 1]);
        if (b1 >= 0xA0u && b1 <= 0xA9u) {
            outDigit = static_cast<int>(b1 - 0xA0u);
            pos += 2;
            return true;
        }
    }
    // Extended Arabic-Indic digits U+06F0..U+06F9 (DB B0..B9).
    if (b0 == 0xDBu && pos + 1 < s.size()) {
        const auto b1 = static_cast<unsigned char>(s[pos + 1]);
        if (b1 >= 0xB0u && b1 <= 0xB9u) {
            outDigit = static_cast<int>(b1 - 0xB0u);
            pos += 2;
            return true;
        }
    }
    // Full-width digits U+FF10..U+FF19 (EF BC 90..99).
    if (b0 == 0xEFu && pos + 2 < s.size() && static_cast<unsigned char>(s[pos + 1]) == 0xBCu) {
        const auto b2 = static_cast<unsigned char>(s[pos + 2]);
        if (b2 >= 0x90u && b2 <= 0x99u) {
            outDigit = static_cast<int>(b2 - 0x90u);
            pos += 3;
            return true;
        }
    }
    return false;
}

inline bool consumeCoordSeparator(std::string_view s, std::size_t& pos, bool& sawComma) noexcept {
    const std::size_t start = pos;
    sawComma = false;
    while (pos < s.size()) {
        const auto b0 = static_cast<unsigned char>(s[pos]);
        if (b0 == ' ' || b0 == '\t') {
            ++pos;
            continue;
        }
        if (b0 == ',') {
            sawComma = true;
            ++pos;
            continue;
        }
        // Non-breaking space U+00A0 (C2 A0).
        if (b0 == 0xC2u && pos + 1 < s.size() && static_cast<unsigned char>(s[pos + 1]) == 0xA0u) {
            pos += 2;
            continue;
        }
        // Arabic comma U+060C (D8 8C).
        if (b0 == 0xD8u && pos + 1 < s.size() && static_cast<unsigned char>(s[pos + 1]) == 0x8Cu) {
            sawComma = true;
            pos += 2;
            continue;
        }
        // Full-width comma U+FF0C (EF BC 8C).
        if (b0 == 0xEFu && pos + 2 < s.size() &&
            static_cast<unsigned char>(s[pos + 1]) == 0xBCu &&
            static_cast<unsigned char>(s[pos + 2]) == 0x8Cu) {
            sawComma = true;
            pos += 3;
            continue;
        }
        // Ideographic comma U+3001 (E3 80 81).
        if (b0 == 0xE3u && pos + 2 < s.size() &&
            static_cast<unsigned char>(s[pos + 1]) == 0x80u &&
            static_cast<unsigned char>(s[pos + 2]) == 0x81u) {
            sawComma = true;
            pos += 3;
            continue;
        }
        break;
    }
    return pos > start;
}

inline bool readSignedCoordInt(std::string_view s, std::size_t& pos, std::int64_t& outVal) noexcept {
    if (pos >= s.size()) return false;
    bool neg = false;
    const auto b0 = static_cast<unsigned char>(s[pos]);
    if (b0 == '-') {
        neg = true;
        ++pos;
    } else if (b0 == '+') {
        ++pos;
    } else if (b0 == 0xE2u && pos + 2 < s.size() &&
               static_cast<unsigned char>(s[pos + 1]) == 0x88u &&
               static_cast<unsigned char>(s[pos + 2]) == 0x92u) {
        // Unicode minus sign U+2212.
        neg = true;
        pos += 3;
    }

    int digit = 0;
    if (!readUtf8Digit(s, pos, digit)) return false;
    std::int64_t acc = digit;
    int digits = 1;
    while (readUtf8Digit(s, pos, digit)) {
        ++digits;
        if (digits > 9) return false;
        acc = acc * 10 + digit;
    }
    if (neg) acc = -acc;
    if (acc < -30000000LL || acc > 30000000LL) return false;
    outVal = acc;
    return true;
}

inline ParsedCoordLine parseSingleCoordLine(std::string_view line) {
    ParsedCoordLine result{};
    line = trimAsciiSpaces(line);
    if (line.empty() || line.size() > 128) return result;

    // Reject chat/command/bracketed markers outright.
    for (char c : line) {
        if (c == '<' || c == '>' || c == '[' || c == ']' || c == '/' || c == '{' || c == '}') {
            return result;
        }
    }

    // Locate the last ASCII ':' or full-width '：' (EF BC 9A).
    std::size_t colonPos = std::string_view::npos;
    std::size_t colonLen = 0;
    for (std::size_t i = 0; i < line.size(); ++i) {
        const auto b0 = static_cast<unsigned char>(line[i]);
        if (b0 == ':') {
            colonPos = i;
            colonLen = 1;
        } else if (b0 == 0xEFu && i + 2 < line.size() &&
                   static_cast<unsigned char>(line[i + 1]) == 0xBCu &&
                   static_cast<unsigned char>(line[i + 2]) == 0x9Au) {
            colonPos = i;
            colonLen = 3;
            i += 2;
        }
    }

    std::string_view tail = line;
    if (colonPos != std::string_view::npos) {
        const std::string_view prefix = trimAsciiSpaces(line.substr(0, colonPos));
        if (prefix.empty() || prefix.size() > 40) return result;
        int spaceCount = 0;
        for (char c : prefix) {
            if (c == ' ') ++spaceCount;
        }
        if (spaceCount > 3) return result;
        result.hasColon = true;
        result.hasKnownPrefix = isKnownCoordPrefix(prefix);
        tail = trimAsciiSpaces(line.substr(colonPos + colonLen));
    }

    std::size_t pos = 0;
    std::int64_t x = 0, y = 0, z = 0;
    bool comma1 = false, comma2 = false;
    if (!readSignedCoordInt(tail, pos, x)) return result;
    if (!consumeCoordSeparator(tail, pos, comma1)) return result;
    if (!readSignedCoordInt(tail, pos, y)) return result;
    if (!consumeCoordSeparator(tail, pos, comma2)) return result;
    if (!readSignedCoordInt(tail, pos, z)) return result;

    // Only optional trailing whitespace is allowed after Z.
    while (pos < tail.size() && (tail[pos] == ' ' || tail[pos] == '\t' || tail[pos] == '\r')) ++pos;
    if (pos != tail.size()) return result;

    // Without a colon prefix, require explicit comma separators to avoid matching
    // arbitrary space-separated numbers (e.g. copy-coords boxes or chat scores).
    if (!result.hasColon && (!comma1 || !comma2)) return result;

    result.valid = true;
    result.x = x;
    result.y = y;
    result.z = z;
    return result;
}

} // namespace detail

inline ParsedCoordLine parseNativeCoordLine(std::string_view rawUtf8) {
    ParsedCoordLine invalid{};
    if (rawUtf8.empty() || rawUtf8.size() > 192) return invalid;

    const std::string cleaned = detail::stripFormattingAndBidiUtf8(rawUtf8);
    if (cleaned.empty() || cleaned.size() > 160) return invalid;

    // Vanilla player_position_text has 1 line ("Position: X, Y, Z") or at most
    // 2 lines when an Education Agent is owned ("...\nAgent Pos: X, Y, Z").
    std::string_view sv(cleaned);
    std::string_view line1;
    std::string_view line2;
    int nonEmptyLines = 0;

    std::size_t start = 0;
    while (start <= sv.size()) {
        const std::size_t nl = sv.find('\n', start);
        const std::string_view seg = detail::trimAsciiSpaces(
            nl == std::string_view::npos ? sv.substr(start) : sv.substr(start, nl - start));
        if (!seg.empty()) {
            ++nonEmptyLines;
            if (nonEmptyLines == 1) line1 = seg;
            else if (nonEmptyLines == 2) line2 = seg;
            else return invalid; // 3+ lines -> not native coordinates
        }
        if (nl == std::string_view::npos) break;
        start = nl + 1;
    }

    if (nonEmptyLines == 0) return invalid;
    const ParsedCoordLine first = detail::parseSingleCoordLine(line1);
    if (!first.valid) return invalid;

    if (nonEmptyLines == 2) {
        const ParsedCoordLine second = detail::parseSingleCoordLine(line2);
        if (!second.valid) return invalid;
    }
    return first;
}

inline bool matchesNativeCoordsText(std::string_view rawUtf8,
                                    const UiRect& textRect,
                                    const NativeCoordMatchContext& ctx) {
    if (!textRect.valid()) return false;
    const float w = textRect.width();
    const float h = textRect.height();
    if (w < 6.0f || w > 300.0f || h < 4.0f || h > 40.0f) return false;

    const ParsedCoordLine parsed = parseNativeCoordLine(rawUtf8);
    if (!parsed.valid) return false;

    // Rule 1: Live player block coordinates match (works in ANY language, ANY
    // resource pack, and ANY HUD placement including notched phones).
    if (ctx.hasPlayerPos) {
        const std::int64_t tol = std::max(1, ctx.coordTolerance);
        const std::int64_t dx = std::llabs(parsed.x - static_cast<std::int64_t>(ctx.playerBx));
        const std::int64_t dy = std::llabs(parsed.y - static_cast<std::int64_t>(ctx.playerBy));
        const std::int64_t dz = std::llabs(parsed.z - static_cast<std::int64_t>(ctx.playerBz));
        if (dx <= tol && dy <= tol && dz <= tol) {
            return true;
        }
    }

    // Rule 2: Already-locked coordinate label position (covers 1-frame /tp or
    // Nether portal jumps before LocalPlayerTickEvent refreshes live coords).
    if (ctx.hasStickyRect && ctx.stickyRect.valid()) {
        if (std::fabs(textRect.x0 - ctx.stickyRect.x0) <= 6.0f &&
            std::fabs(textRect.y0 - ctx.stickyRect.y0) <= 6.0f) {
            return true;
        }
    }

    // Rule 3: Frame-0 server-join fallback before first LocalPlayerTickEvent
    // (requires a known Mojang map.position prefix in the upper-left HUD zone,
    // allowing up to 160 GUI units of safe-area / notch padding).
    if (parsed.hasKnownPrefix &&
        textRect.x0 >= -2.0f && textRect.x0 <= 160.0f &&
        textRect.y0 >= -2.0f && textRect.y0 <= 160.0f) {
        return true;
    }

    return false;
}

inline bool matchesNativeCoordBackground(const UiRect& imageRect, const UiRect& coordTextRect) noexcept {
    if (!imageRect.valid() || !coordTextRect.valid()) return false;

    const float imgW = imageRect.width();
    const float imgH = imageRect.height();
    const float txtW = coordTextRect.width();
    const float txtH = coordTextRect.height();

    if (imgW < 14.0f || imgW > 320.0f || imgH < 6.0f || imgH > 44.0f) return false;
    // Vanilla hud_screen.json player_position: size = [textW + 6, textH + 2],
    // text anchored bottom_middle -> imgX = txtX - 3, imgY = txtY - 2, imgY1 = txtY1.
    if (imageRect.x0 < coordTextRect.x0 - 10.0f || imageRect.x0 > coordTextRect.x0 + 3.0f) return false;
    if (imageRect.y0 < coordTextRect.y0 - 8.0f || imageRect.y0 > coordTextRect.y0 + 3.0f) return false;
    if (imageRect.y1 < coordTextRect.y1 - 3.0f || imageRect.y1 > coordTextRect.y1 + 8.0f) return false;
    if (imgH < txtH - 2.0f || imgH > txtH + 12.0f) return false;
    // Allow generous horizontal width slack when coordinate digit counts jump
    // (e.g. teleporting from 5-digit to 1-digit coords) while staying strictly
    // locked to the coordinate horizontal band so Days Played / Paper Doll never match.
    if (imgW < std::max(14.0f, txtW - 60.0f) || imgW > txtW + 80.0f) return false;
    if (imageRect.x1 < coordTextRect.x0 + 10.0f) return false;
    return true;
}

// ---------------------------------------------------------------------------
// Configuration & Snapshot structs
// ---------------------------------------------------------------------------
struct Config {
    bool autoStart = true;
    bool showF3Button = true;
    int nativeCoordsMode = kNativeCoordsAlwaysHide;
    bool shadowText = true;
    bool whiteText = false;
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
    std::string minecraftVersion = "1.26.70";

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

inline void applyWhiteTextIfEnabled(std::vector<DebugLine>& lines, const Config& cfg) noexcept {
    if (!cfg.whiteText) return;
    for (auto& line : lines) {
        for (auto& span : line.spans) {
            span.rgb = kColorWhiteText;
        }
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
        std::string ver = s.minecraftVersion.empty() ? "1.26.70" : s.minecraftVersion;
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

    applyWhiteTextIfEnabled(lines, cfg);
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

    applyWhiteTextIfEnabled(lines, cfg);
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
                const std::uint32_t spanRgb = cfg.whiteText ? kColorWhiteText : span.rgb;
                const std::uint32_t fgColor = withAlpha(spanRgb, fadeAlpha);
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
