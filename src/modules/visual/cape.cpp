#include <bedrocktools/modules/visual/cape.hpp>

#include "modules/ModuleRegistry.hpp"

#include <bedrocktools/sdk/Offsets.hpp>
#include <bedrocktools/sdk/Types.hpp>
#include <bedrocktools/events/EventBus.hpp>
#include <bedrocktools/memory/Signatures.hpp>
#include "../../config/ConfigManager.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <vector>

namespace {

using namespace bedrocktools::sdk::offsets;

// ---------------------------------------------------------------------------
// Safe access to the player's cape image (mce::Image inside SerializedSkinImpl)
// ---------------------------------------------------------------------------

struct CapeImageInfo {
    void* pixelPtr = nullptr;   // mce::Blob::mBlob  (Image + 0x18)
    std::uint32_t width = 0;    // Image + 0x04
    std::uint32_t height = 0;   // Image + 0x08
    std::uint32_t format = 0;   // Image + 0x00  (3 = RGBA8Unorm)
    std::size_t pixelSize = 0;  // mce::Blob::mSize  (Image + 0x28)
};

static void* getPlayerSkinRef(void* player) {
    std::uintptr_t addr = (std::uintptr_t)player;
    if (addr < 0x1000) return nullptr;
    return *(void**)(addr + Player::mSkin);  // 0xA18
}

static void* getSkinImpl(void* skinRef) {
    if (!skinRef) return nullptr;
    return *(void**)(skinRef);  // SerializedSkinRef::mSkinImpl = 0
}

static CapeImageInfo getCapeImageInfo(void* skinImpl) {
    CapeImageInfo info{};
    if (!skinImpl) return info;

    std::uintptr_t base = (std::uintptr_t)skinImpl + SerializedSkinImpl::mCapeImage;  // 168

    info.format  = *(std::uint32_t*)(base + Image::mImageFormat);      // 0x00
    info.width   = *(std::uint32_t*)(base + SkinImage::mWidth);        // 0x04
    info.height  = *(std::uint32_t*)(base + SkinImage::mHeight);       // 0x08
    info.pixelPtr = *(void**)(base + Image::mBytesOffset);             // 0x18  mce::Blob::mBlob
    info.pixelSize = *(std::size_t*)(base + Image::mBlobSizeOffset);   // 0x28  mce::Blob::mSize

    return info;
}

// ---------------------------------------------------------------------------
// Player tracking (same helpers as Wings, kept minimal)
// ---------------------------------------------------------------------------

struct AABB {
    bedrocktools::sdk::Vec3 min{0, 0, 0};
    bedrocktools::sdk::Vec3 max{0, 0, 0};
};

static AABB getActorAABB(void* actor) {
    AABB aabb{};
    std::uintptr_t actorAddr = (std::uintptr_t)actor;
    if (actorAddr < 0x1000) return aabb;
    std::uintptr_t builtInPtr = *(std::uintptr_t*)(actorAddr + Actor::mStateVectorComponent);
    if (builtInPtr < 0x1000) return aabb;
    std::uintptr_t aabbComp = *(std::uintptr_t*)(actorAddr + Actor::mStateVectorComponent + BuiltInActorComponents::mAABBShapeComponent);
    if (aabbComp < 0x1000) return aabb;
    aabb = *(AABB*)(aabbComp + AABBShapeComponent::mAABB);
    return aabb;
}

} // namespace

// ===========================================================================
// CapeModule
// ===========================================================================

CapeModule::CapeModule()
    : Module("Wavey Capes", "Makes your original cape wave with your movement. Modifies the game's cape texture pixels directly (mCapeImage) so the vanilla cape itself becomes wavy - no overlay, no skin replacement.") {
    showInMenu = true;
    moduleId = "cape.waveycapes"; // stable id without spaces
    hideInHudEditor = true;
}

CapeModule::~CapeModule() {}

void CapeModule::onInit() {
    // Resolve CapeRenderer signature (kept for future direct mesh hooking;
    // current implementation modifies mCapeImage pixels instead).
    std::uintptr_t addr = bedrocktools::memory::resolve(bedrocktools::memory::SignatureId::CapeRenderer);
    if (addr != 0) m_patchTarget = (void*)addr;

    bedrocktools::events::bus().subscribe<bedrocktools::events::LocalPlayerTickEvent>(
        [this](auto& event) {
            this->onLocalPlayerTick(event.player);
        });
}

void CapeModule::onEnable() {
    std::lock_guard<std::mutex> lock(m_animationMutex);
    m_waveTime = 0.0f;
    m_intensity = 0.0f;
    m_glide = 0.0f;
    m_prevIntensity = 0.0f;
    m_prevGlide = 0.0f;
    m_horizontalSpeed = 0.0f;
    m_verticalSpeed = 0.0f;
    m_tickInterval = 0.05f;
    m_waveClockStarted = false;
    m_hasPrevCenter = false;
}

static float lerpFloat(float a, float b, float t) {
    return a + (b - a) * t;
}

static float smoothStep(float edge0, float edge1, float x) {
    if (edge1 <= edge0) return x < edge0 ? 0.0f : 1.0f;
    const float t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

static float approach(float current, float target, float rate, float dt) {
    return current + (target - current) * (1.0f - std::exp(-rate * dt));
}

void CapeModule::onDisable() {}

CapeWaveState CapeModule::currentWaveState() const {
    std::lock_guard<std::mutex> animationLock(m_animationMutex);
    return CapeWaveState{ m_waveTime, 0.0f, m_intensity, m_glide };
}

CapeWaveState CapeModule::currentWaveStateInterpolated() const {
    std::lock_guard<std::mutex> animationLock(m_animationMutex);
    float elapsed = 0.0f;
    if (m_waveClockStarted) {
        elapsed = std::chrono::duration<float>(
            std::chrono::steady_clock::now() - m_lastWaveTick).count();
        if (!(elapsed > 0.0f)) elapsed = 0.0f;
    }
    return poseAtLocked(elapsed, m_tickInterval);
}

CapeWaveState CapeModule::poseAtLocked(float elapsed, float tickInterval) const {
    const float phaseTime = m_waveTime + std::clamp(elapsed, 0.0f, 0.25f);
    const float alpha = tickInterval > 0.0f ? std::clamp(elapsed / tickInterval, 0.0f, 1.0f) : 1.0f;
    const float w = lerpFloat(m_prevIntensity, m_intensity, alpha);
    const float g = lerpFloat(m_prevGlide, m_glide, alpha);

    CapeWaveState out;
    out.wavePhase = phaseTime * CapeModule::kWaveBaseRate * m_waveSpeed;
    out.swayAngle = phaseTime * CapeModule::kSwayBaseRate * m_windSway;
    out.intensity = w;
    out.glide = g;
    return out;
}

void CapeModule::advanceCapeAnimation(float dtSeconds, float horizontalSpeed, float verticalSpeed) {
    if (dtSeconds <= 0.0f) return;

    std::lock_guard<std::mutex> animationLock(m_animationMutex);

    m_prevIntensity = m_intensity;
    m_prevGlide = m_glide;
    m_waveTime += dtSeconds;
    if (dtSeconds > 0.001f && dtSeconds < 0.5f) m_tickInterval = dtSeconds;

    horizontalSpeed = std::clamp(horizontalSpeed, 0.0f, 40.0f);
    verticalSpeed = std::clamp(verticalSpeed, -40.0f, 40.0f);

    const float speedBlend = 1.0f - std::exp(-CapeModule::kSpeedFilterRate * dtSeconds);
    m_horizontalSpeed += (horizontalSpeed - m_horizontalSpeed) * speedBlend;
    m_verticalSpeed += (verticalSpeed - m_verticalSpeed) * speedBlend;

    float moveT = std::clamp(m_horizontalSpeed / CapeModule::kWalkSpeedFull, 0.0f, 1.0f);
    const float riseT = smoothStep(0.5f, 3.5f, m_verticalSpeed);
    moveT = std::max(moveT, riseT);

    const bool descending = m_verticalSpeed < -1.5f;
    static float airTime = 0.0f;
    airTime = descending ? airTime + dtSeconds : 0.0f;
    const float glideT = smoothStep(0.45f, 0.80f, airTime);

    const float intensityT = std::clamp(moveT * (1.0f - glideT), 0.0f, 1.0f);

    const float rate = (intensityT > m_intensity) ? CapeModule::kIntensityAttackRate : CapeModule::kIntensityDecayRate;
    m_intensity = approach(m_intensity, intensityT, rate, dtSeconds);
    const float grate = (glideT > m_glide) ? 7.0f : 6.0f;
    m_glide = approach(m_glide, glideT, grate, dtSeconds);
}

void CapeModule::onLocalPlayerTick(void* player) {
    if (!player || !enabled) {
        static int skipCount = 0;
        skipCount++;
        if (skipCount <= 5) {
            fprintf(stderr, "[Cape DEBUG] onLocalPlayerTick SKIP: player=%p enabled=%d\n", player, enabled ? 1 : 0);
        }
        return;
    }

    static int tickCount = 0;
    tickCount++;
    if (tickCount % 100 == 0) {
        fprintf(stderr, "[Cape DEBUG] onLocalPlayerTick called, tick=%d, enabled=%d, player=%p\n", tickCount, enabled ? 1 : 0, player);
    }

    const auto now = std::chrono::steady_clock::now();
    float dt = 0.0f;
    if (m_waveClockStarted) {
        dt = std::chrono::duration<float>(now - m_lastWaveTick).count();
        if (dt > 0.25f) dt = 0.25f;
    }
    {
        std::lock_guard<std::mutex> animationLock(m_animationMutex);
        m_lastWaveTick = now;
        m_waveClockStarted = true;
    }

    // --- Player speed from AABB movement ---
    AABB aabb = getActorAABB(player);

    const float centerX = (aabb.min.x + aabb.max.x) * 0.5f;
    const float centerY = (aabb.min.y + aabb.max.y) * 0.5f;
    const float centerZ = (aabb.min.z + aabb.max.z) * 0.5f;

    float horizontalSpeed = 0.0f;
    float verticalSpeed = 0.0f;
    float displacementSq = 0.0f;
    bool haveDisplacement = false;

    if (dt > 0.0f && m_hasPrevCenter) {
        const float dx = centerX - m_prevCenterX;
        const float dy = centerY - m_prevCenterY;
        const float dz = centerZ - m_prevCenterZ;
        displacementSq = dx * dx + dy * dy + dz * dz;
        haveDisplacement = true;
        if (displacementSq < 25.0f) {  // ignore teleports
            horizontalSpeed = std::sqrt(dx * dx + dz * dz) / dt;
            verticalSpeed = dy / dt;
        }
    }

    m_prevCenterX = centerX;
    m_prevCenterY = centerY;
    m_prevCenterZ = centerZ;
    m_hasPrevCenter = true;

    if (dt > 0.0f) {
        advanceCapeAnimation(dt, horizontalSpeed, verticalSpeed);
    }

    // -----------------------------------------------------------------------
    // Directly modify the original cape texture pixels (mCapeImage)
    // -----------------------------------------------------------------------
    CapeWaveState wave = currentWaveState();
    static int intensityLogged = 0;
    if (intensityLogged < 10) {
        fprintf(stderr, "[Cape DEBUG] wave.intensity=%.6f wave.wavePhase=%.6f\n", wave.intensity, wave.wavePhase);
        intensityLogged++;
    }
    if (wave.intensity < 0.01f) return;  // nothing to do when the cape is still

    void* skinRef = getPlayerSkinRef(player);
    if (!skinRef) {
        static int skinRefLogged = 0;
        if (skinRefLogged < 5) {
            fprintf(stderr, "[Cape DEBUG] skinRef is NULL (player+0xA18)\n");
            skinRefLogged++;
        }
        return;
    }

    void* skinImpl = getSkinImpl(skinRef);
    if (!skinImpl) {
        static int skinImplLogged = 0;
        if (skinImplLogged < 5) {
            fprintf(stderr, "[Cape DEBUG] skinImpl is NULL (skinRef+0x00)\n");
            skinImplLogged++;
        }
        return;
    }

    CapeImageInfo capeImg = getCapeImageInfo(skinImpl);

    static int capeInfoLogged = 0;
    if (!capeImg.pixelPtr || capeImg.width == 0 || capeImg.height == 0) {
        if (capeInfoLogged < 10) {
            fprintf(stderr, "[Cape DEBUG] No cape image data: pixelPtr=%p width=%u height=%u format=%u\n",
                capeImg.pixelPtr, capeImg.width, capeImg.height, capeImg.format);
            capeInfoLogged++;
        }
        return;
    }
    if (capeImg.format != 3) {
        if (capeInfoLogged < 20) {
            fprintf(stderr, "[Cape DEBUG] Cape format=%u (expected 3=RGBA8Unorm), w=%u h=%u\n",
                capeImg.format, capeImg.width, capeImg.height);
            capeInfoLogged++;
        }
        return;
    }
    if (capeInfoLogged < 5) {
        fprintf(stderr, "[Cape DEBUG] Cape image found: w=%u h=%u format=%u pixelPtr=%p pixelSize=%zu\n",
            capeImg.width, capeImg.height, capeImg.format, capeImg.pixelPtr, capeImg.pixelSize);
        capeInfoLogged++;
    }

    const int w = (int)capeImg.width;
    const int h = (int)capeImg.height;
    const size_t rowBytes = (size_t)w * 4;

    // Temporary buffer so we read from the original, not overwritten pixels
    std::vector<uint8_t> srcBuf(rowBytes * h);
    std::memcpy(srcBuf.data(), capeImg.pixelPtr, srcBuf.size());

    uint8_t* dst = (uint8_t*)capeImg.pixelPtr;
    const uint8_t* src = srcBuf.data();

    const float intensity = wave.intensity;
    const float wavePhase = wave.wavePhase;
    const float waveHeight = m_waveHeight;     // blocks
    const float windSway = m_windSway;         // sway strength

    const float kPi = 3.14159265358979323846f;

    // Apply a horizontal shift to each row: the shift is a sine wave that
    // travels down the cape height, giving the classic "flowing fabric" look.
    static int pixelsModified = 0;
    // The whole cape also sways left/right with the wind component.
    for (int row = 0; row < h; ++row) {
        const float t = row / (float)(h - 1);           // 0 at top, 1 at hem
        const float rowPhase = wavePhase + t * kPi * 2.0f;
        const float sway = std::sin(wave.swayAngle + t * 0.5f) * windSway * 2.0f;
        const float waveShift = std::sin(rowPhase) * waveHeight * intensity * 6.0f;
        const float totalShift = waveShift + sway;
        const int rowOffset = (int)std::round(totalShift);

        if (rowOffset == 0) continue;

        pixelsModified++;
        if (pixelsModified <= 3) {
            fprintf(stderr, "[Cape DEBUG] Modifying row %d/%d, offset=%d, intensity=%.3f, wavePhase=%.3f\n",
                row, h, rowOffset, intensity, wavePhase);
        }

        const uint8_t* rowSrc = src + (size_t)row * rowBytes;
        uint8_t* rowDst = dst + (size_t)row * rowBytes;

        // Clamp shift so we never read outside the row
        int clampLo = rowOffset > 0 ? 0 : -rowOffset;
        int clampHi = rowOffset > 0 ? w - rowOffset : w;

        // Copy unchanged edges
        if (rowOffset > 0) {
            std::memcpy(rowDst, rowSrc, rowOffset * 4);
            std::memcpy(rowDst + (w - rowOffset) * 4, rowSrc + (w - rowOffset) * 4, rowOffset * 4);
        } else {
            const int neg = -rowOffset;
            std::memcpy(rowDst, rowSrc + neg * 4, neg * 4);
            std::memcpy(rowDst + (w - neg) * 4, rowSrc + (w - neg) * 4, neg * 4);
        }

        // Shift the middle
        for (int col = clampLo; col < clampHi; ++col) {
            int srcCol = col - rowOffset;
            if (srcCol < 0) srcCol = 0;
            if (srcCol >= w) srcCol = w - 1;

            const uint8_t* sp = rowSrc + (size_t)srcCol * 4;
            uint8_t* dp = rowDst + (size_t)col * 4;
            dp[0] = sp[0];  // R
            dp[1] = sp[1];  // G
            dp[2] = sp[2];  // B
            dp[3] = sp[3];  // A
        }
    }
}

void CapeModule::loadConfig(const nlohmann::json& j) {
    Module::loadConfig(j);
    if (j.contains("m_waveSpeed")) {
        float speed = j["m_waveSpeed"].get<float>();
        m_waveSpeed = std::clamp(speed, 0.1f, 10.0f);
    } else if (j.contains("waveSpeed")) {
        float speed = j["waveSpeed"].get<float>();
        m_waveSpeed = std::clamp(speed, 0.1f, 10.0f);
    }
    if (j.contains("m_waveHeight")) {
        float h = j["m_waveHeight"].get<float>();
        m_waveHeight = std::clamp(h, 0.1f, 2.0f);
    } else if (j.contains("waveHeight")) {
        float h = j["waveHeight"].get<float>();
        m_waveHeight = std::clamp(h, 0.1f, 2.0f);
    }
    if (j.contains("m_windSway")) {
        float s = j["m_windSway"].get<float>();
        m_windSway = std::clamp(s, 0.0f, 5.0f);
    } else if (j.contains("windSway")) {
        float s = j["windSway"].get<float>();
        m_windSway = std::clamp(s, 0.0f, 5.0f);
    }
    if (j.contains("m_capeStyle")) {
        m_capeStyle = j["m_capeStyle"].get<std::string>();
        if (m_capeStyle == "classic") m_capeStyleIndex = 0;
        else if (m_capeStyle == "simulation") m_capeStyleIndex = 1;
        else if (m_capeStyle == "dungeons") m_capeStyleIndex = 2;
        else m_capeStyleIndex = 0;
    } else if (j.contains("capeStyle")) {
        m_capeStyle = j["capeStyle"].get<std::string>();
        if (m_capeStyle == "classic") m_capeStyleIndex = 0;
        else if (m_capeStyle == "simulation") m_capeStyleIndex = 1;
        else if (m_capeStyle == "dungeons") m_capeStyleIndex = 2;
        else m_capeStyleIndex = 0;
    }
    if (j.contains("m_capeColor")) {
        m_capeColor = j["m_capeColor"].get<std::string>();
    } else if (j.contains("capeColor")) {
        m_capeColor = j["capeColor"].get<std::string>();
    }
}

void CapeModule::saveConfig(nlohmann::json& j) {
    Module::saveConfig(j);
    j["m_waveSpeed"] = std::clamp(m_waveSpeed, 0.1f, 10.0f);
    j["waveSpeed"] = j["m_waveSpeed"];
    j["m_waveHeight"] = std::clamp(m_waveHeight, 0.1f, 2.0f);
    j["waveHeight"] = j["m_waveHeight"];
    j["m_windSway"] = std::clamp(m_windSway, 0.0f, 5.0f);
    j["windSway"] = j["m_windSway"];
    j["m_capeStyle"] = m_capeStyle;
    j["capeStyle"] = m_capeStyle;
    j["m_capeColor"] = m_capeColor;
    j["capeColor"] = m_capeColor;
}
