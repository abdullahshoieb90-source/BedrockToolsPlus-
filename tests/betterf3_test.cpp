// Host end-to-end unit tests for BetterF3Module (production betterf3.cpp
// + betterf3_logic.hpp).
// Build and run via ./scripts/run_tests.sh.

#include "modules/hud/betterf3.cpp"

#include <bedrocktools/events/EventBus.hpp>
#include <bedrocktools/events/LocalPlayerTickEvent.hpp>
#include <bedrocktools/events/ScreenStateEvent.hpp>

#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

// ---------------------------------------------------------------------------
// Host stubs for Runtime, GameHooks, and Memory::resolve
// ---------------------------------------------------------------------------
namespace {

std::string g_fakeGameVersion = "1.26.60";
void* g_fakeClientInstance = nullptr;
std::filesystem::path g_fakeResourceDir = "resources";

// Fake game objects for native tick integration test.
alignas(8) std::byte g_fakeBiomeBuf[512]{};
alignas(8) std::byte g_fakeBlockTypeBuf[512]{};
alignas(8) std::byte g_fakeBlockBuf[256]{};
alignas(8) std::byte g_fakeHitResultBuf[256]{};
alignas(8) std::byte g_fakeLevelBuf[1024]{};
alignas(8) std::byte g_fakeWeatherBuf[128]{};
alignas(8) std::byte g_fakeDimensionBuf[512]{};
alignas(8) std::byte g_fakeStateVecBuf[64]{};
alignas(8) std::byte g_fakeAabbBuf[64]{};
alignas(8) std::byte g_fakeRotBuf[32]{};
alignas(8) std::byte g_fakePlayerBuf[0xC00]{};
alignas(8) std::byte g_fakeTargetMobBuf[0xC00]{};
alignas(8) std::byte g_fakeHealthAttrBuf[256]{};
alignas(8) std::byte g_fakeBlockSourceBuf[256]{};

int g_fakeDimId = 0;
int fakeGetDimId(const void*) { return g_fakeDimId; }

void* g_fakeBsVtable[32]{};

const void* fakeGetBiome(void*, const BlockPosI&) { return g_fakeBiomeBuf; }
const void* fakeGetBlock(void*, const BlockPosI&) { return g_fakeBlockBuf; }
float fakeGetBrightness(void*, const BlockPosI&) { return 1.0f; } // light level 15
int g_fakeSolidQueries = 0;
bool fakeIsSolidBlock(void*, const BlockPosI& p) { ++g_fakeSolidQueries; return p.y <= 72; }
std::int32_t fakeGetTime(void*) { return 24000 * 3 + 6000; } // Day 3, 12:00 noon
bedrocktools::sdk::HitResult* fakeGetHitResult(void*) {
    return reinterpret_cast<bedrocktools::sdk::HitResult*>(g_fakeHitResultBuf);
}
void* fakeHitResultGetEntity(const void*) { return g_fakeTargetMobBuf; }

std::vector<DistanceSortedActor> g_fakeNearbyList;
ActorVec fakeFetchNearby(void*, void*, int) {
    if (g_fakeNearbyList.empty()) return {};
    return ActorVec{
        g_fakeNearbyList.data(),
        g_fakeNearbyList.data() + g_fakeNearbyList.size(),
        g_fakeNearbyList.data() + g_fakeNearbyList.size()
    };
}
bool fakeActorIsPlayer(const void* a) { return a == g_fakePlayerBuf; }

// Write a libc++ SSO string (len <= 22) into raw buffer.
void writeLibcxxSso(std::byte* dst, std::string_view s) {
    assert(s.size() <= 22);
    std::memset(dst, 0, 24);
    dst[0] = static_cast<std::byte>(static_cast<std::uint8_t>(s.size() << 1));
    std::memcpy(dst + 1, s.data(), s.size());
}

// Write a libc++ long string (heap layout) pointing at static storage.
void writeLibcxxLong(std::byte* dst, const char* data, std::size_t len) {
    std::memset(dst, 0, 24);
    std::uint64_t capFlag = ((len + 16) | 1ULL);
    std::memcpy(dst + 0, &capFlag, sizeof(capFlag));
    std::memcpy(dst + 8, &len, sizeof(len));
    std::memcpy(dst + 16, &data, sizeof(data));
}

bool near(float a, float b, float eps = 1e-3f) {
    return std::fabs(a - b) <= eps;
}

} // namespace

namespace bedrocktools::core {
Runtime& Runtime::get() {
    static Runtime instance;
    instance.mResourceDirectory = g_fakeResourceDir;
    return instance;
}
const std::filesystem::path& Runtime::resourceDirectory() const noexcept {
    return mResourceDirectory;
}
} // namespace bedrocktools::core

namespace bedrocktools::core::gamehooks {
void* clientInstance() { return g_fakeClientInstance; }
std::string gameVersion() { return g_fakeGameVersion; }
} // namespace bedrocktools::core::gamehooks

namespace bedrocktools::memory {
std::uintptr_t resolve(SignatureId id) {
    switch (id) {
        case SignatureId::BlockSourceGetBiome:
            return reinterpret_cast<std::uintptr_t>(&fakeGetBiome);
        case SignatureId::BlockSourceGetBlock:
            return reinterpret_cast<std::uintptr_t>(&fakeGetBlock);
        case SignatureId::BlockSourceGetBrightness:
            return reinterpret_cast<std::uintptr_t>(&fakeGetBrightness);
        case SignatureId::BlockSourceIsSolidBlockingBlock:
            return reinterpret_cast<std::uintptr_t>(&fakeIsSolidBlock);
        case SignatureId::Time:
            return reinterpret_cast<std::uintptr_t>(&fakeGetTime);
        case SignatureId::LevelGetHitResult:
            return reinterpret_cast<std::uintptr_t>(&fakeGetHitResult);
        case SignatureId::HitResultGetEntity:
            return reinterpret_cast<std::uintptr_t>(&fakeHitResultGetEntity);
        case SignatureId::ActorFetchNearbyActorsSorted:
            return reinterpret_cast<std::uintptr_t>(&fakeFetchNearby);
        case SignatureId::ActorIsPlayer:
            return reinterpret_cast<std::uintptr_t>(&fakeActorIsPlayer);
        default:
            return 0;
    }
}
} // namespace bedrocktools::memory

namespace {

void testTextMeasurementAndColors() {
    // 'i' is 2/8 em, 'l' is 3/8 em, 'A' is 6/8 em, '@' is 7/8 em, space is 2/8 em.
    assert(near(b3::measureTextWidth("i", 16.0f), 4.0f));
    assert(near(b3::measureTextWidth("l", 16.0f), 6.0f));
    assert(near(b3::measureTextWidth("A", 16.0f), 12.0f));
    assert(near(b3::measureTextWidth("@", 16.0f), 14.0f));
    assert(near(b3::measureTextWidth(" ", 16.0f), 4.0f));
    assert(near(b3::measureTextWidth("XYZ", 16.0f), 36.0f));
    assert(near(b3::measureTextWidth("", 16.0f), 0.0f));

    // Minecraft drop-shadow color: (rgb & 0xFCFCFC) >> 2, preserving alpha.
    assert(b3::shadowColor(0xFFFFFFFFu) == 0xFF3F3F3Fu);
    assert(b3::shadowColor(0x80FF5555u) == 0x803F1515u);

    // Hex RGB parsing & formatting.
    assert(b3::parseHexRgb("#505050", 0) == 0x505050u);
    assert(b3::parseHexRgb("6F505050", 0) == 0x505050u);
    assert(b3::parseHexRgb("invalid", 0x123456u) == 0x123456u);
    assert(b3::formatHexRgb(0x00AAFFu) == "#00AAFF");

    // FPS & memory color tiers.
    assert(b3::fpsColor(120) == b3::kColorFpsHigh);
    assert(b3::fpsColor(60) == b3::kColorFpsHigh);
    assert(b3::fpsColor(45) == b3::kColorFpsMedium);
    assert(b3::fpsColor(20) == b3::kColorFpsLow);

    assert(b3::memoryUsageColor(40.0f, true) == b3::kColorFpsHigh);
    assert(b3::memoryUsageColor(70.0f, true) == b3::kColorFpsMedium);
    assert(b3::memoryUsageColor(90.0f, true) == b3::kColorFpsLow);
    assert(b3::memoryUsageColor(90.0f, false) == b3::kColorSystemValue);
}

void testFpsTrackerAndSlideAnimator() {
    b3::FpsTracker tracker;
    for (int i = 0; i < 60; ++i) tracker.recordFrame(1.0f / 60.0f);
    assert(tracker.currentFps() == 60);
    assert(tracker.onePercentLowFps() == 60);
    assert(near(tracker.frameMs(), 16.666f, 0.2f));

    // Inject one slow hitch frame -> 1% low drops cleanly.
    tracker.recordFrame(0.05f); // 20 fps hitch
    assert(tracker.onePercentLowFps() <= 25);
    assert(tracker.currentFps() >= 55);

    // Slide animator eased open & close.
    b3::SlideAnimator anim;
    assert(!anim.visible());
    const float mid = anim.update(true, 0.05f, true, 1.0f);
    assert(mid > 0.2f && mid < 1.0f);
    assert(anim.visible());
    for (int i = 0; i < 10; ++i) anim.update(true, 0.05f, true, 1.0f);
    assert(near(anim.eased(), 1.0f));

    // Instant snap when animations disabled.
    const float snapOff = anim.update(false, 0.016f, false, 1.0f);
    assert(near(snapOff, 0.0f));
    assert(!anim.visible());
}

void testFpsTrackerMatchesSortedReference() {
    b3::FpsTracker tracker;
    std::array<float, b3::FpsTracker::kCapacity> samples{};
    std::size_t cursor = 0, count = 0;
    std::uint32_t seed = 1234567;
    for (int frame = 0; frame < 1000; ++frame) {
        seed = seed * 1664525u + 1013904223u;
        // Fast samples exercise the >100-sample percentile case, plus repeats.
        const float dt = 0.002f + static_cast<float>((seed >> 16) % 11) * 0.0002f;
        tracker.recordFrame(dt);
        samples[cursor] = dt;
        cursor = (cursor + 1) % samples.size();
        count = std::min(count + 1, samples.size());
        float sum = 0.0f;
        std::vector<float> sorted;
        for (std::size_t i = 0; i < count; ++i) {
            const float sample = samples[(cursor + samples.size() - 1 - i) % samples.size()];
            sorted.push_back(sample);
            sum += sample;
            if (sum >= 1.0f && sorted.size() >= 12) break;
        }
        std::sort(sorted.begin(), sorted.end());
        const auto index = std::min(sorted.size() - 1, sorted.size() * 99 / 100);
        assert(tracker.onePercentLowFps() == static_cast<int>(std::lround(1.0f / sorted[index])));
        assert(tracker.currentFps() == static_cast<int>(std::lround(static_cast<float>(sorted.size()) / sum)));
    }
}

void testHighestBlockScanner() {
    using Scanner = b3::HighestBlockScanner;
    Scanner scanner;
    const auto t0 = Scanner::Clock::time_point{} + std::chrono::seconds(10);
    Scanner::Column column{reinterpret_cast<void*>(0x1000), reinterpret_cast<void*>(0x2000), 0, 10, -20};
    int calls = 0;
    int solidY = 72;
    auto solid = [&](int x, int y, int z) {
        assert(x == column.x && z == column.z);
        ++calls;
        return y <= solidY;
    };
    for (int i = 0; i < 4; ++i) {
        calls = 0;
        auto result = scanner.update(column, t0 + std::chrono::milliseconds(50 * i), solid);
        assert(calls <= Scanner::kQueriesPerTick);
        assert(result.hasHighest == (i == 3));
        if (result.hasHighest) assert(result.y == 72);
    }
    calls = 0;
    assert(scanner.update(column, t0 + std::chrono::seconds(1), solid).y == 72);
    assert(calls == 0); // Cache until the refresh interval expires.

    // Moving to another column must not show the prior column's value.
    ++column.x;
    calls = 0;
    auto moved = scanner.update(column, t0 + std::chrono::seconds(1), solid);
    assert(!moved.hasHighest && calls == Scanner::kQueriesPerTick);
    column.source = reinterpret_cast<void*>(0x3000);
    calls = 0;
    assert(!scanner.update(column, t0 + std::chrono::seconds(1), solid).hasHighest);
    assert(calls == Scanner::kQueriesPerTick); // new world/source restarts at top

    scanner.reset();
    column.dimension = 1;
    solidY = 72;
    calls = 0;
    const auto nether = scanner.update(column, t0, solid);
    assert(nether.hasHighest && nether.y == 72 && calls == 56);

    scanner.reset();
    column.dimension = 0;
    solidY = -1000; // entire column empty: stop at -64 and cache the absence
    for (int i = 0; i < 6; ++i) {
        calls = 0;
        assert(!scanner.update(column, t0, solid).hasHighest);
        assert(calls == Scanner::kQueriesPerTick);
    }
    calls = 0;
    assert(!scanner.update(column, t0 + std::chrono::seconds(1), solid).hasHighest && calls == 0);
    solidY = 319;
    assert(scanner.update(column, t0 + std::chrono::seconds(2), solid).y == 319);
}

void testWorldMathAndFormatting() {
    // Positive & negative chunk math.
    const auto cPos = b3::computeChunkCoords(33.7f, 64.0f, -1.2f);
    assert(cPos.bx == 33 && cPos.by == 64 && cPos.bz == -2);
    assert(cPos.cx == 2 && cPos.cy == 4 && cPos.cz == -1);
    assert(cPos.rx == 1 && cPos.ry == 0 && cPos.rz == 14);
    assert(cPos.regionX == 0 && cPos.regionZ == -1);

    const auto cNeg = b3::computeChunkCoords(-16.1f, -64.0f, -32.0f);
    assert(cNeg.bx == -17 && cNeg.cx == -2 && cNeg.rx == 15);
    assert(cNeg.by == -64 && cNeg.cy == -4 && cNeg.ry == 0);
    assert(cNeg.bz == -32 && cNeg.cz == -2 && cNeg.rz == 0);

    // Cardinal facing directions.
    assert(std::string(b3::facingFromYaw(0.0f).direction) == "South");
    assert(std::string(b3::facingFromYaw(90.0f).direction) == "West");
    assert(std::string(b3::facingFromYaw(180.0f).direction) == "North");
    assert(std::string(b3::facingFromYaw(-180.0f).direction) == "North");
    assert(std::string(b3::facingFromYaw(-90.0f).direction) == "East");
    assert(std::string(b3::facingFromYaw(270.0f).direction) == "East");

    // Brightness ramp inversion (Overworld & Nether).
    assert(b3::brightnessToLightLevel(0.0f, 0) == 0);
    assert(b3::brightnessToLightLevel(1.0f, 0) == 15);
    // Midpoint light 7: f = 7/15 -> b = f / (3 - 2f) = 7 / 31 ~= 0.2258.
    assert(b3::brightnessToLightLevel(7.0f / 31.0f, 0) == 7);
    // Nether light 0 has ambient 0.1.
    assert(b3::brightnessToLightLevel(0.1f, 1) == 0);
    assert(b3::brightnessToLightLevel(1.0f, 1) == 15);

    // World clock.
    const auto noon = b3::computeWorldClock(24000 * 3 + 6000);
    assert(noon.days == 3 && noon.dayTicks == 6000 && noon.hour == 12 && noon.minute == 0);
    const auto midnight = b3::computeWorldClock(18000);
    assert(midnight.days == 0 && midnight.hour == 0 && midnight.minute == 0);

    // Weather & biome IDs.
    assert(std::string(b3::weatherName(0.0f, 0.0f)) == "Clear");
    assert(std::string(b3::weatherName(0.8f, 0.0f)) == "Rain");
    assert(std::string(b3::weatherName(0.8f, 0.9f)) == "Thunder");
    assert(b3::formatBiomeId("plains") == "minecraft:plains");
    assert(b3::formatBiomeId("minecraft:cherry_grove") == "minecraft:cherry_grove");
}

void testLineBuilderAndLayoutEngine() {
    b3::DebugSnapshot snap{};
    snap.minecraftVersion = "1.26.60";
    snap.fps = 120;
    snap.onePercentLowFps = 95;
    snap.frameMs = 8.3f;
    snap.hasPlayer = true;
    snap.posX = 12.5f;
    snap.posY = 70.0f;
    snap.posZ = -45.25f;
    snap.velX = 4.3f;
    snap.yaw = -90.0f;
    snap.pitch = -12.5f;
    snap.dimensionId = 0;
    snap.biomeId = "plains";
    snap.hasBiomeTemp = true;
    snap.biomeTemp = 0.8f;
    snap.hasLight = true;
    snap.lightLevel = 15;
    snap.brightness = 1.0f;
    snap.hasHighestBlock = true;
    snap.highestBlockY = 72;
    snap.hasWorldTime = true;
    snap.worldTicks = 78000;
    snap.hasWeather = true;
    snap.hasEntities = true;
    snap.entityTotal = 14;
    snap.entityPlayers = 1;
    snap.entityMonsters = 5;
    snap.entityCreatures = 6;
    snap.entityItems = 2;
    snap.isIntegratedServer = true;
    snap.hasServerTickMs = true;
    snap.serverTickMs = 4.2f;
    snap.hasClientTickMs = true;
    snap.clientTickMs = 50.0f;
    snap.hasPing = true;
    snap.pingMs = 24;
    snap.packetsSentPerSec = 42;
    snap.hasFov = true;
    snap.fov = 90.0f;
    snap.hasPerspective = true;
    snap.perspective = 0;
    snap.hasRenderDistance = true;
    snap.renderDistanceChunks = 16;
    snap.guiScale = 3.0f;
    snap.clockText = "14:25:00";
    snap.osLabel = "Android (aarch64)";
    snap.memUsedMb = 4096;
    snap.memTotalMb = 8192;
    snap.processRssMb = 1024;
    snap.cpuCores = 8;
    snap.cpuModel = "Snapdragon 8 Gen 3";
    snap.displayWidth = 2400;
    snap.displayHeight = 1080;
    snap.gpuRenderer = "Adreno (TM) 750";
    snap.glVersion = "OpenGL ES 3.2";
    snap.hasTargetedBlock = true;
    snap.targetBlockX = 15;
    snap.targetBlockY = 70;
    snap.targetBlockZ = -45;
    snap.targetBlockFace = 1;
    snap.targetBlockId = "minecraft:grass_block";
    snap.targetBlockLight = 0;

    b3::Config cfg{};
    const auto left = b3::buildLeftLines(snap, cfg);
    const auto right = b3::buildRightLines(snap, cfg);

    assert(left.size() >= 18);
    assert(right.size() >= 10);
    assert(left[0].plainText() == "Minecraft 1.26.60 (Bedrock)");
    assert(left[0].spans.size() == 2);
    assert(left[0].spans[0].rgb == b3::kColorMinecraftName);
    assert(left[0].spans[1].rgb == b3::kColorMinecraftValue);

    // Turning off individual modules hides only their sections.
    b3::Config minimal = cfg;
    minimal.showFps = false;
    minimal.showCoords = false;
    minimal.showLocation = false;
    minimal.showEntities = false;
    minimal.showServer = false;
    minimal.showGraphics = false;
    const auto onlyMc = b3::buildLeftLines(snap, minimal);
    assert(onlyMc.size() == 1);
    assert(onlyMc[0].plainText() == "Minecraft 1.26.60 (Bedrock)");

    // Layout geometry verification: left column hugs left margin, right column hugs right edge,
    // shadows double text command count when shadowText == true.
    const auto layout = b3::buildLayout(left, right, 1920.0f, 1080.0f, cfg, 1.0f);
    assert(!layout.rects.empty());
    assert(!layout.texts.empty());
    // First rect is left column at x == marginX (~7px).
    assert(layout.rects.front().x >= 5.0f && layout.rects.front().x <= 12.0f);
    // Last rect is right column and ends cleanly at surfaceWidth - marginX!
    const auto& lastRect = layout.rects.back();
    assert(near(lastRect.x + lastRect.w, 1920.0f - 7.0f, 1.5f));

    // Disabling shadows halves text count.
    b3::Config noShadow = cfg;
    noShadow.shadowText = false;
    const auto layoutNoShadow = b3::buildLayout(left, right, 1920.0f, 1080.0f, noShadow, 1.0f);
    assert(layout.texts.size() == layoutNoShadow.texts.size() * 2);

    // Partial slide-in shifts left column left (< 0) and right column right (> surfaceWidth - margin).
    const auto sliding = b3::buildLayout(left, right, 1920.0f, 1080.0f, cfg, 0.25f);
    assert(sliding.rects.front().x < layout.rects.front().x - 100.0f);
    assert(sliding.rects.back().x > layout.rects.back().x + 100.0f);

    // All-white text mode: every span in left & right columns becomes 0xFFFFFF
    // (overriding FPS, XYZ, Memory Usage, and module colors), shadows stay dark gray,
    // and background rects keep their configured background color.
    b3::Config whiteCfg = cfg;
    whiteCfg.whiteText = true;
    const auto whiteLeft = b3::buildLeftLines(snap, whiteCfg);
    const auto whiteRight = b3::buildRightLines(snap, whiteCfg);
    assert(whiteLeft.size() == left.size());
    assert(whiteRight.size() == right.size());
    for (const auto& line : whiteLeft) {
        for (const auto& span : line.spans) {
            assert(span.rgb == b3::kColorWhiteText);
        }
    }
    for (const auto& line : whiteRight) {
        for (const auto& span : line.spans) {
            assert(span.rgb == b3::kColorWhiteText);
        }
    }

    const auto whiteLayout = b3::buildLayout(whiteLeft, whiteRight, 1920.0f, 1080.0f, whiteCfg, 1.0f);
    assert(whiteLayout.texts.size() == layout.texts.size());
    assert(whiteLayout.rects.size() == layout.rects.size());
    assert(whiteLayout.rects.front().color == layout.rects.front().color);
    for (std::size_t i = 0; i < whiteLayout.texts.size(); i += 2) {
        assert(whiteLayout.texts[i].color == b3::shadowColor(0xFFFFFFFFu));
        assert(whiteLayout.texts[i + 1].color == 0xFFFFFFFFu);
    }

    // Even if lines were pre-built with RGB colors, buildLayout with whiteText=true renders white.
    b3::Config whiteNoShadow = whiteCfg;
    whiteNoShadow.shadowText = false;
    const auto whiteFromColored = b3::buildLayout(left, right, 1920.0f, 1080.0f, whiteNoShadow, 1.0f);
    assert(!whiteFromColored.texts.empty());
    for (const auto& t : whiteFromColored.texts) {
        assert(t.color == 0xFFFFFFFFu);
    }
}

void testLibcxxStringSafeReader() {
    alignas(8) std::byte buf[32]{};
    writeLibcxxSso(buf, "minecraft:plains");
    assert(readLibcxxStringSafe(buf) == "minecraft:plains");

    static const char* kLongBiome = "minecraft:deep_frozen_ocean_custom_biome";
    writeLibcxxLong(buf, kLongBiome, std::strlen(kLongBiome));
    assert(readLibcxxStringSafe(buf) == kLongBiome);

    // Null / invalid pointer fails safely without crashing.
    assert(readLibcxxStringSafe(nullptr).empty());
    assert(readLibcxxStringSafe(reinterpret_cast<const void*>(0x123)).empty());
}

void testProductionModuleEndToEnd() {
    // Reset fake world buffers.
    std::memset(g_fakeBiomeBuf, 0, sizeof(g_fakeBiomeBuf));
    std::memset(g_fakeBlockTypeBuf, 0, sizeof(g_fakeBlockTypeBuf));
    std::memset(g_fakeBlockBuf, 0, sizeof(g_fakeBlockBuf));
    std::memset(g_fakeHitResultBuf, 0, sizeof(g_fakeHitResultBuf));
    std::memset(g_fakeLevelBuf, 0, sizeof(g_fakeLevelBuf));
    std::memset(g_fakeWeatherBuf, 0, sizeof(g_fakeWeatherBuf));
    std::memset(g_fakeDimensionBuf, 0, sizeof(g_fakeDimensionBuf));
    std::memset(g_fakeStateVecBuf, 0, sizeof(g_fakeStateVecBuf));
    std::memset(g_fakeRotBuf, 0, sizeof(g_fakeRotBuf));
    std::memset(g_fakePlayerBuf, 0, sizeof(g_fakePlayerBuf));
    std::memset(g_fakeTargetMobBuf, 0, sizeof(g_fakeTargetMobBuf));
    std::memset(g_fakeHealthAttrBuf, 0, sizeof(g_fakeHealthAttrBuf));
    std::memset(g_fakeBlockSourceBuf, 0, sizeof(g_fakeBlockSourceBuf));

    // Set up BlockSource vtable slot 19 (Itanium ARM64 IConstBlockSource::getDimensionId).
    g_fakeBsVtable[off::VTable::BlockSource_getDimensionId] = reinterpret_cast<void*>(&fakeGetDimId);
    void* bsVtablePtr = g_fakeBsVtable;
    std::memcpy(g_fakeBlockSourceBuf, &bsVtablePtr, sizeof(bsVtablePtr));

    // Biome: mHash.mString (+408) = "savanna", mTemperature (+8) = 1.2f.
    writeLibcxxSso(g_fakeBiomeBuf + off::Biome::mHash + off::HashedString::mString, "savanna");
    const float temp = 1.2f;
    std::memcpy(g_fakeBiomeBuf + 0x8, &temp, sizeof(temp));

    // Block: mBlockType (+0x68) -> mNameInfo (+0x88) + mFullName (+0x40) + mString (+8) = "minecraft:lantern".
    writeLibcxxSso(g_fakeBlockTypeBuf + off::BlockType::mNameInfo + off::NameInfo::mFullName + off::HashedString::mString,
                   "minecraft:lantern");
    void* btPtr = g_fakeBlockTypeBuf;
    std::memcpy(g_fakeBlockBuf + off::Block::mBlockType, &btPtr, sizeof(btPtr));
    const std::uint8_t lightEmit = 15;
    std::memcpy(g_fakeBlockBuf + off::Block::mLightEmission, &lightEmit, sizeof(lightEmit));

    // HitResult: Tile at (10, 64, -5), face = Up (1).
    const int tileType = off::HitResult::TypeBlock;
    std::memcpy(g_fakeHitResultBuf + off::HitResult::mType, &tileType, sizeof(tileType));
    const std::uint8_t faceUp = 1;
    std::memcpy(g_fakeHitResultBuf + off::HitResult::mFacing, &faceUp, sizeof(faceUp));
    const bedrocktools::sdk::BlockPos hitPos{10, 64, -5};
    std::memcpy(g_fakeHitResultBuf + off::HitResult::mBlockPos, &hitPos, sizeof(hitPos));

    // Weather: rain 0.75, lightning 0.0.
    const float rain = 0.75f;
    std::memcpy(g_fakeWeatherBuf + off::Weather::mRainLevel, &rain, sizeof(rain));

    // Dimension -> BlockSource, Dimension::mId (+0x170), & Weather.
    void* bsPtr = g_fakeBlockSourceBuf;
    void* weatherPtr = g_fakeWeatherBuf;
    const int overworldDimId = 0;
    std::memcpy(g_fakeDimensionBuf + off::Dimension::mBlockSource, &bsPtr, sizeof(bsPtr));
    std::memcpy(g_fakeDimensionBuf + off::Dimension::mId, &overworldDimId, sizeof(overworldDimId));
    std::memcpy(g_fakeDimensionBuf + off::Dimension::mWeather, &weatherPtr, sizeof(weatherPtr));

    // Player StateVectorComponent holds eye-height Y (66.62 = feet 65.0 + 1.62),
    // while AABBShapeComponent holds exact feet Y (min.y = 65.0).
    const bedrocktools::sdk::Vec3 pos{100.5f, 66.62f, -20.25f};
    const bedrocktools::sdk::Vec3 prev{100.25f, 66.62f, -20.25f};
    std::memcpy(g_fakeStateVecBuf + off::StateVectorComponent::mPosition, &pos, sizeof(pos));
    std::memcpy(g_fakeStateVecBuf + off::StateVectorComponent::mPreviousPosition, &prev, sizeof(prev));
    std::memset(g_fakeAabbBuf, 0, sizeof(g_fakeAabbBuf));
    const bedrocktools::sdk::AABB playerBox{{100.2f, 65.0f, -20.55f}, {100.8f, 66.8f, -19.95f}};
    std::memcpy(g_fakeAabbBuf + off::AABBShapeComponent::mAABB, &playerBox, sizeof(playerBox));
    const bedrocktools::sdk::Vec2 rot{-15.0f, 180.0f}; // pitch -15, yaw 180 (North)
    std::memcpy(g_fakeRotBuf, &rot, sizeof(rot));

    void* svPtr = g_fakeStateVecBuf;
    void* aabbPtr = g_fakeAabbBuf;
    void* rotPtr = g_fakeRotBuf;
    void* dimPtr = g_fakeDimensionBuf;
    void* lvlPtr = g_fakeLevelBuf;
    std::memcpy(g_fakePlayerBuf + off::Actor::mStateVectorComponent, &svPtr, sizeof(svPtr));
    std::memcpy(g_fakePlayerBuf + off::Actor::mStateVectorComponent + off::BuiltInActorComponents::mAABBShapeComponent,
                &aabbPtr, sizeof(aabbPtr));
    std::memcpy(g_fakePlayerBuf + off::Actor::mActorRotationComponent, &rotPtr, sizeof(rotPtr));
    std::memcpy(g_fakePlayerBuf + off::Actor::mDimension, &dimPtr, sizeof(dimPtr));
    std::memcpy(g_fakePlayerBuf + off::Actor::mLevel, &lvlPtr, sizeof(lvlPtr));

    // Nearby entity list: 1 player + 1 monster.
    const std::uint32_t monsterCat = off::ActorCategories::IsMob | off::ActorCategories::IsMonster;
    std::memcpy(g_fakeTargetMobBuf + off::Actor::mCategories, &monsterCat, sizeof(monsterCat));
    g_fakeNearbyList = {
        DistanceSortedActor{g_fakePlayerBuf, 0.0f},
        DistanceSortedActor{g_fakeTargetMobBuf, 16.0f},
    };

    // Exercise passive detours too.
    alignas(8) std::byte fakeLrp[0x500]{};
    const float fogEnd = 256.0f; // 16 chunks
    std::memcpy(fakeLrp + off::LevelRendererPlayer::mBaseFogEnd, &fogEnd, sizeof(fogEnd));
    s_getFovOriginal = [](void*, float, bool) { return 85.0f; };
    assert(near(getFovDetour(fakeLrp, 0.0f, true), 85.0f));
    s_getPerspectiveOriginal = [](void*) { return 1; };
    assert(getPerspectiveDetour(nullptr) == 1);
    alignas(8) std::byte fakeRaknet[0x200]{};
    const int fakePing = 37;
    std::memcpy(fakeRaknet + off::RakNetConnector::mAvgPing, &fakePing, sizeof(fakePing));
    raknetUpdateDetour(fakeRaknet);
    sendToServerDetour(nullptr, nullptr);
    serverPlayerTickDetour(nullptr);

    BetterF3Module mod;
    mod.onInit();
    mod.enableAnimations = false; // instant open/close for deterministic assertions
    mod.setMasterEnabled(true);
    assert(mod.enabled);
    assert(mod.isOverlayOpen());

    // Fire LocalPlayerTickEvent -> populates full world snapshot.
    bedrocktools::events::LocalPlayerTickEvent tickEv{
        reinterpret_cast<bedrocktools::sdk::Player*>(g_fakePlayerBuf)
    };
    g_fakeSolidQueries = 0;
    bedrocktools::events::bus().publish(tickEv);
    assert(g_fakeSolidQueries <= b3::HighestBlockScanner::kQueriesPerTick);

    const auto snap = mod.currentSnapshot();
    assert(snap.hasPlayer);
    assert(near(snap.posX, 100.5f));
    assert(near(snap.posY, 65.0f)); // exact feet Y from AABB.min.y, not eye height 66.62
    assert(near(snap.posZ, -20.25f));
    assert(near(snap.velX, 5.0f));

    // Sneaking drops StateVector eye Y by 0.35 while feet Y stays 65.0 -> posY stays 65.0 and velY == 0.
    const bedrocktools::sdk::Vec3 sneakPos{100.5f, 66.27f, -20.25f};
    const bedrocktools::sdk::AABB sneakBox{{100.2f, 65.0f, -20.55f}, {100.8f, 66.5f, -19.95f}};
    std::memcpy(g_fakeStateVecBuf + off::StateVectorComponent::mPosition, &sneakPos, sizeof(sneakPos));
    std::memcpy(g_fakeAabbBuf + off::AABBShapeComponent::mAABB, &sneakBox, sizeof(sneakBox));
    bedrocktools::events::bus().publish(tickEv);
    const auto sneakSnap = mod.currentSnapshot();
    assert(near(sneakSnap.posY, 65.0f));
    assert(near(sneakSnap.velY, 0.0f));
    assert(snap.biomeId == "savanna");
    assert(snap.hasLight && snap.lightLevel == 15);
    // Scanning is budgeted per tick; the initial snapshot has not reached y=72 yet.
    assert(!snap.hasHighestBlock);
    for (int i = 0; i < 3; ++i) {
        const int before = g_fakeSolidQueries;
        bedrocktools::events::bus().publish(tickEv);
        assert(g_fakeSolidQueries - before <= b3::HighestBlockScanner::kQueriesPerTick);
    }
    const auto scanSnap = mod.currentSnapshot();
    assert(scanSnap.hasHighestBlock && scanSnap.highestBlockY == 72);
    assert(snap.hasWorldTime && snap.worldTicks == 78000);
    assert(snap.hasWeather && near(snap.rainLevel, 0.75f));
    assert(snap.hasTargetedBlock && snap.targetBlockId == "minecraft:lantern" && snap.targetBlockLight == 15);
    assert(snap.hasEntities && snap.entityTotal == 2 && snap.entityPlayers == 1 && snap.entityMonsters == 1);
    assert(snap.hasFov && near(snap.fov, 85.0f));
    assert(snap.hasRenderDistance && snap.renderDistanceChunks == 16);
    assert(snap.hasPerspective && snap.perspective == 1);
    assert(snap.hasPing && snap.pingMs == 37);
    assert(snap.dimensionId == 0);

    // Dimension readout regression test: Nether (Dimension::mId = 1) & The End (2)
    // must report minecraft:the_nether / minecraft:the_end (not stuck on overworld!).
    {
        const int netherId = 1;
        g_fakeDimId = 1;
        std::memcpy(g_fakeDimensionBuf + off::Dimension::mId, &netherId, sizeof(netherId));
        bedrocktools::events::bus().publish(tickEv);
        const auto netherSnap = mod.currentSnapshot();
        assert(netherSnap.dimensionId == 1);
        assert(std::string_view(b3::dimensionName(netherSnap.dimensionId)) == "minecraft:the_nether");

        // Also test BlockSource::dimensionId() fallback (vtable slot 19) when Dimension::mId is invalid.
        const int invalidId = -1;
        g_fakeDimId = 2; // The End
        std::memcpy(g_fakeDimensionBuf + off::Dimension::mId, &invalidId, sizeof(invalidId));
        bedrocktools::events::bus().publish(tickEv);
        const auto endSnap = mod.currentSnapshot();
        assert(endSnap.dimensionId == 2);
        assert(std::string_view(b3::dimensionName(endSnap.dimensionId)) == "minecraft:the_end");

        // Restore Overworld for subsequent tests.
        const int owId = 0;
        g_fakeDimId = 0;
        std::memcpy(g_fakeDimensionBuf + off::Dimension::mId, &owId, sizeof(owId));
    }
    assert(snap.isIntegratedServer);

    // Render frame -> emits DrawCommands!
    pl::modmenu::g_fakeSubmittedCommands.clear();
    mod.onFrame();
    assert(!pl::modmenu::g_fakeSubmittedCommands.empty());
    bool foundLantern = false;
    bool foundSavanna = false;
    for (const auto& cmd : pl::modmenu::g_fakeSubmittedCommands) {
        if (cmd.type == pl::modmenu::DrawCommandType::Text) {
            if (cmd.text.find("minecraft:lantern") != std::string::npos) foundLantern = true;
            if (cmd.text.find("minecraft:savanna") != std::string::npos) foundSavanna = true;
        }
    }
    assert(foundLantern);
    assert(foundSavanna);

    // Container screen auto-hide hides overlay, closing restores it.
    bedrocktools::events::ScreenStateEvent openContainer{
        bedrocktools::events::ScreenKind::Container,
        bedrocktools::events::ScreenPhase::Opened,
        nullptr
    };
    bedrocktools::events::bus().publish(openContainer);
    const int beforeHidden = g_fakeSolidQueries;
    bedrocktools::events::bus().publish(tickEv);
    assert(g_fakeSolidQueries == beforeHidden);
    mod.onFrame();
    assert(pl::modmenu::g_fakeSubmittedCommands.empty());

    bedrocktools::events::ScreenStateEvent closeContainer{
        bedrocktools::events::ScreenKind::Container,
        bedrocktools::events::ScreenPhase::Closed,
        nullptr
    };
    bedrocktools::events::bus().publish(closeContainer);
    mod.onFrame();
    assert(!pl::modmenu::g_fakeSubmittedCommands.empty());

    // Pressing F3 key toggles overlay off & clears DrawCommands!
    assert(mod.onKeyEvent(b3::kAndroidKeyCodeF3, true));
    assert(!mod.isOverlayOpen());
    mod.onFrame();
    assert(pl::modmenu::g_fakeSubmittedCommands.empty());

    // Pressing F3 again toggles back on!
    assert(mod.onKeyEvent(b3::kAndroidKeyCodeF3, true));
    assert(mod.isOverlayOpen());
    mod.onFrame();
    assert(!pl::modmenu::g_fakeSubmittedCommands.empty());

    // Now test Targeted Entity path (with § color code stripping, HP attribute, and distance).
    const int entityType = off::HitResult::TypeEntity;
    std::memcpy(g_fakeHitResultBuf + off::HitResult::mType, &entityType, sizeof(entityType));

    // Give target mob position (103.5, 65.0, -24.25) -> 5.0m away from player (100.5, 65.0, -20.25).
    alignas(8) std::byte targetStateBuf[64]{};
    const bedrocktools::sdk::Vec3 mobPos{103.5f, 65.0f, -24.25f};
    std::memcpy(targetStateBuf + off::StateVectorComponent::mPosition, &mobPos, sizeof(mobPos));
    void* targetSvPtr = targetStateBuf;
    std::memcpy(g_fakeTargetMobBuf + off::Actor::mStateVectorComponent, &targetSvPtr, sizeof(targetSvPtr));

    // Name tag with Minecraft color codes: "§cWither Skeleton" (18 bytes -> SSO).
    writeLibcxxSso(g_fakeTargetMobBuf + off::Actor::mFilteredNameTag, "\xC2\xA7" "cWither Skeleton");

    // Health attribute: 18.5 HP.
    const float hp = 18.5f;
    std::memcpy(g_fakeHealthAttrBuf + off::AttributeInstance::mCurrentValue, &hp, sizeof(hp));
    void* healthPtr = g_fakeHealthAttrBuf;
    std::memcpy(g_fakeTargetMobBuf + off::Mob::mHealthAttribute, &healthPtr, sizeof(healthPtr));

    bedrocktools::events::bus().publish(tickEv);
    const auto entSnap = mod.currentSnapshot();
    assert(!entSnap.hasTargetedBlock);
    assert(entSnap.hasTargetedEntity);
    assert(entSnap.targetEntityName == "Wither Skeleton");
    assert(entSnap.targetEntityType == "Monster");
    assert(entSnap.hasTargetEntityHealth && near(entSnap.targetEntityHealth, 18.5f));
    assert(near(entSnap.targetEntityDistance, 5.0f, 0.05f));

    pl::modmenu::g_fakeSubmittedCommands.clear();
    mod.onFrame();
    bool foundWither = false;
    for (const auto& cmd : pl::modmenu::g_fakeSubmittedCommands) {
        if (cmd.type == pl::modmenu::DrawCommandType::Text &&
            cmd.text.find("Wither Skeleton (18.5 HP | 5.0m)") != std::string::npos) {
            foundWither = true;
        }
    }
    assert(foundWither);

    // Config save/load + menu config change round-trip.
    assert(mod.onMenuConfigChanged("fontScale", "1.5"));
    assert(mod.onMenuConfigChanged("backgroundColor", "#112233"));
    assert(mod.onMenuConfigChanged("showSystem", "false"));
    assert(mod.onMenuConfigChanged("whiteText", "true"));
    assert(mod.whiteText == true);
    assert(mod.buildConfig().whiteText == true);
    assert(mod.onMenuConfigChanged("nativeCoords", "Only On F3"));
    assert(mod.nativeCoordsMode == b3::kNativeCoordsOnlyOnF3);

    // Rendering with whiteText enabled submits exclusively white foreground (and dark-gray shadow) text.
    pl::modmenu::g_fakeSubmittedCommands.clear();
    mod.onFrame();
    std::size_t whiteTextCmdCount = 0;
    for (const auto& cmd : pl::modmenu::g_fakeSubmittedCommands) {
        if (cmd.type == pl::modmenu::DrawCommandType::Text) {
            ++whiteTextCmdCount;
            assert(cmd.color == 0xFFFFFFFFu || cmd.color == b3::shadowColor(0xFFFFFFFFu));
        }
    }
    assert(whiteTextCmdCount > 0);

    nlohmann::json saved;
    mod.saveConfig(saved);
    assert(saved["nativeCoords"].get<std::string>() == "1,Always Hide,Only On F3,Vanilla");
    assert(saved["whiteText"].get<bool>() == true);
    mod.setMasterEnabled(false);
    assert(pl::modmenu::g_fakeSubmittedCommands.empty());

    BetterF3Module restored;
    restored.loadConfig(saved);
    assert(near(restored.fontScale, 1.5f));
    assert(restored.backgroundColor == "#112233");
    assert(restored.showSystem == false);
    assert(restored.whiteText == true);
    assert(restored.nativeCoordsMode == b3::kNativeCoordsOnlyOnF3);
}

void testNativeCoordsLogicAndParsing() {
    // Radio parsing & formatting.
    assert(b3::nativeCoordsRadioValue(b3::kNativeCoordsAlwaysHide) == "0,Always Hide,Only On F3,Vanilla");
    assert(b3::nativeCoordsRadioValue(b3::kNativeCoordsOnlyOnF3) == "1,Always Hide,Only On F3,Vanilla");
    assert(b3::nativeCoordsRadioValue(b3::kNativeCoordsVanilla) == "2,Always Hide,Only On F3,Vanilla");
    assert(b3::parseNativeCoordsRadio("0") == b3::kNativeCoordsAlwaysHide);
    assert(b3::parseNativeCoordsRadio("1") == b3::kNativeCoordsOnlyOnF3);
    assert(b3::parseNativeCoordsRadio("2") == b3::kNativeCoordsVanilla);
    assert(b3::parseNativeCoordsRadio("Always Hide") == b3::kNativeCoordsAlwaysHide);
    assert(b3::parseNativeCoordsRadio("Only On F3,Always Hide,Only On F3,Vanilla") == b3::kNativeCoordsOnlyOnF3);
    assert(b3::parseNativeCoordsRadio("Vanilla") == b3::kNativeCoordsVanilla);
    assert(b3::parseNativeCoordsRadio("bogus", b3::kNativeCoordsOnlyOnF3) == b3::kNativeCoordsOnlyOnF3);

    // Suppression truth table.
    assert(!b3::shouldSuppressNativeCoords(false, b3::kNativeCoordsAlwaysHide, false));
    assert(!b3::shouldSuppressNativeCoords(false, b3::kNativeCoordsOnlyOnF3, false));
    assert(b3::shouldSuppressNativeCoords(true, b3::kNativeCoordsAlwaysHide, false));
    assert(b3::shouldSuppressNativeCoords(true, b3::kNativeCoordsAlwaysHide, true));
    assert(b3::shouldSuppressNativeCoords(true, b3::kNativeCoordsOnlyOnF3, false));
    assert(!b3::shouldSuppressNativeCoords(true, b3::kNativeCoordsOnlyOnF3, true));
    assert(!b3::shouldSuppressNativeCoords(true, b3::kNativeCoordsVanilla, false));
    assert(!b3::shouldSuppressNativeCoords(true, b3::kNativeCoordsVanilla, true));

    // Multilingual + custom pack coordinate line parsing.
    {
        const auto p = b3::parseNativeCoordLine("Position: 100, 65, -21");
        assert(p.valid && p.hasColon && p.hasKnownPrefix && p.x == 100 && p.y == 65 && p.z == -21);
    }
    {
        // Arabic with BiDi LRM mark + Arabic-Indic digits + Arabic comma.
        const std::string ar =
            "\xD8\xA7\xD9\x84\xD9\x85\xD9\x88\xD9\x82\xD8\xB9: "
            "\xE2\x80\x8E\xD9\xA1\xD9\xA0\xD9\xA0\xD8\x8C "
            "\xD9\xA6\xD9\xA5\xD8\x8C "
            "-\xD9\xA2\xD9\xA1";
        const auto p = b3::parseNativeCoordLine(ar);
        assert(p.valid && p.hasColon && p.hasKnownPrefix && p.x == 100 && p.y == 65 && p.z == -21);
    }
    {
        // Chinese with full-width colon.
        const auto p = b3::parseNativeCoordLine("\xE4\xBD\x8D\xE7\xBD\xAE\xEF\xBC\x9A-500, -64, 12345");
        assert(p.valid && p.hasColon && p.hasKnownPrefix && p.x == -500 && p.y == -64 && p.z == 12345);
    }
    {
        // Russian + Spanish + color-coded resource pack + Agent Pos second line.
        assert(b3::parseNativeCoordLine("\xD0\x9F\xD0\xBE\xD0\xB7\xD0\xB8\xD1\x86\xD0\xB8\xD1\x8F: 10, 70, 20").hasKnownPrefix);
        assert(b3::parseNativeCoordLine("Coordenadas: 10, 70, 20").hasKnownPrefix);
        const auto colored = b3::parseNativeCoordLine("\xC2\xA7" "aPos: \xC2\xA7" "f100, 65, -21");
        assert(colored.valid && colored.hasKnownPrefix && colored.x == 100 && colored.y == 65 && colored.z == -21);
        const auto agent = b3::parseNativeCoordLine("Position: 100, 65, -21\nAgent Pos: 102, 65, -21");
        assert(agent.valid && agent.x == 100 && agent.y == 65 && agent.z == -21);
        const auto unicodeMinus = b3::parseNativeCoordLine("Position: \xE2\x88\x92" "12, 64, \xE2\x88\x92" "34");
        assert(unicodeMinus.valid && unicodeMinus.x == -12 && unicodeMinus.y == 64 && unicodeMinus.z == -34);
    }

    // False-positive rejections (chat, Days Played, commands, copy-coords box, paragraphs).
    assert(!b3::parseNativeCoordLine("Days played: 12").valid);
    assert(!b3::parseNativeCoordLine("<Steve> 100, 65, -21").valid);
    assert(!b3::parseNativeCoordLine("[VIP] Steve: 100, 65, -21").valid);
    assert(!b3::parseNativeCoordLine("Teleported Steve to 100, 65, -21").valid);
    assert(!b3::parseNativeCoordLine("100 65 -21").valid);
    assert(!b3::parseNativeCoordLine("100, 65, -21 is my base").valid);
    assert(!b3::parseNativeCoordLine("/tp 100 65 -21").valid);
    assert(!b3::parseNativeCoordLine("Position: 1, 2, 3\nLine2: 4, 5, 6\nLine3: 7, 8, 9").valid);

    // Matching context rules: live coords (even unknown prefix / right-side HUD), sticky rect (teleport), Frame-0 prefix (with notch padding).
    b3::NativeCoordMatchContext liveCtx{};
    liveCtx.hasPlayerPos = true;
    liveCtx.playerBx = 100;
    liveCtx.playerBy = 65;
    liveCtx.playerBz = -21;

    const b3::UiRect customRightRect{320.0f, 12.0f, 415.0f, 22.0f};
    assert(b3::matchesNativeCoordsText("MyLoc: 101, 65, -20", customRightRect, liveCtx));
    assert(!b3::matchesNativeCoordsText("MyLoc: 900, 65, -20", customRightRect, liveCtx));

    // Sticky rect catches instant /tp jump before next tick updates live coords.
    b3::NativeCoordMatchContext stickyCtx = liveCtx;
    stickyCtx.hasStickyRect = true;
    stickyCtx.stickyRect = b3::UiRect{3.0f, 52.0f, 95.0f, 62.0f};
    assert(b3::matchesNativeCoordsText("Position: 5000, 70, -3000", b3::UiRect{3.0f, 52.0f, 110.0f, 62.0f}, stickyCtx));

    // Frame-0 join fallback (before first tick) with Android camera-cutout safe-area padding (x0 = 48).
    b3::NativeCoordMatchContext frame0Ctx{};
    assert(b3::matchesNativeCoordsText("Position: 0, 64, 0", b3::UiRect{48.0f, 34.0f, 130.0f, 44.0f}, frame0Ctx));
    assert(!b3::matchesNativeCoordsText("MyLoc: 0, 64, 0", b3::UiRect{48.0f, 34.0f, 130.0f, 44.0f}, frame0Ctx));

    // Background rect matcher (textures/ui/Black = [textW + 6, textH + 2] around bottom_middle label).
    const b3::UiRect txtRect{3.0f, 52.0f, 95.0f, 62.0f};
    assert(b3::matchesNativeCoordBackground(b3::UiRect{0.0f, 50.0f, 98.0f, 62.0f}, txtRect));
    // Digit count growth (+12px wider) still matched smoothly without flicker.
    assert(b3::matchesNativeCoordBackground(b3::UiRect{0.0f, 50.0f, 110.0f, 62.0f}, txtRect));
    // Days Played box directly below (y = 62..74) must NOT be suppressed!
    assert(!b3::matchesNativeCoordBackground(b3::UiRect{0.0f, 62.0f, 92.0f, 74.0f}, txtRect));
    // Paper doll above (y = 0..40) must NOT be suppressed!
    assert(!b3::matchesNativeCoordBackground(b3::UiRect{0.0f, 0.0f, 30.0f, 40.0f}, txtRect));
    // Full-screen overlay must NOT be suppressed!
    assert(!b3::matchesNativeCoordBackground(b3::UiRect{0.0f, 0.0f, 480.0f, 270.0f}, txtRect));
}

void testNativeCoordsDetoursEndToEnd() {
    // Reset native coord globals cleanly.
    s_hasLiveBlockPos.store(false, std::memory_order_relaxed);
    s_lastLivePosMs.store(0, std::memory_order_relaxed);
    s_hasCoordRect.store(false, std::memory_order_relaxed);
    s_lastRenderSuppressState.store(false, std::memory_order_relaxed);
    s_meshInvalidateGen.store(0, std::memory_order_relaxed);
    {
        std::lock_guard lock(s_nativeCoordMutex);
        s_coordRect = {};
        s_coordRectSeenMs = 0;
        s_lastBgSuppressedMs = 0;
        s_lastDiscoveryResetMs = 0;
        s_discoveryResetDoneForRect = false;
        s_invalidatedContexts = {};
        s_invalidatedCursor = 0;
    }

    static int g_drawText6Calls = 0;
    static int g_drawText7Calls = 0;
    static int g_drawImageCalls = 0;
    static int g_drawNinesliceCalls = 0;
    static int g_screenViewCalls = 0;
    static int g_removePersistentMeshesCalls = 0;
    g_drawText6Calls = 0;
    g_drawText7Calls = 0;
    g_drawImageCalls = 0;
    g_drawNinesliceCalls = 0;
    g_screenViewCalls = 0;
    g_removePersistentMeshesCalls = 0;

    s_drawText6Original = [](void*, void*, const UiRectArea*, std::uintptr_t, std::uintptr_t,
                             std::uintptr_t, std::uintptr_t, std::uintptr_t, std::uintptr_t, float) {
        ++g_drawText6Calls;
    };
    s_drawText7Original = [](void*, void*, const UiRectArea*, std::uintptr_t, std::uintptr_t,
                             std::uintptr_t, std::uintptr_t, std::uintptr_t, std::uintptr_t, float) {
        ++g_drawText7Calls;
    };
    s_drawImageOriginal = [](void*, const void*, const UiVec2*, const UiVec2*, const UiVec2*, const UiVec2*, bool) {
        ++g_drawImageCalls;
    };
    s_drawNinesliceOriginal = [](void*, const void*, const UiNinesliceHead*) {
        ++g_drawNinesliceCalls;
    };
    s_screenViewRenderOriginal = [](void*, void*) {
        ++g_screenViewCalls;
    };

    // Helper constructing a vanilla Black.json (nineslice_size = 1) NinesliceInfo prefix for [x, y, w, h].
    auto makeBlackNineslice = [](float x, float y, float w, float h) {
        UiNinesliceHead ns{};
        ns.topLeft = {{x, y}, {1.0f, 1.0f}, {0.0f, 0.0f}, {0.5f, 0.5f}};
        ns.topRight = {{x + w - 1.0f, y}, {1.0f, 1.0f}, {0.5f, 0.0f}, {0.5f, 0.5f}};
        ns.bottomLeft = {{x, y + h - 1.0f}, {1.0f, 1.0f}, {0.0f, 0.5f}, {0.5f, 0.5f}};
        ns.bottomRight = {{x + w - 1.0f, y + h - 1.0f}, {1.0f, 1.0f}, {0.5f, 0.5f}, {0.5f, 0.5f}};
        return ns;
    };

    // Fake MinecraftUIRenderContext with verified vtable slots 9, 10, 31, 32, 33.
    static auto fakeNoop = +[](void*) {};
    static auto fakeRemoveMeshes = +[](void*) { ++g_removePersistentMeshesCalls; };
    std::array<void*, off::VTable::MinecraftUIRenderContextGetTexture + 1> fakeUiVtable{};
    fakeUiVtable[off::VTable::MinecraftUIRenderContextDrawImage] = reinterpret_cast<void*>(fakeNoop);
    fakeUiVtable[off::VTable::MinecraftUIRenderContextDrawNineslice] = reinterpret_cast<void*>(fakeNoop);
    fakeUiVtable[off::VTable::MinecraftUIRenderContextFinish] = reinterpret_cast<void*>(fakeNoop);
    fakeUiVtable[off::VTable::MinecraftUIRenderContextRemovePersistentMeshes] = reinterpret_cast<void*>(fakeRemoveMeshes);
    fakeUiVtable[off::VTable::MinecraftUIRenderContextGetTexture] = reinterpret_cast<void*>(fakeNoop);
    struct FakeUiContext {
        void** vtable;
    } fakeUiCtx{fakeUiVtable.data()};

    BetterF3Module mod;
    mod.onInit();
    mod.enableAnimations = false;
    // Exact real-device scenario: start with F3 OPEN in OnlyOnF3 mode, then close F3!
    mod.autoStart = true;
    mod.setNativeCoordsMode(b3::kNativeCoordsOnlyOnF3);
    mod.setMasterEnabled(true);
    assert(mod.enabled && mod.isOverlayOpen());
    assert(!mod.shouldSuppressNativeCoords());

    bedrocktools::events::LocalPlayerTickEvent tickEv{
        reinterpret_cast<bedrocktools::sdk::Player*>(g_fakePlayerBuf)
    };
    bedrocktools::events::bus().publish(tickEv);
    assert(s_hasLiveBlockPos.load());
    assert(s_liveBx.load() == 100 && s_liveBy.load() == 65 && s_liveBz.load() == -21);

    alignas(8) std::byte longStr[24]{};
    const std::string coordText = "Position: 100, 65, -21";
    const std::uint64_t cap = 0x41ULL; // bit 0 = 1 -> long libc++ string
    const std::size_t sz = coordText.size();
    const char* dataPtr = coordText.c_str();
    std::memcpy(longStr + 0, &cap, 8);
    std::memcpy(longStr + 8, &sz, 8);
    std::memcpy(longStr + 16, &dataPtr, 8);
    float fakeColor[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    const UiRectArea coordArea{3.0f, 95.0f, 52.0f, 62.0f}; // {x0, x1, y0, y1}
    const UiNinesliceHead coordBgNs = makeBlackNineslice(0.0f, 50.0f, 98.0f, 12.0f);
    const UiNinesliceHead daysBgNs = makeBlackNineslice(0.0f, 62.0f, 86.0f, 12.0f);

    // While F3 is open in OnlyOnF3, both backdrop nineslice and text render normally.
    screenViewRenderDetour(nullptr, &fakeUiCtx);
    drawNinesliceDetour(&fakeUiCtx, nullptr, &coordBgNs);
    drawTextSlot6Detour(&fakeUiCtx, nullptr, &coordArea,
                        reinterpret_cast<std::uintptr_t>(longStr),
                        reinterpret_cast<std::uintptr_t>(fakeColor),
                        0, 0, 0, 0, 1.0f);
    assert(g_drawNinesliceCalls == 1);
    assert(g_drawText6Calls == 1);

    // Now CLOSE F3 -> suppress flips false -> true!
    // Frame 1: persistent meshes cleared; player_position (drawNineslice) draws BEFORE
    // player_position_text (drawText) has ever discovered s_coordRect -> drawText discovers
    // s_coordRect and schedules ONE follow-up removePersistentMeshes for Frame 2!
    assert(mod.onKeyEvent(b3::kAndroidKeyCodeF3, true));
    assert(!mod.isOverlayOpen());
    assert(mod.shouldSuppressNativeCoords());

    const int meshesBeforeClose = g_removePersistentMeshesCalls;
    screenViewRenderDetour(nullptr, &fakeUiCtx);
    assert(g_removePersistentMeshesCalls == meshesBeforeClose + 1);
    drawNinesliceDetour(&fakeUiCtx, nullptr, &coordBgNs); // s_coordRect not known yet -> draws once
    assert(g_drawNinesliceCalls == 2);
    drawTextSlot6Detour(&fakeUiCtx, nullptr, &coordArea,
                        reinterpret_cast<std::uintptr_t>(longStr),
                        reinterpret_cast<std::uintptr_t>(fakeColor),
                        0, 0, 0, 0, 1.0f);
    assert(g_drawText6Calls == 1); // Text suppressed AND discovery reset queued!

    // Frame 2: ScreenView::render clears persistent meshes again -> now drawNineslice
    // SUPPRESSES textures/ui/Black cleanly while Days Played nineslice below passes through!
    screenViewRenderDetour(nullptr, &fakeUiCtx);
    assert(g_removePersistentMeshesCalls == meshesBeforeClose + 2);
    drawNinesliceDetour(&fakeUiCtx, nullptr, &coordBgNs);
    assert(g_drawNinesliceCalls == 2); // Black.json nineslice SUPPRESSED!
    drawNinesliceDetour(&fakeUiCtx, nullptr, &daysBgNs);
    assert(g_drawNinesliceCalls == 3); // Days Played nineslice PASSED THROUGH!
    drawTextSlot6Detour(&fakeUiCtx, nullptr, &coordArea,
                        reinterpret_cast<std::uintptr_t>(longStr),
                        reinterpret_cast<std::uintptr_t>(fakeColor),
                        0, 0, 0, 0, 1.0f);
    assert(g_drawText6Calls == 1);

    // Frame 3+: steady state -> zero extra mesh invalidations (no thrashing!).
    screenViewRenderDetour(nullptr, &fakeUiCtx);
    assert(g_removePersistentMeshesCalls == meshesBeforeClose + 2);

    // Standing still > 5s (s_coordRectSeenMs aged out while LocalPlayerTickEvent stays alive)
    // must STILL suppress drawNineslice on any HUD rebuild!
    {
        std::lock_guard lock(s_nativeCoordMutex);
        s_coordRectSeenMs = steadyNowMs() - 10000;
    }
    drawNinesliceDetour(&fakeUiCtx, nullptr, &coordBgNs);
    assert(g_drawNinesliceCalls == 2 + 1); // Still suppressed! (count remains 3)

    // Non-coordinate label ("Days played: 5") via slot 6 -> PASSED THROUGH!
    alignas(8) std::byte daysStr[24]{};
    writeLibcxxSso(daysStr, "Days played: 5");
    const UiRectArea daysArea{3.0f, 80.0f, 64.0f, 74.0f};
    drawTextSlot6Detour(&fakeUiCtx, nullptr, &daysArea,
                        reinterpret_cast<std::uintptr_t>(daysStr),
                        reinterpret_cast<std::uintptr_t>(fakeColor),
                        0, 0, 0, 0, 1.0f);
    assert(g_drawText6Calls == 2);

    // Slot 7 with std::string_view (data in a3, len in a4) in Arabic -> SUPPRESSED!
    const std::string arCoord = "\xD8\xA7\xD9\x84\xD9\x85\xD9\x88\xD9\x82\xD8\xB9: 100, 65, -21";
    drawTextSlot7Detour(&fakeUiCtx, nullptr, &coordArea,
                        reinterpret_cast<std::uintptr_t>(arCoord.data()),
                        static_cast<std::uintptr_t>(arCoord.size()),
                        reinterpret_cast<std::uintptr_t>(fakeColor),
                        0, 0, 0, 1.0f);
    assert(g_drawText7Calls == 0);

    // Non-nineslice custom packs using drawImage (slot 9) are ALSO suppressed!
    const UiVec2 coordBgPos{0.0f, 50.0f};
    const UiVec2 coordBgSize{98.0f, 12.0f};
    const UiVec2 uv0{0.0f, 0.0f};
    const UiVec2 uv1{1.0f, 1.0f};
    drawImageDetour(&fakeUiCtx, nullptr, &coordBgPos, &coordBgSize, &uv0, &uv1, false);
    assert(g_drawImageCalls == 0); // Suppressed!
    const UiVec2 daysBgPos{0.0f, 62.0f};
    const UiVec2 daysBgSize{86.0f, 12.0f};
    drawImageDetour(&fakeUiCtx, nullptr, &daysBgPos, &daysBgSize, &uv0, &uv1, false);
    assert(g_drawImageCalls == 1); // Passed through!

    // Re-opening F3 in OnlyOnF3 restores BOTH nineslice backdrop AND text immediately!
    assert(mod.onKeyEvent(b3::kAndroidKeyCodeF3, true));
    assert(mod.isOverlayOpen());
    assert(!mod.shouldSuppressNativeCoords());
    screenViewRenderDetour(nullptr, &fakeUiCtx);
    assert(g_removePersistentMeshesCalls == meshesBeforeClose + 3);
    drawNinesliceDetour(&fakeUiCtx, nullptr, &coordBgNs);
    assert(g_drawNinesliceCalls == 4); // Visible again!
    drawImageDetour(&fakeUiCtx, nullptr, &coordBgPos, &coordBgSize, &uv0, &uv1, false);
    assert(g_drawImageCalls == 2); // Visible again!
    drawTextSlot6Detour(&fakeUiCtx, nullptr, &coordArea,
                        reinterpret_cast<std::uintptr_t>(longStr),
                        reinterpret_cast<std::uintptr_t>(fakeColor),
                        0, 0, 0, 0, 1.0f);
    assert(g_drawText6Calls == 3); // Visible again!

    // Closing F3 a second time suppresses BOTH nineslice AND text on Frame 1 immediately!
    assert(mod.onKeyEvent(b3::kAndroidKeyCodeF3, true));
    assert(!mod.isOverlayOpen());
    assert(mod.shouldSuppressNativeCoords());
    screenViewRenderDetour(nullptr, &fakeUiCtx);
    assert(g_removePersistentMeshesCalls == meshesBeforeClose + 4);
    drawNinesliceDetour(&fakeUiCtx, nullptr, &coordBgNs);
    assert(g_drawNinesliceCalls == 4); // Suppressed on Frame 1!
    drawTextSlot6Detour(&fakeUiCtx, nullptr, &coordArea,
                        reinterpret_cast<std::uintptr_t>(longStr),
                        reinterpret_cast<std::uintptr_t>(fakeColor),
                        0, 0, 0, 0, 1.0f);
    assert(g_drawText6Calls == 3); // Suppressed on Frame 1!

    // Switching to AlwaysHide suppresses even while F3 is open.
    assert(mod.onKeyEvent(b3::kAndroidKeyCodeF3, true)); // Re-open F3
    mod.setNativeCoordsMode(b3::kNativeCoordsAlwaysHide);
    assert(mod.shouldSuppressNativeCoords());
    drawNinesliceDetour(&fakeUiCtx, nullptr, &coordBgNs);
    assert(g_drawNinesliceCalls == 4); // Still suppressed!

    // Leaving the world (no tick updates + stale rect) clears cached rect so Main Menu is safe!
    s_lastLivePosMs.store(steadyNowMs() - 10000, std::memory_order_relaxed);
    {
        std::lock_guard lock(s_nativeCoordMutex);
        s_coordRectSeenMs = steadyNowMs() - 10000;
    }
    drawNinesliceDetour(&fakeUiCtx, nullptr, &coordBgNs);
    assert(g_drawNinesliceCalls == 5); // Main menu untouched!
    assert(!s_hasCoordRect.load());

    // Disabling BetterF3 module immediately restores vanilla native coordinates!
    mod.setMasterEnabled(false);
    assert(!mod.shouldSuppressNativeCoords());
    screenViewRenderDetour(nullptr, &fakeUiCtx);
    drawTextSlot6Detour(&fakeUiCtx, nullptr, &coordArea,
                        reinterpret_cast<std::uintptr_t>(longStr),
                        reinterpret_cast<std::uintptr_t>(fakeColor),
                        0, 0, 0, 0, 1.0f);
    assert(g_drawText6Calls == 4); // Vanilla restored!
}

} // namespace

int main() {
    testTextMeasurementAndColors();
    testFpsTrackerAndSlideAnimator();
    testFpsTrackerMatchesSortedReference();
    testHighestBlockScanner();
    testWorldMathAndFormatting();
    testLineBuilderAndLayoutEngine();
    testLibcxxStringSafeReader();
    testProductionModuleEndToEnd();
    testNativeCoordsLogicAndParsing();
    testNativeCoordsDetoursEndToEnd();
    std::cout << "betterf3_test passed\n";
    return 0;
}
