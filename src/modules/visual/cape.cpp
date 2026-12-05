#include <bedrocktools/modules/visual/cape.hpp>

#include "modules/ModuleRegistry.hpp"

#include <bedrocktools/sdk/Offsets.hpp>
#include <bedrocktools/sdk/Types.hpp>
#include <bedrocktools/events/EventBus.hpp>
#include <bedrocktools/memory/Signatures.hpp>
#include <nlohmann/json.hpp>
#include "config/ConfigManager.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace {

using namespace bedrocktools::sdk::offsets;

// Safe access to the player's cape image (mce::Image inside SerializedSkinImpl)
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
    return *(void**)(addr + Player::mSkin);
}

static void* getSkinImpl(void* skinRef) {
    if (!skinRef) return nullptr;
    return *(void**)(skinRef);
}

static CapeImageInfo getCapeImageInfo(void* skinImpl) {
    CapeImageInfo info{};
    if (!skinImpl) return info;
    void* capeImageObj = *(void**)(std::uintptr_t(skinImpl) + SerializedSkinImpl::mCapeImage);
    if (!capeImageObj) return info;
    std::uintptr_t base = (std::uintptr_t)capeImageObj;
    info.format  = *(std::uint32_t*)(base + Image::mImageFormat);
    info.width   = *(std::uint32_t*)(base + SkinImage::mWidth);
    info.height  = *(std::uint32_t*)(base + SkinImage::mHeight);
    info.pixelPtr = *(void**)(base + Image::mBytesOffset);
    info.pixelSize = *(std::size_t*)(base + Image::mBlobSizeOffset);
    return info;
}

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

CapeModule::CapeModule()
    : Module("Wavey Capes",
             "Physic cape module. Modifies the game's original cape texture pixels (mCapeImage) so the vanilla cape itself waves with physics - wind sway, water resistance, styles, and color tint. No overlay, no skin replacement.") {
    showInMenu = true;
    moduleId = "cape.waveycapes";
    hideInHudEditor = true;
}

CapeModule::~CapeModule() {}

void CapeModule::onInit() {
    std::uintptr_t addr = bedrocktools::memory::resolve(bedrocktools::memory::SignatureId::CapeRenderer);
    if (addr != 0) m_patchTarget = (void*)addr;
    auto& eventBus = bedrocktools::events::bus();
    eventBus.subscribe<bedrocktools::events::LocalPlayerTickEvent>(
        [this](const bedrocktools::events::LocalPlayerTickEvent& event) {
            this->onLocalPlayerTick(event.player);
        });
}

void CapeModule::onEnable() {
    m_waveTime = 0.0f;
    m_wavePhase = 0.0f;
    m_swayAngle = 0.0f;
    m_intensity = 0.0f;
    m_glide = 0.0f;
    m_horizontalSpeed = 0.0f;
    m_verticalSpeed = 0.0f;
    m_hasPrevCenter = false;
}

void CapeModule::onDisable() {}

CapeModule::CapeState CapeModule::computeCapeState() const {
    std::lock_guard<std::mutex> lock(m_physicsMutex);
    CapeState state{};
    state.intensity = std::clamp(m_intensity, 0.0f, 1.0f);
    state.glide = std::clamp(m_glide, 0.0f, 1.0f);
    state.swayAngle = m_swayAngle;
    return state;
}

CapeModule::CapeState CapeModule::currentCapeState() const {
    return computeCapeState();
}

void CapeModule::advanceCapePhysics(float dtSeconds, float horizontalSpeed, float verticalSpeed) {
    if (dtSeconds <= 0.0f || dtSeconds > 0.25f) return;

    std::lock_guard<std::mutex> lock(m_physicsMutex);

    const float speedBlend = 1.0f - std::exp(-CapeModule::kSpeedFilterRate * dtSeconds);
    m_horizontalSpeed += (horizontalSpeed - m_horizontalSpeed) * speedBlend;
    m_verticalSpeed += (verticalSpeed - m_verticalSpeed) * speedBlend;

    const bool descending = m_verticalSpeed < -1.5f;
    static float airTime = 0.0f;
    airTime = descending ? airTime + dtSeconds : 0.0f;
    m_glide = std::clamp(airTime / 0.6f, 0.0f, 1.0f);

    const float moveT = std::clamp(m_horizontalSpeed / CapeModule::kWalkSpeedFull, 0.0f, 1.0f);
    const float riseT = std::clamp((m_verticalSpeed - 0.5f) / 3.0f, 0.0f, 1.0f);
    float intensityT = std::max(moveT, riseT) * (1.0f - m_glide);
    intensityT = std::clamp(intensityT, 0.0f, 1.0f);

    const float rate = (intensityT > m_intensity) ? CapeModule::kIntensityAttackRate : CapeModule::kIntensityDecayRate;
    m_intensity += (intensityT - m_intensity) * (1.0f - std::exp(-rate * dtSeconds));

    m_waveTime += dtSeconds * CapeModule::kWaveBaseRate * m_waveSpeed;
    m_swayAngle += m_windSway * 0.5f * dtSeconds;
    if (m_swayAngle > 6.283185307f) m_swayAngle -= 6.283185307f;

    m_wavePhase = m_waveTime;
}

void CapeModule::onLocalPlayerTick(void* player) {
    if (!player || !enabled) return;

    const auto now = std::chrono::steady_clock::now();
    float dt = 0.0f;
    static auto lastTick = now;
    dt = std::chrono::duration<float>(now - lastTick).count();
    if (dt > 0.25f) dt = 0.25f;
    lastTick = now;

    AABB aabb = getActorAABB(player);
    const float centerX = (aabb.min.x + aabb.max.x) * 0.5f;
    const float centerY = (aabb.min.y + aabb.max.y) * 0.5f;
    const float centerZ = (aabb.min.z + aabb.max.z) * 0.5f;

    float horizontalSpeed = 0.0f;
    float verticalSpeed = 0.0f;

    if (dt > 0.0f && m_hasPrevCenter) {
        const float dx = centerX - m_prevCenterX;
        const float dy = centerY - m_prevCenterY;
        const float dz = centerZ - m_prevCenterZ;
        const float displacementSq = dx * dx + dy * dy + dz * dz;
        if (displacementSq < 25.0f) {
            horizontalSpeed = std::sqrt(dx * dx + dz * dz) / dt;
            verticalSpeed = dy / dt;
        }
    }

    m_prevCenterX = centerX;
    m_prevCenterY = centerY;
    m_prevCenterZ = centerZ;
    m_hasPrevCenter = true;

    if (dt > 0.0f) advanceCapePhysics(dt, horizontalSpeed, verticalSpeed);

    CapeState cape = computeCapeState();
    if (cape.intensity < 0.005f) return;

    void* skinRef = getPlayerSkinRef(player);
    if (!skinRef) return;
    void* skinImpl = getSkinImpl(skinRef);
    if (!skinImpl) return;

    CapeImageInfo capeImg = getCapeImageInfo(skinImpl);
    if (!capeImg.pixelPtr || capeImg.width == 0 || capeImg.height == 0) return;
    if (capeImg.format != 3) return;

    const int w = (int)capeImg.width;
    const int h = (int)capeImg.height;
    const size_t rowBytes = (size_t)w * 4;

    static std::uint8_t srcBuf[1024 * 1024];
    if (rowBytes * h > sizeof(srcBuf)) return;
    std::memcpy(srcBuf, capeImg.pixelPtr, rowBytes * h);

    std::uint8_t* dst = (std::uint8_t*)capeImg.pixelPtr;
    const std::uint8_t* src = srcBuf;

    std::uint8_t tintR = 0xFF, tintG = 0xFF, tintB = 0xFF;
    if (m_capeColor.size() == 7 && m_capeColor[0] == '#') {
        auto hexByte = [](char c) -> std::uint8_t {
            if (c >= '0' && c <= '9') return (std::uint8_t)(c - '0');
            if (c >= 'a' && c <= 'f') return (std::uint8_t)(c - 'a' + 10);
            if (c >= 'A' && c <= 'F') return (std::uint8_t)(c - 'A' + 10);
            return 0;
        };
        tintR = (hexByte(m_capeColor[1]) << 4) | hexByte(m_capeColor[2]);
        tintG = (hexByte(m_capeColor[3]) << 4) | hexByte(m_capeColor[4]);
        tintB = (hexByte(m_capeColor[5]) << 4) | hexByte(m_capeColor[6]);
    }

    const float kPi = 3.14159265358979323846f;
    const float wavePhase = cape.intensity > 0 ? m_wavePhase : 0.0f;

    for (int row = 0; row < h; ++row) {
        const float t = (float)row / (float)(h > 1 ? h - 1 : 1);
        const float rowPhase = wavePhase + t * kPi * 2.0f;
        const float sway = std::sin(m_swayAngle + t * 0.5f) * m_windSway * 2.0f;
        const float waveShift = std::sin(rowPhase) * m_waveHeight * cape.intensity * 6.0f;
        const float totalShift = waveShift + sway;
        const int offset = (int)std::round(totalShift);
        if (offset == 0) continue;

        const std::uint8_t* rowSrc = src + (size_t)row * rowBytes;
        std::uint8_t* rowDst = dst + (size_t)row * rowBytes;
        const int clampLo = offset > 0 ? 0 : -offset;
        const int clampHi = offset > 0 ? w - offset : w;

        if (offset > 0) {
            std::memcpy(rowDst, rowSrc, (size_t)offset * 4);
            std::memcpy(rowDst + (size_t)(w - offset) * 4, rowSrc + (size_t)(w - offset) * 4, (size_t)offset * 4);
        } else {
            const int neg = -offset;
            std::memcpy(rowDst, rowSrc + (size_t)neg * 4, (size_t)neg * 4);
            std::memcpy(rowDst + (size_t)(w - neg) * 4, rowSrc + (size_t)(w - neg) * 4, (size_t)neg * 4);
        }
        for (int col = clampLo; col < clampHi; ++col) {
            int srcCol = col - offset;
            if (srcCol < 0) srcCol = 0;
            if (srcCol >= w) srcCol = w - 1;
            const std::uint8_t* sp = rowSrc + (size_t)srcCol * 4;
            std::uint8_t* dp = rowDst + (size_t)col * 4;
            dp[0] = sp[0]; dp[1] = sp[1]; dp[2] = sp[2]; dp[3] = sp[3];
        }
    }

    if (tintR != 0xFF || tintG != 0xFF || tintB != 0xFF) {
        for (int row = 0; row < h; ++row) {
            std::uint8_t* dp = dst + (size_t)row * rowBytes;
            for (int col = 0; col < w; ++col) {
                dp[0] = (std::uint8_t)((dp[0] * tintR) / 255);
                dp[1] = (std::uint8_t)((dp[1] * tintG) / 255);
                dp[2] = (std::uint8_t)((dp[2] * tintB) / 255);
                dp += 4;
            }
        }
    }
}

void CapeModule::loadConfig(const nlohmann::json& j) {
    Module::loadConfig(j);
    if (j.contains("m_waveSpeed")) m_waveSpeed = std::clamp(j["m_waveSpeed"].get<float>(), 0.1f, 10.0f);
    else if (j.contains("waveSpeed")) m_waveSpeed = std::clamp(j["waveSpeed"].get<float>(), 0.1f, 10.0f);
    if (j.contains("m_waveHeight")) m_waveHeight = std::clamp(j["m_waveHeight"].get<float>(), 0.1f, 2.0f);
    else if (j.contains("waveHeight")) m_waveHeight = std::clamp(j["waveHeight"].get<float>(), 0.1f, 2.0f);
    if (j.contains("m_windSway")) m_windSway = std::clamp(j["m_windSway"].get<float>(), 0.0f, 5.0f);
    else if (j.contains("windSway")) m_windSway = std::clamp(j["windSway"].get<float>(), 0.0f, 5.0f);
    if (j.contains("m_capeStyle")) m_capeStyle = j["m_capeStyle"].get<std::string>();
    else if (j.contains("capeStyle")) m_capeStyle = j["capeStyle"].get<std::string>();
    if (m_capeStyle == "classic") m_capeStyleIndex = 0;
    else if (m_capeStyle == "simulation") m_capeStyleIndex = 1;
    else if (m_capeStyle == "dungeons") m_capeStyleIndex = 2;
    else m_capeStyleIndex = 0;
    if (j.contains("m_capeColor")) m_capeColor = j["m_capeColor"].get<std::string>();
    else if (j.contains("capeColor")) m_capeColor = j["capeColor"].get<std::string>();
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
