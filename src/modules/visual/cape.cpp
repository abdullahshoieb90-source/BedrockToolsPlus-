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
// mCapeImage is a POINTER to mce::Image (offset 168), not the Image itself.
// ---------------------------------------------------------------------------

static void* getPlayerSkinRef(void* player) {
    std::uintptr_t addr = (std::uintptr_t)player;
    if (addr < 0x1000) return nullptr;
    return *(void**)(addr + Player::mSkin);  // 0xA18
}

static void* getSkinImpl(void* skinRef) {
    if (!skinRef) return nullptr;
    return *(void**)(skinRef);  // SerializedSkinRef::mSkinImpl = 0
}

static CapeModule::CapeImageInfo getCapeImageInfo(void* skinImpl) {
    CapeModule::CapeImageInfo info{};
    if (!skinImpl) return info;

    // mCapeImage is a pointer to mce::Image at SerializedSkinImpl + 168.
    void* capeImageObj = *(void**)(std::uintptr_t(skinImpl) + SerializedSkinImpl::mCapeImage);
    if (!capeImageObj) return info;

    std::uintptr_t base = (std::uintptr_t)capeImageObj;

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
// CapeModule - Physic cape module
// ===========================================================================

CapeModule::CapeModule()
    : Module("Wavey Capes",
             "Makes your original cape wave with physics. Modifies the game's cape texture pixels directly (mCapeImage) so the vanilla cape itself becomes wavy - no overlay, no skin replacement.") {
    showInMenu = true;
    moduleId = "cape.waveycapes";
    hideInHudEditor = true;

    // Initialise cape points along the height (top pinned to spine, hem free).
    m_points.resize(m_pointCount);
    for (int i = 0; i < m_pointCount; ++i) {
        m_points[i].y = i * m_segmentLength;   // down = positive
        m_points[i].x = 0.0f;
        m_points[i].vx = 0.0f;
        m_points[i].vy = 0.0f;
        m_points[i].pinned = (i == 0);         // top point attached to player back
    }
}

CapeModule::~CapeModule() {}

void CapeModule::onInit() {
    // Resolve CapeRenderer signature (kept for future direct mesh hooking).
    std::uintptr_t addr = bedrocktools::memory::resolve(bedrocktools::memory::SignatureId::CapeRenderer);
    if (addr != 0) m_patchTarget = (void*)addr;

    bedrocktools::events::bus().subscribe<bedrocktools::events::LocalPlayerTickEvent>(
        [this](auto& event) {
            this->onLocalPlayerTick(event.player);
        });
}

void CapeModule::onEnable() {
    std::lock_guard<std::mutex> lock(m_physicsMutex);
    for (auto& p : m_points) {
        p.vx = 0.0f;
        p.vy = 0.0f;
        p.fx = 0.0f;
        p.fy = 0.0f;
        p.x = 0.0f;
    }
    m_horizontalSpeed = 0.0f;
    m_verticalSpeed = 0.0f;
    m_windAngle = 0.0f;
    m_hasPrevCenter = false;
}

void CapeModule::onDisable() {}

CapeModule::CapeState CapeModule::computeCapeState() const {
    std::lock_guard<std::mutex> lock(m_physicsMutex);

    CapeState state{};
    // Intensity from average point displacement magnitude.
    float totalDisp = 0.0f;
    for (const auto& p : m_points) {
        totalDisp += std::sqrt(p.x * p.x + p.y * p.y);
    }
    state.intensity = std::clamp(totalDisp / (float)m_pointCount, 0.0f, 1.0f);

    // Glide from vertical speed (descending = more glide).
    state.glide = std::clamp(std::max(0.0f, -m_verticalSpeed) / 3.0f, 0.0f, 1.0f);

    // Sway from wind angle.
    state.swayAngle = m_windAngle;
    return state;
}

CapeModule::CapeState CapeModule::currentCapeState() const {
    return computeCapeState();
}

void CapeModule::advanceCapePhysics(float dtSeconds, float horizontalSpeed, float verticalSpeed) {
    if (dtSeconds <= 0.0f || dtSeconds > 0.25f) return;

    std::lock_guard<std::mutex> lock(m_physicsMutex);

    // Smooth player-derived speeds.
    const float speedBlend = 1.0f - std::exp(-CapeModule::kSpeedFilterRate * dtSeconds);
    m_horizontalSpeed += (horizontalSpeed - m_horizontalSpeed) * speedBlend;
    m_verticalSpeed += (verticalSpeed - m_verticalSpeed) * speedBlend;

    // Determine if player is underwater (glide mode) from sustained descent.
    const bool descending = m_verticalSpeed < -1.5f;
    static float airTime = 0.0f;
    airTime = descending ? airTime + dtSeconds : 0.0f;
    const float glideT = std::clamp(airTime / 0.6f, 0.0f, 1.0f);

    // Style-dependent stiffness.
    float stiffness = CapeModule::kSpringStiffness;
    float damping = CapeModule::kSpringDamping;
    if (m_capeStyle == "simulation") {
        stiffness = 30.0f;
        damping = 6.0f;
    } else if (m_capeStyle == "dungeons") {
        stiffness = 60.0f;
        damping = 12.0f;
    }

    // Resistance: air or water depending on glide.
    const float drag = CapeModule::kAirDrag + (CapeModule::kWaterDrag - CapeModule::kAirDrag) * glideT;

    // Wind accumulates over time.
    m_windAngle += m_windSway * 0.5f * dtSeconds;
    if (m_windAngle > 6.283185307f) m_windAngle -= 6.283185307f;

    // Clear forces.
    for (auto& p : m_points) {
        p.fx = 0.0f;
        p.fy = 0.0f;
    }

    // ---- Gravity on every point ---------------------------------------
    for (auto& p : m_points) {
        p.fy += CapeModule::kMass * CapeModule::kGravity;
    }

    // ---- Air / water resistance (drag opposes velocity) ---------------
    for (auto& p : m_points) {
        p.fx -= p.vx * drag;
        p.fy -= p.vy * drag;
    }

    // ---- Player movement force on the top (spine) point ---------------
    // The player's forward motion pulls the top of the cape backward.
    const float moveT = std::clamp(m_horizontalSpeed / CapeModule::kWalkSpeedFull, 0.0f, 1.0f);
    const float pullForce = moveT * 15.0f * CapeModule::kMass; // N
    m_points[0].fx -= pullForce * m_waveSpeed; // pull backward (negative x)

    // Vertical movement (jumping / dropping) affects the whole chain.
    const float vertForce = m_verticalSpeed * 8.0f * CapeModule::kMass;
    for (auto& p : m_points) {
        p.fy += vertForce;
    }

    // ---- Wind sway (sinusoidal, stronger at the bottom) ---------------
    for (int i = 1; i < m_pointCount; ++i) {
        const float t = (float)i / (float)(m_pointCount - 1); // 0 top, 1 bottom
        const float swayForce = std::sin(m_windAngle + t * 1.5f) * m_windSway * 3.0f * CapeModule::kMass;
        m_points[i].fx += swayForce * t; // stronger at bottom
    }

    // ---- Springs between adjacent points ------------------------------
    for (int i = 0; i < m_pointCount - 1; ++i) {
        CapePoint& a = m_points[i];
        CapePoint& b = m_points[i + 1];

        const float dx = b.x - a.x;
        const float dy = b.y - a.y;
        const float dist = std::sqrt(dx * dx + dy * dy);
        if (dist < 0.001f) continue;

        const float extension = dist - m_segmentLength;
        const float springForce = -stiffness * extension;

        // Spring direction (unit vector from a to b).
        const float nx = dx / dist;
        const float ny = dy / dist;

        // Apply spring force to both points (opposite directions).
        a.fx -= springForce * nx;
        a.fy -= springForce * ny;
        b.fx += springForce * nx;
        b.fy += springForce * ny;

        // Damping: relative velocity along spring axis.
        const float relVx = b.vx - a.vx;
        const float relVy = b.vy - a.vy;
        const float dampForce = -damping * (relVx * nx + relVy * ny);
        a.fx -= dampForce * nx;
        a.fy -= dampForce * ny;
        b.fx += dampForce * nx;
        b.fy += dampForce * ny;
    }

    // ---- Integrate (semi-implicit Euler) ------------------------------
    const float invMass = 1.0f / CapeModule::kMass;
    for (int i = 1; i < m_pointCount; ++i) { // skip pinned top point
        CapePoint& p = m_points[i];
        p.vx += p.fx * invMass * dtSeconds;
        p.vy += p.fy * invMass * dtSeconds;
        p.x += p.vx * dtSeconds;
        p.y += p.vy * dtSeconds;

        // Clamp displacements so the cape never tears off-screen.
        p.x = std::clamp(p.x, -2.0f, 2.0f);
        p.y = std::clamp(p.y, 0.0f, 4.0f);
    }

    // Top point pinned to player spine.
    m_points[0].x = 0.0f;
    m_points[0].y = 0.0f;
    m_points[0].vx = 0.0f;
    m_points[0].vy = 0.0f;
}

void CapeModule::onLocalPlayerTick(void* player) {
    if (!player || !enabled) return;

    const auto now = std::chrono::steady_clock::now();
    float dt = 0.0f;
    static auto lastTick = now;
    if (lastTick != now) {
        dt = std::chrono::duration<float>(now - lastTick).count();
        if (dt > 0.25f) dt = 0.25f;
    }
    lastTick = now;

    // --- Player speed from AABB movement ---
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
        advanceCapePhysics(dt, horizontalSpeed, verticalSpeed);
    }

    // -----------------------------------------------------------------------
    // Directly modify the original cape texture pixels (mCapeImage)
    // -----------------------------------------------------------------------
    CapeState cape = computeCapeState();
    if (cape.intensity < 0.005f) return;  // nothing to do when the cape is still

    void* skinRef = getPlayerSkinRef(player);
    if (!skinRef) return;

    void* skinImpl = getSkinImpl(skinRef);
    if (!skinImpl) return;

    CapeImageInfo capeImg = getCapeImageInfo(skinImpl);
    if (!capeImg.pixelPtr || capeImg.width == 0 || capeImg.height == 0) return;
    if (capeImg.format != 3) return;  // only RGBA8Unorm capes

    const int w = (int)capeImg.width;
    const int h = (int)capeImg.height;
    const size_t rowBytes = (size_t)w * 4;

    // Temporary buffer so we read from the original, not overwritten pixels.
    std::vector<std::uint8_t> srcBuf(rowBytes * h);
    std::memcpy(srcBuf.data(), capeImg.pixelPtr, srcBuf.size());

    std::uint8_t* dst = (std::uint8_t*)capeImg.pixelPtr;
    const std::uint8_t* src = srcBuf.data();

    // Parse cape color tint (#RRGGBB).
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

    // Build per-row horizontal shift from physics points.
    // Row r corresponds to cape point index roughly r / h * (pointCount-1).
    const int pointCount = (int)m_points.size();
    std::vector<int> rowShift(h);
    for (int row = 0; row < h; ++row) {
        const float t = (float)row / (float)(h > 1 ? h - 1 : 1); // 0 top, 1 bottom
        const int idx = (int)std::clamp(t * (float)(pointCount - 1), 0.0f, (float)(pointCount - 1));
        const float nextT = t * (float)(pointCount - 1);
        const int idx2 = (int)std::clamp(std::ceil(nextT), 0.0f, (float)(pointCount - 1));
        const float frac = nextT - (float)idx;

        const float x0 = m_points[idx].x;
        const float x1 = m_points[idx2].x;
        const float xInterp = x0 + (x1 - x0) * frac;

        // Convert block displacement to pixel shift: waveHeight blocks -> ~w/4 pixels shift max.
        const float pixelShift = xInterp * m_waveHeight * (float)w * 0.15f * cape.intensity;
        rowShift[row] = (int)std::round(pixelShift);
    }

    // Apply shift row by row.
    for (int row = 0; row < h; ++row) {
        const int offset = rowShift[row];
        if (offset == 0) continue;

        const std::uint8_t* rowSrc = src + (size_t)row * rowBytes;
        std::uint8_t* rowDst = dst + (size_t)row * rowBytes;

        const int clampLo = offset > 0 ? 0 : -offset;
        const int clampHi = offset > 0 ? w - offset : w;

        // Copy unchanged edges.
        if (offset > 0) {
            std::memcpy(rowDst, rowSrc, (size_t)offset * 4);
            std::memcpy(rowDst + (size_t)(w - offset) * 4, rowSrc + (size_t)(w - offset) * 4, (size_t)offset * 4);
        } else {
            const int neg = -offset;
            std::memcpy(rowDst, rowSrc + (size_t)neg * 4, (size_t)neg * 4);
            std::memcpy(rowDst + (size_t)(w - neg) * 4, rowSrc + (size_t)(w - neg) * 4, (size_t)neg * 4);
        }

        // Shift the middle.
        for (int col = clampLo; col < clampHi; ++col) {
            int srcCol = col - offset;
            if (srcCol < 0) srcCol = 0;
            if (srcCol >= w) srcCol = w - 1;

            const std::uint8_t* sp = rowSrc + (size_t)srcCol * 4;
            std::uint8_t* dp = rowDst + (size_t)col * 4;
            dp[0] = sp[0];  // R
            dp[1] = sp[1];  // G
            dp[2] = sp[2];  // B
            dp[3] = sp[3];  // A
        }
    }

    // Apply cape color tint (multiply pixels by tint color).
    if (tintR != 0xFF || tintG != 0xFF || tintB != 0xFF) {
        for (int row = 0; row < h; ++row) {
            std::uint8_t* dp = dst + (size_t)row * rowBytes;
            for (int col = 0; col < w; ++col) {
                dp[0] = (std::uint8_t)((dp[0] * tintR) / 255);  // R
                dp[1] = (std::uint8_t)((dp[1] * tintG) / 255);  // G
                dp[2] = (std::uint8_t)((dp[2] * tintB) / 255);  // B
                dp += 4;
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Config
// ---------------------------------------------------------------------------

void CapeModule::loadConfig(const nlohmann::json& j) {
    Module::loadConfig(j);
    if (j.contains("m_waveSpeed")) {
        m_waveSpeed = std::clamp(j["m_waveSpeed"].get<float>(), 0.1f, 10.0f);
    } else if (j.contains("waveSpeed")) {
        m_waveSpeed = std::clamp(j["waveSpeed"].get<float>(), 0.1f, 10.0f);
    }
    if (j.contains("m_waveHeight")) {
        m_waveHeight = std::clamp(j["m_waveHeight"].get<float>(), 0.1f, 2.0f);
    } else if (j.contains("waveHeight")) {
        m_waveHeight = std::clamp(j["waveHeight"].get<float>(), 0.1f, 2.0f);
    }
    if (j.contains("m_windSway")) {
        m_windSway = std::clamp(j["m_windSway"].get<float>(), 0.0f, 5.0f);
    } else if (j.contains("windSway")) {
        m_windSway = std::clamp(j["windSway"].get<float>(), 0.0f, 5.0f);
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
