// Host end-to-end unit tests for ImmersivePortalsModule (immersiveportals_math.hpp,
// immersiveportals_mesher.hpp, and production immersiveportals.cpp).
// Build and run via ./scripts/run_tests.sh.

#include "modules/visual/immersiveportals.cpp"

#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <map>
#include <memory>
#include <string>
#include <tuple>
#include <vector>

namespace {

// ---------------------------------------------------------------------------
// Host stubs for bedrocktools::memory::resolve and hooks
// ---------------------------------------------------------------------------
using Key3 = std::tuple<int, int, int>;

struct FakeBlockObj {
    alignas(8) std::byte blockTypeBuf[256]{};
    alignas(8) std::byte blockBuf[256]{};
    std::string* nameSlot = nullptr;

    void init(const std::string& fullName, std::uint8_t lightEmission = 0) {
        std::memset(blockTypeBuf, 0, sizeof(blockTypeBuf));
        std::memset(blockBuf, 0, sizeof(blockBuf));
        void* nameAddr = blockTypeBuf +
            off::BlockType::mNameInfo +
            off::NameInfo::mFullName +
            off::HashedString::mString;
        nameSlot = new (nameAddr) std::string(fullName);
        void* typePtr = blockTypeBuf;
        std::memcpy(blockBuf + off::Block::mBlockType, &typePtr, sizeof(typePtr));
        std::memcpy(blockBuf + off::Block::mLightEmission, &lightEmission, sizeof(lightEmission));
    }

    ~FakeBlockObj() {
        if (nameSlot) nameSlot->~basic_string();
    }
};

struct FakeBlockSource {
    void* vtable[32]{};
    void** vptr = nullptr;
    int dimId = 0;
    std::map<Key3, const FakeBlockObj*> blocks;
    float defaultBrightness = 0.85f;
};

int fakeBlockSourceGetDimId(void* self) {
    // vptr is stored at offset 0 of FakeBlockSourceObject (wrapper below).
    return *reinterpret_cast<const int*>(
        reinterpret_cast<const std::byte*>(self) + sizeof(void*));
}

struct FakeBlockSourceObject {
    void** vptr = nullptr;
    int dimId = 0;
    std::map<Key3, const FakeBlockObj*>* blocks = nullptr;
    float brightness = 0.85f;
};

void* g_blockSourceVtable[32]{};

FakeBlockObj g_blkAir;
FakeBlockObj g_blkPortal;
FakeBlockObj g_blkObsidian;
FakeBlockObj g_blkNetherrack;
FakeBlockObj g_blkLava;
FakeBlockObj g_blkGlowstone;
FakeBlockObj g_blkGrass;

const void* fakeGetBlock(void* region, const BlockPosI& pos) {
    auto* bs = reinterpret_cast<FakeBlockSourceObject*>(region);
    if (!bs || !bs->blocks) return g_blkAir.blockBuf;
    const auto it = bs->blocks->find({pos.x, pos.y, pos.z});
    if (it != bs->blocks->end() && it->second) return it->second->blockBuf;
    return g_blkAir.blockBuf;
}

int g_brightnessCalls = 0;
int g_getOrCreateDimCalls = 0;

float fakeGetBrightness(void* region, const BlockPosI&) {
    ++g_brightnessCalls;
    auto* bs = reinterpret_cast<FakeBlockSourceObject*>(region);
    return bs ? bs->brightness : 0.8f;
}

// Fake Level with vtable slot[6] (trap!) / slot[7] (read-only lookup).
std::shared_ptr<void> g_fakeNetherDimShared;
void* g_fakeLevelVtable[16]{};

int g_getDimCalls = 0;

std::weak_ptr<void> fakeLevelGetOrCreateDimTrap(void*, int) {
    ++g_getOrCreateDimCalls;
    return {};
}

std::weak_ptr<void> fakeLevelGetDim(void*, int dimId) {
    ++g_getDimCalls;
    if (dimId == ip::kDimensionNether) return g_fakeNetherDimShared;
    return {};
}

// Fake Tessellator & RenderMesh counters.
int g_tessBeginCalls = 0;
int g_tessVertexCalls = 0;
int g_renderMeshCalls = 0;
std::vector<ip::Vec3f> g_emittedVerts;
ip::Vec3f g_lastCamera{0, 0, 0};

void fakeTessBegin(void*, void*, int, int, int) { ++g_tessBeginCalls; }
void fakeTessColor(void*, float, float, float, float) {}
void fakeTessVertex(void*, float x, float y, float z) {
    ++g_tessVertexCalls;
    g_emittedVerts.push_back({x + g_lastCamera.x, y + g_lastCamera.y, z + g_lastCamera.z});
}
void fakeRenderMesh(void*, void*, void*, char*) { ++g_renderMeshCalls; }

// Fake hook targets & invocation counters.
int g_origRenderLevelCalls = 0;
int g_origServerTickCalls = 0;
int g_origDistortionCalls = 0;
int g_origPortalTransitionCalls = 0;
void* g_lastDistortionArgs[4]{nullptr, nullptr, nullptr, nullptr};

void origRenderLevel(void*, void*, void*) { ++g_origRenderLevelCalls; }
void origServerTick(void*) { ++g_origServerTickCalls; }
void* origServerDtor(void* p) { return p; }
void* origLevelDtor(void* p) { return p; }
void origCameraDistortion(void* a0, void* a1, void* a2, void* a3) {
    ++g_origDistortionCalls;
    g_lastDistortionArgs[0] = a0;
    g_lastDistortionArgs[1] = a1;
    g_lastDistortionArgs[2] = a2;
    g_lastDistortionArgs[3] = a3;
}
void origPortalTransition(void*, void*) { ++g_origPortalTransitionCalls; }

struct InstalledHook {
    void* target = nullptr;
    void* detour = nullptr;
};
std::vector<InstalledHook> g_hooks;

// Fake RenderMaterialGroup returning a populated MaterialPtr.
void* g_matGroupVtable[8]{};
struct FakeMatGroup {
    void** vptr = g_matGroupVtable;
};
FakeMatGroup g_fakeMatGroup{};
int g_dummyMatToken = 42;

MaterialPtr fakeGetMaterial(void*, const HashedString*) {
    MaterialPtr m;
    m.data[0] = &g_dummyMatToken;
    m.data[1] = &g_dummyMatToken;
    return m;
}

bool approxEq(float a, float b, float eps = 1e-3f) {
    return std::fabs(a - b) <= eps;
}

} // namespace

namespace bedrocktools::memory {
std::uintptr_t resolve(SignatureId id) {
    switch (id) {
        case SignatureId::TessellatorBegin: return reinterpret_cast<std::uintptr_t>(&fakeTessBegin);
        case SignatureId::TessellatorColor: return reinterpret_cast<std::uintptr_t>(&fakeTessColor);
        case SignatureId::TessellatorVertex: return reinterpret_cast<std::uintptr_t>(&fakeTessVertex);
        case SignatureId::MeshHelpersRenderMeshImmediately2: return reinterpret_cast<std::uintptr_t>(&fakeRenderMesh);
        case SignatureId::BlockSourceGetBlock: return reinterpret_cast<std::uintptr_t>(&fakeGetBlock);
        case SignatureId::BlockSourceGetBrightness: return reinterpret_cast<std::uintptr_t>(&fakeGetBrightness);
        case SignatureId::RenderLevel: return reinterpret_cast<std::uintptr_t>(&origRenderLevel);
        case SignatureId::ServerPlayerNormalTick: return reinterpret_cast<std::uintptr_t>(&origServerTick);
        case SignatureId::ServerPlayerDtor: return reinterpret_cast<std::uintptr_t>(&origServerDtor);
        case SignatureId::LevelDtor: return reinterpret_cast<std::uintptr_t>(&origLevelDtor);
        case SignatureId::CameraPortalDistortionTick: return reinterpret_cast<std::uintptr_t>(&origCameraDistortion);
        case SignatureId::DimensionTransitionTickPortal: return reinterpret_cast<std::uintptr_t>(&origPortalTransition);
        default: return 0;
    }
}
} // namespace bedrocktools::memory

namespace bedrocktools::core::gamehooks {
std::string gameVersion() { return "1.26.60"; }
} // namespace bedrocktools::core::gamehooks

// ---------------------------------------------------------------------------
// Unit Tests
// ---------------------------------------------------------------------------

static void testPortalFrameDetection() {
    std::vector<ip::BlockCoord> blocks;
    // Standard 2x3 X-axis portal at x=[10..11], y=[64..66], z=5.
    for (int x = 10; x <= 11; ++x)
        for (int y = 64; y <= 66; ++y)
            blocks.push_back({x, y, 5});

    // Larger 3x4 Z-axis portal at x=30, y=[70..73], z=[12..14].
    for (int z = 12; z <= 14; ++z)
        for (int y = 70; y <= 73; ++y)
            blocks.push_back({30, y, z});

    // Stray single block should be ignored.
    blocks.push_back({-5, 64, -5});

    const auto frames = ip::detectPortalFrames(blocks, {11.0f, 65.0f, 8.0f}, 4);
    assert(frames.size() == 2);

    // Closest frame is the X-axis 2x3 portal.
    assert(frames[0].axis == ip::PortalAxis::X);
    assert(frames[0].width() == 2 && frames[0].height() == 3);
    assert(frames[0].minU == 10 && frames[0].maxU == 11);
    assert(frames[0].minY == 64 && frames[0].maxY == 66);
    assert(frames[0].planeCoord == 5);
    assert(approxEq(frames[0].center().x, 11.0f));
    assert(approxEq(frames[0].center().y, 65.5f));
    assert(approxEq(frames[0].center().z, 5.5f));

    // Second frame is the Z-axis 3x4 portal.
    assert(frames[1].axis == ip::PortalAxis::Z);
    assert(frames[1].width() == 3 && frames[1].height() == 4);
    assert(frames[1].planeCoord == 30);

    std::cout << "[PASS] testPortalFrameDetection\n";
}

static void testPortalLinkingAndTransform() {
    ip::PortalFrame src{};
    src.axis = ip::PortalAxis::X;
    src.minU = 80;
    src.maxU = 81;
    src.minY = 64;
    src.maxY = 66;
    src.planeCoord = 40;

    // Vanilla Overworld->Nether target is (10, 64, 5) with 16-block search box.
    std::vector<ip::PortalForcerRecord> records{
        {100, 64, 100, 2, 1, 0}, // out of 16-block search radius
        {14, 70, 8, 2, 0, 1},    // valid Z-axis Nether portal within radius!
    };
    const auto link = ip::resolveDestinationLink(src, ip::kDimensionOverworld, records);
    assert(link.destDimension == ip::kDimensionNether);
    assert(link.linkedFromRecord);
    assert(link.destFrame.axis == ip::PortalAxis::Z);
    assert(link.destFrame.planeCoord == 14);
    assert(link.destFrame.minU == 8 && link.destFrame.maxU == 9);
    assert(link.destFrame.minY == 70);

    // Test 90-degree rotated rigid-body transform (AxisX -> AxisZ, det = +1).
    const auto xform = ip::PortalTransform::make(src, link.destFrame, +1);
    // Floor anchor of dst maps exactly to floor anchor of src.
    const ip::Vec3f mappedAnchor = xform.destPointToVirtualSource(link.destFrame.floorAnchor());
    assert(approxEq(mappedAnchor.x, src.floorAnchor().x));
    assert(approxEq(mappedAnchor.y, src.floorAnchor().y));
    assert(approxEq(mappedAnchor.z, src.floorAnchor().z));

    // A block 5 blocks BEHIND dst portal (-dstN = (-1, 0, 0)) maps to
    // 5 blocks BEHIND src portal (-srcN = (0, 0, -1))!
    const ip::Vec3f dstBehind = link.destFrame.floorAnchor() + ip::Vec3f{-5.0f, 1.5f, 0.0f};
    const ip::Vec3f mappedBehind = xform.destPointToVirtualSource(dstBehind);
    assert(approxEq(mappedBehind.x, src.floorAnchor().x));
    assert(approxEq(mappedBehind.y, src.floorAnchor().y + 1.5f));
    assert(approxEq(mappedBehind.z, src.floorAnchor().z - 5.0f));

    // Distance preservation under rotation.
    const ip::Vec3f dstOff = link.destFrame.floorAnchor() + ip::Vec3f{-3.0f, 2.0f, -4.0f};
    const ip::Vec3f srcOff = xform.destPointToVirtualSource(dstOff);
    assert(approxEq(ip::length(dstOff - link.destFrame.floorAnchor()),
                    ip::length(srcOff - src.floorAnchor())));

    // Check opposite side (-1) flips both viewing directions cleanly!
    const auto xformBack = ip::PortalTransform::make(src, link.destFrame, -1);
    const ip::Vec3f dstOtherSide = link.destFrame.floorAnchor() + ip::Vec3f{+5.0f, 0.0f, 0.0f};
    const ip::Vec3f mappedOtherSide = xformBack.destPointToVirtualSource(dstOtherSide);
    assert(approxEq(mappedOtherSide.z, src.floorAnchor().z + 5.0f));

    std::cout << "[PASS] testPortalLinkingAndTransform\n";
}

static void testFrustumClippingAndProjectiveReprojection() {
    ip::PortalFrame frame{};
    frame.axis = ip::PortalAxis::X;
    frame.minU = 0;
    frame.maxU = 1; // X in [0, 2]
    frame.minY = 0;
    frame.maxY = 2; // Y in [0, 3]
    frame.planeCoord = 0; // Z center = 0.5

    const ip::Vec3f cam{1.0f, 1.5f, 4.5f}; // 4 blocks in front of portal on +Z side
    assert(frame.cameraSide(cam) == +1);

    const auto frustum = ip::PortalFrustum::build(frame, cam, +1);
    assert(frustum.valid);

    // 1. Huge wall 4 blocks behind portal covering [-20..20, -20..20] at z = -3.5.
    const std::array<ip::Vec3f, 4> bigWall{{
        {-20.0f, -20.0f, -3.5f},
        { 20.0f, -20.0f, -3.5f},
        { 20.0f,  20.0f, -3.5f},
        {-20.0f,  20.0f, -3.5f},
    }};
    ip::ClippedPolygon clipped = frustum.clipQuad(bigWall);
    assert(clipped.count == 4);

    // Save pre-reprojection clipped 3D vertices to verify exact camera-ray collinearity!
    const ip::ClippedPolygon clipped3D = clipped;
    assert(frustum.reprojectToWindowPlane(clipped));
    assert(clipped.count == 4);

    const float expectedPlaneZ = frame.planeCenter() + ip::kPortalWindowPlaneBias;
    for (std::size_t i = 0; i < clipped.count; ++i) {
        const ip::Vec3f& q = clipped.verts[i];
        const ip::Vec3f& w = clipped3D.verts[i];
        // Lies strictly on the portal window plane.
        assert(approxEq(q.z, expectedPlaneZ, 1e-4f));
        // Lies strictly inside the obsidian portal aperture [0, 2] x [0, 3].
        assert(q.x >= -1e-3f && q.x <= 2.001f);
        assert(q.y >= -1e-3f && q.y <= 3.001f);
        // Collinear with the exact 3D camera sightline (true perspective parallax!).
        const ip::Vec3f r1 = ip::normalized(q - cam);
        const ip::Vec3f r2 = ip::normalized(w - cam);
        assert(ip::dot(r1, r2) > 0.99999f);
    }

    // 2. Quad completely outside the portal opening (far to the right) -> clipped away.
    const std::array<ip::Vec3f, 4> outside{{
        {50.0f, 0.0f, -3.5f},
        {52.0f, 0.0f, -3.5f},
        {52.0f, 2.0f, -3.5f},
        {50.0f, 2.0f, -3.5f},
    }};
    assert(frustum.clipQuad(outside).count == 0);

    // 3. Quad completely in front of portal plane -> clipped away (zero protrusion!).
    const std::array<ip::Vec3f, 4> inFront{{
        {0.0f, 0.0f, 2.0f},
        {2.0f, 0.0f, 2.0f},
        {2.0f, 3.0f, 2.0f},
        {0.0f, 3.0f, 2.0f},
    }};
    assert(frustum.clipQuad(inFront).count == 0);

    std::cout << "[PASS] testFrustumClippingAndProjectiveReprojection\n";
}

static void testBlockClassificationAndVoxelMesher() {
    assert(ip::classifyBlock("minecraft:air").kind == ip::BlockRenderKind::Air);
    assert(ip::classifyBlock("minecraft:portal").kind == ip::BlockRenderKind::Portal);
    assert(ip::classifyBlock("minecraft:lava").kind == ip::BlockRenderKind::Emissive);
    assert(ip::classifyBlock("minecraft:glowstone").kind == ip::BlockRenderKind::Emissive);
    assert(ip::classifyBlock("minecraft:water").kind == ip::BlockRenderKind::Translucent);
    assert(ip::classifyBlock("minecraft:netherrack").kind == ip::BlockRenderKind::Opaque);
    assert(ip::classifyBlock("minecraft:grass_block").kind == ip::BlockRenderKind::Opaque);

    // Build a small Nether room behind destination portal: floor + back wall + lava pool.
    ip::PortalFrame src{};
    src.axis = ip::PortalAxis::X;
    src.minU = 0; src.maxU = 1; src.minY = 64; src.maxY = 66; src.planeCoord = 10;

    ip::PortalFrame dst{};
    dst.axis = ip::PortalAxis::X;
    dst.minU = 0; dst.maxU = 1; dst.minY = 64; dst.maxY = 66; dst.planeCoord = 2;

    ip::MeshSettings cfg{};
    cfg.renderDepth = 8;
    cfg.halfWidth = 5;
    cfg.halfHeight = 4;
    cfg.ambientOcclusion = true;
    cfg.fogBlending = true;

    auto sampler = [&](int x, int y, int z) -> ip::VoxelCell {
        // Destination portal aperture itself at z == 2.
        if (z == 2 && x >= 0 && x <= 1 && y >= 64 && y <= 66) {
            return {ip::BlockRenderKind::Portal, 0x7A2CE0u, 0.5f, 0.9f};
        }
        // Netherrack floor at y == 63, back wall at z == -3, glowstone pillar at (1, 65, -2).
        if (y == 63 && z <= 2 && z >= -4) {
            return {ip::BlockRenderKind::Opaque, 0x6A2A2Au, 1.0f, 0.0f};
        }
        if (z == -3 && y >= 64 && y <= 68) {
            return {ip::BlockRenderKind::Opaque, 0x6A2A2Au, 1.0f, 0.0f};
        }
        if (x == 1 && y == 65 && z == -2) {
            return {ip::BlockRenderKind::Emissive, 0xF2CE74u, 1.0f, 1.0f};
        }
        return {ip::BlockRenderKind::Air, 0, 0.0f, 0.85f};
    };

    const auto meshed = ip::meshDestinationSide(src, dst, ip::kDimensionNether, +1, cfg, sampler);
    assert(meshed.nonAirBlocks > 10);
    assert(!meshed.quads.empty());

    // Every emitted quad must lie behind or on the source portal plane (z <= 10.5 + eps)
    // and never emit back-most faces pointing deeper into -Z!
    for (const auto& q : meshed.quads) {
        assert(q.normal.z >= -0.01f); // No -Z faces (away from camera on +Z side)
        assert(q.center.z <= src.planeCenter() + 0.55f);
    }

    // Backdrop generator produces 16 smooth perspective-parallax gradient bands.
    const auto netherBackdrop = ip::buildDimensionBackdropQuads(src, ip::kDimensionNether, +1, 16.0f);
    assert(netherBackdrop.size() == 16);
    const auto owBackdrop = ip::buildDimensionBackdropQuads(src, ip::kDimensionOverworld, +1, 16.0f);
    assert(owBackdrop.size() == 16);

    // Grass and crimson_nylium must differentiate vibrant +Y top face from side faces.
    const auto grassVis = ip::classifyBlock("minecraft:grass_block", 0);
    assert(grassVis.topRgb != 0 && grassVis.topRgb != grassVis.rgb);
    const auto nyliumVis = ip::classifyBlock("minecraft:crimson_nylium", 0);
    assert(nyliumVis.topRgb != 0 && nyliumVis.topRgb != nyliumVis.rgb);

    // 1-byte PortalForcer record decoding must handle both (Xa, Za, Span) and (Span, Xa, Za).
    {
        ip::PortalForcerRecord r1{};
        ip::decodePortalRecordBytes(1, 0, 2, r1);
        assert(r1.xInc == 1 && r1.zInc == 0 && r1.span == 2 && r1.axis() == ip::PortalAxis::X);

        ip::PortalForcerRecord r2{};
        ip::decodePortalRecordBytes(0, 1, 3, r2);
        assert(r2.xInc == 0 && r2.zInc == 1 && r2.span == 3 && r2.axis() == ip::PortalAxis::Z);

        ip::PortalForcerRecord r3{};
        ip::decodePortalRecordBytes(4, 0, -1, r3);
        assert(r3.span == 4 && r3.xInc == 0 && r3.zInc == -1 && r3.axis() == ip::PortalAxis::Z);
    }

    // CapturedPortalVolume pack/unpack round-trip preserves grass topRgb, light & kind,
    // AND pure-C++ auto-lighting (`light = -1.0f`) distinguishes outdoor sky,
    // roof-covered cave shade, and emissive glow without calling BlockSource::getBrightness.
    {
        ip::PortalFrame owFrame{ip::PortalAxis::X, 43, 44, -60, -58, 1};
        auto captured = ip::CapturedPortalVolume::capture(
            ip::kDimensionOverworld, owFrame, 8, 4, 6,
            [](int wx, int wy, int wz) -> ip::VoxelCell {
                if (wy == -61) {
                    const auto v = ip::classifyBlock("minecraft:grass_block", 0);
                    return {v.kind, v.rgb, v.alpha, 0.0f, v.topRgb};
                }
                // Roof over x=40, z=2 at y=-57 -> shades (40, -60, 2)
                if (wx == 40 && wz == 2 && wy == -57) {
                    const auto v = ip::classifyBlock("minecraft:stone", 0);
                    return {v.kind, v.rgb, v.alpha, 0.0f, 0};
                }
                // Glowing lava block at (40, -60, 5) -> illuminates neighbor (40, -60, 4)
                if (wx == 40 && wz == 5 && wy == -60) {
                    const auto v = ip::classifyBlock("minecraft:lava", 15);
                    return {v.kind, v.rgb, v.alpha, 1.0f, 0};
                }
                return {ip::BlockRenderKind::Air, 0, 0.0f, -1.0f, 0};
            });
        assert(captured.valid());
        const auto sampled = captured.sampleWorld(44, -61, 3, 0.9f);
        assert(sampled.kind == ip::BlockRenderKind::Opaque);
        assert(sampled.topRgb == grassVis.topRgb);
        assert(sampled.rgb == grassVis.rgb);

        const auto skyAir = captured.sampleWorld(44, -60, 3, 0.5f);
        const auto roofAir = captured.sampleWorld(40, -60, 2, 0.5f);
        const auto lavaAdjAir = captured.sampleWorld(40, -60, 4, 0.5f);
        assert(skyAir.light > 0.85f);
        assert(roofAir.light < skyAir.light - 0.25f);
        assert(lavaAdjAir.light >= 0.80f);
    }

    std::cout << "[PASS] testBlockClassificationAndVoxelMesher\n";
}

static void testEndToEndProductionModule() {
    g_blkAir.init("minecraft:air", 0);
    g_blkPortal.init("minecraft:portal", 11);
    g_blkObsidian.init("minecraft:obsidian", 0);
    g_blkNetherrack.init("minecraft:netherrack", 0);
    g_blkLava.init("minecraft:lava", 15);
    g_blkGlowstone.init("minecraft:glowstone", 15);
    g_blkGrass.init("minecraft:grass_block", 0);

    g_blockSourceVtable[off::VTable::BlockSource_getDimensionId] =
        reinterpret_cast<void*>(&fakeBlockSourceGetDimId);
    g_fakeLevelVtable[off::VTable::Level_getOrCreateDimension] =
        reinterpret_cast<void*>(&fakeLevelGetOrCreateDimTrap);
    g_fakeLevelVtable[off::VTable::Level_getDimension] =
        reinterpret_cast<void*>(&fakeLevelGetDim);
    g_matGroupVtable[off::VTable::RenderMaterialGroup_getMaterial] =
        reinterpret_cast<void*>(&fakeGetMaterial);

    // Populate Overworld with a 2x3 lit portal at x=[16..17], y=[64..66], z=8
    // plus real Overworld grass floor so deferred volume capture captures real blocks.
    std::map<Key3, const FakeBlockObj*> owBlocks;
    for (int x = 16; x <= 17; ++x)
        for (int y = 64; y <= 66; ++y)
            owBlocks[{x, y, 8}] = &g_blkPortal;
    for (int x = 10; x <= 24; ++x)
        for (int z = 2; z <= 14; ++z)
            owBlocks[{x, 63, z}] = &g_blkGrass;

    // Populate Nether with a linked portal at x=[2..3], y=[64..66], z=1 + netherrack floor + lava + wall.
    std::map<Key3, const FakeBlockObj*> netherBlocks;
    for (int x = 2; x <= 3; ++x)
        for (int y = 64; y <= 66; ++y)
            netherBlocks[{x, y, 1}] = &g_blkPortal;
    for (int x = -4; x <= 8; ++x)
        for (int z = -8; z <= 4; ++z)
            netherBlocks[{x, 63, z}] = (x == 2 && z == -2) ? &g_blkLava : &g_blkNetherrack;
    for (int x = -2; x <= 6; ++x)
        for (int y = 64; y <= 68; ++y)
            netherBlocks[{x, y, -4}] = (x == 3 && y == 66) ? &g_blkGlowstone : &g_blkNetherrack;

    FakeBlockSourceObject owRegion{g_blockSourceVtable, ip::kDimensionOverworld, &owBlocks, 0.95f};
    FakeBlockSourceObject netherRegion{g_blockSourceVtable, ip::kDimensionNether, &netherBlocks, 0.70f};

    alignas(8) std::byte fakeLevelBuf[0x500]{};
    void** lvlVptr = g_fakeLevelVtable;
    std::memcpy(fakeLevelBuf, &lvlVptr, sizeof(lvlVptr));
    void* levelPtr = fakeLevelBuf;

    // Fake Overworld & Nether Dimension objects (mLevel = 0xA0, mBlockSource = 0xD0).
    alignas(8) std::byte owDimBuf[256]{};
    void* owRegionPtr = &owRegion;
    std::memcpy(owDimBuf + off::Dimension::mLevel, &levelPtr, sizeof(levelPtr));
    std::memcpy(owDimBuf + off::Dimension::mBlockSource, &owRegionPtr, sizeof(owRegionPtr));

    auto netherDimStorage = std::make_shared<std::array<std::byte, 256>>();
    void* netherRegionPtr = &netherRegion;
    std::memcpy(netherDimStorage->data() + off::Dimension::mLevel,
                &levelPtr, sizeof(levelPtr));
    std::memcpy(netherDimStorage->data() + off::Dimension::mBlockSource,
                &netherRegionPtr, sizeof(netherRegionPtr));
    g_fakeNetherDimShared = netherDimStorage;

    // Fake PortalForcer with one Nether record pointing to (2, 64, 1), matching
    // Bedrock 1.26.60.X packed 1-byte Xa/Za/Span fields at +0x1C/+0x1D/+0x1E.
    alignas(8) std::byte recNode[64]{};
    int tpX = 2, tpY = 64, tpZ = 1;
    std::int8_t b0 = 1, b1 = 0, b2 = 2; // xInc=1, zInc=0, span=2
    std::memcpy(recNode + off::PortalForcer::RecordTpX, &tpX, sizeof(tpX));
    std::memcpy(recNode + off::PortalForcer::RecordTpY, &tpY, sizeof(tpY));
    std::memcpy(recNode + off::PortalForcer::RecordTpZ, &tpZ, sizeof(tpZ));
    std::memcpy(recNode + off::PortalForcer::RecordByte0, &b0, sizeof(b0));
    std::memcpy(recNode + off::PortalForcer::RecordByte1, &b1, sizeof(b1));
    std::memcpy(recNode + off::PortalForcer::RecordByte2, &b2, sizeof(b2));

    alignas(8) std::byte dimNode[64]{};
    int netherDimId = ip::kDimensionNether;
    void* recHead = recNode;
    std::size_t recCount = 1;
    std::memcpy(dimNode + off::PortalForcer::DimNodeDimId, &netherDimId, sizeof(netherDimId));
    std::memcpy(dimNode + off::PortalForcer::DimNodeRecordHead, &recHead, sizeof(recHead));
    std::memcpy(dimNode + off::PortalForcer::DimNodeRecordCount, &recCount, sizeof(recCount));

    alignas(8) std::byte portalForcerBuf[0xB00]{};
    void* dimHead = dimNode;
    std::size_t dimCount = 1;
    std::memcpy(portalForcerBuf + off::PortalForcer::mLevel, &levelPtr, sizeof(levelPtr));
    std::memcpy(portalForcerBuf + off::PortalForcer::mDimListHead, &dimHead, sizeof(dimHead));
    std::memcpy(portalForcerBuf + off::PortalForcer::mDimCount, &dimCount, sizeof(dimCount));

    void* pfPtr = portalForcerBuf;
    std::memcpy(fakeLevelBuf + off::Level::mPortalForcer, &pfPtr, sizeof(pfPtr));

    // Fake ServerPlayer standing 4 blocks in front of the Overworld portal.
    alignas(8) std::byte stateVecBuf[64]{};
    bedrocktools::sdk::Vec3 playerPos{17.0f, 64.0f, 12.0f};
    std::memcpy(stateVecBuf + off::StateVectorComponent::mPosition, &playerPos, sizeof(playerPos));

    alignas(8) std::byte serverPlayerBuf[0x400]{};
    void* svPtr = stateVecBuf;
    void* owDimPtr = owDimBuf;
    std::memcpy(serverPlayerBuf + off::Actor::mLevel, &levelPtr, sizeof(levelPtr));
    std::memcpy(serverPlayerBuf + off::Actor::mDimension, &owDimPtr, sizeof(owDimPtr));
    std::memcpy(serverPlayerBuf + off::Actor::mStateVectorComponent, &svPtr, sizeof(svPtr));

    // Initialize module while disabled.
    g_brightnessCalls = 0;
    g_getOrCreateDimCalls = 0;
    g_getDimCalls = 0;
    ImmersivePortalsModule mod;
    mod.onInit();
    // Regression test: BOTH core hooks AND RenderLevel MUST be installed during
    // onInit() while disabled so toggling the module ON inside a world NEVER
    // hot-patches ARM64 machine code while the render thread is executing!
    assert(!mod.enabled);
    assert(s_coreHooksInstalled);
    assert(s_renderHookInstalled);

    // Bind host original trampolines since fakepl's Hook.hpp leaves them null.
    s_renderLevelOriginal = &origRenderLevel;
    s_serverPlayerNormalTickOriginal = &origServerTick;
    s_serverPlayerDtorOriginal = &origServerDtor;
    s_levelDtorOriginal = &origLevelDtor;
    s_cameraDistortionOriginal = &origCameraDistortion;
    s_portalTransitionOriginal = &origPortalTransition;
    s_renderMaterialGroup = reinterpret_cast<std::uintptr_t>(&g_fakeMatGroup);

    // Regression test: while disabled OR before a world is active,
    // CameraPortalDistortionTick MUST forward all 4 argument registers cleanly!
    {
        int tok0 = 1, tok1 = 2, tok2 = 3, tok3 = 4;
        g_origDistortionCalls = 0;
        cameraPortalDistortionTickHook(&tok0, &tok1, &tok2, &tok3);
        assert(g_origDistortionCalls == 1);
        assert(g_lastDistortionArgs[0] == &tok0);
        assert(g_lastDistortionArgs[1] == &tok1);
        assert(g_lastDistortionArgs[2] == &tok2);
        assert(g_lastDistortionArgs[3] == &tok3);

        // Even if enabled before world entry (s_localWorldActive == false),
        // one-time ECS init still runs cleanly without getting skipped.
        mod.setMasterEnabled(true);
        assert(mod.enabled);
        g_origDistortionCalls = 0;
        cameraPortalDistortionTickHook(&tok0, &tok1, &tok2, &tok3);
        assert(g_origDistortionCalls == 1);
    }

    // 1. Overworld Tick 1: scans portal, NEVER invokes Level::getDimension
    //    (SL[7]), Level::getOrCreateDimension (SL[6]), PortalForcer, or
    //    BlockSource::getBrightness (even if Actor::mLevel is null!).
    {
        void* nullLevel = nullptr;
        std::memcpy(serverPlayerBuf + off::Actor::mLevel, &nullLevel, sizeof(nullLevel));
    }
    serverPlayerNormalTickHook(serverPlayerBuf);
    assert(g_getDimCalls == 0);
    assert(g_getOrCreateDimCalls == 0);
    assert(g_brightnessCalls == 0);
    assert(s_localWorldActive.load());
    assert(!s_playerInsidePortal.load());
    {
        std::lock_guard<std::mutex> lock(s_snapshotMutex);
        assert(s_snapshot != nullptr);
        assert(s_snapshot->portals.size() == 1);
        assert(!s_snapshot->portals[0].hasRealDestinationBlocks); // Not visited Nether yet -> smooth 16-band vista
    }

    // Overworld Tick 2: deferred capture runs on its own tick and caches the
    // real 3D Overworld terrain around the portal!
    serverPlayerNormalTickHook(serverPlayerBuf);
    assert(g_getDimCalls == 0);
    assert(g_getOrCreateDimCalls == 0);
    {
        std::lock_guard<std::mutex> lock(s_cacheMutex);
        assert(s_capturedVolumes.size() == 1);
        assert(s_capturedVolumes[0].volume.dimension == ip::kDimensionOverworld);
        assert(s_capturedVolumes[0].volume.valid());
    }

    // 2. Render frame through RenderLevel hook -> verify vertices emitted on
    //    exact portal window plane inside [16, 18] x [64, 67]!
    alignas(8) std::byte fakeColorHolder[64]{};
    alignas(8) std::byte fakeTessellator[64]{};
    alignas(8) std::byte fakeScreenCtx[256]{};
    void* colorPtr = fakeColorHolder;
    void* tessPtr = fakeTessellator;
    std::memcpy(fakeScreenCtx + off::ScreenContext::mColorHolder, &colorPtr, sizeof(colorPtr));
    std::memcpy(fakeScreenCtx + off::ScreenContext::mTessellator, &tessPtr, sizeof(tessPtr));

    alignas(8) std::byte fakeLevelRendererPlayer[0x1200]{};
    bedrocktools::sdk::Vec3 camPos{17.0f, 65.6f, 12.0f};
    g_lastCamera = {camPos.x, camPos.y, camPos.z};
    std::memcpy(fakeLevelRendererPlayer + off::LevelRendererPlayer::mCamPos, &camPos, sizeof(camPos));

    alignas(8) std::byte fakeLevelRenderer[0x500]{};
    void* lrpPtr = fakeLevelRendererPlayer;
    std::memcpy(fakeLevelRenderer + off::LevelRenderer::mLevelRendererPlayer, &lrpPtr, sizeof(lrpPtr));

    g_tessBeginCalls = 0;
    g_tessVertexCalls = 0;
    g_renderMeshCalls = 0;
    g_emittedVerts.clear();

    renderLevelHook(fakeLevelRenderer, fakeScreenCtx, nullptr);
    assert(g_tessBeginCalls >= 1);
    assert(g_renderMeshCalls >= 1);
    assert(g_tessVertexCalls >= 40);
    assert(g_tessVertexCalls % 4 == 0);

    const float expectedPlaneZ = 8.5f + ip::kPortalWindowPlaneBias;
    for (const auto& v : g_emittedVerts) {
        assert(approxEq(v.z, expectedPlaneZ, 1e-3f));
        assert(v.x >= 15.99f && v.x <= 18.01f);
        assert(v.y >= 63.99f && v.y <= 67.01f);
    }

    // 3. Purple wobble suppression hook: blocked when enabled in-world, forwards all args when toggled off.
    {
        int tok0 = 10, tok1 = 20, tok2 = 30, tok3 = 40;
        g_origDistortionCalls = 0;
        cameraPortalDistortionTickHook(&tok0, &tok1, &tok2, &tok3);
        assert(g_origDistortionCalls == 0);
        mod.disablePortalWobble = false;
        cameraPortalDistortionTickHook(&tok0, &tok1, &tok2, &tok3);
        assert(g_origDistortionCalls == 1);
        assert(g_lastDistortionArgs[0] == &tok0);
        assert(g_lastDistortionArgs[1] == &tok1);
        assert(g_lastDistortionArgs[2] == &tok2);
        assert(g_lastDistortionArgs[3] == &tok3);
        mod.disablePortalWobble = true;
    }

    // 4. Instant portal crossing hook: moves player into portal block and verifies
    //    boost caps safely at 78 ticks so vanilla executes tick 80 cleanly once!
    bedrocktools::sdk::Vec3 inPortalPos{16.5f, 64.5f, 8.5f};
    std::memcpy(stateVecBuf + off::StateVectorComponent::mPosition, &inPortalPos, sizeof(inPortalPos));
    serverPlayerNormalTickHook(serverPlayerBuf);
    assert(s_playerInsidePortal.load());

    g_origPortalTransitionCalls = 0;
    for (int tick = 0; tick < 6; ++tick) {
        dimensionTransitionTickPortalHook(nullptr, nullptr);
    }
    // 4 boosted ticks reach 78, ticks 5 & 6 run 1 vanilla call each -> total 80 calls!
    assert(g_origPortalTransitionCalls == 80);

    // After arriving in the Nether (detected cleanly on ServerPlayerNormalTick):
    // - 3-second cooldown suppresses boost so arriving inside destination portal
    //   never bounces the player straight back;
    // - bidirectional link is learned automatically AND real captured Overworld
    //   blocks render immediately in the Nether portal!
    void* netherDimPtr = netherDimStorage->data();
    bedrocktools::sdk::Vec3 inNetherPortalPos{2.5f, 64.5f, 1.5f};
    std::memcpy(serverPlayerBuf + off::Actor::mDimension, &netherDimPtr, sizeof(netherDimPtr));
    std::memcpy(stateVecBuf + off::StateVectorComponent::mPosition,
                &inNetherPortalPos, sizeof(inNetherPortalPos));
    serverPlayerNormalTickHook(serverPlayerBuf);
    assert(s_playerInsidePortal.load());
    {
        std::lock_guard<std::mutex> lock(s_snapshotMutex);
        assert(s_snapshot != nullptr);
        assert(s_snapshot->portals.size() == 1);
        assert(s_snapshot->portals[0].hasRealDestinationBlocks);
        assert(!s_snapshot->portals[0].frontQuads.empty());
    }
    g_origPortalTransitionCalls = 0;
    dimensionTransitionTickPortalHook(nullptr, nullptr);
    assert(g_origPortalTransitionCalls == 1); // Vanilla only during cooldown!

    // Next Nether tick captures real 3D Nether surroundings!
    serverPlayerNormalTickHook(serverPlayerBuf);
    {
        std::lock_guard<std::mutex> lock(s_cacheMutex);
        assert(s_capturedVolumes.size() == 2);
    }

    // Return to Overworld -> immediately sees real 3D captured Nether blocks!
    // And verify disable/re-enable preserves captured terrain + learned links!
    std::memcpy(serverPlayerBuf + off::Actor::mDimension, &owDimPtr, sizeof(owDimPtr));
    std::memcpy(stateVecBuf + off::StateVectorComponent::mPosition, &playerPos, sizeof(playerPos));
    serverPlayerNormalTickHook(serverPlayerBuf);
    {
        std::lock_guard<std::mutex> lock(s_snapshotMutex);
        assert(s_snapshot != nullptr);
        assert(s_snapshot->portals.size() == 1);
        assert(s_snapshot->portals[0].hasRealDestinationBlocks);
        assert(!s_snapshot->portals[0].frontQuads.empty());
        assert(!s_snapshot->portals[0].backQuads.empty());
    }

    // Render again with real 3D destination quads -> verify all vertices still
    // project strictly onto the portal window plane!
    g_emittedVerts.clear();
    renderLevelHook(fakeLevelRenderer, fakeScreenCtx, nullptr);
    assert(!g_emittedVerts.empty());
    for (const auto& v : g_emittedVerts) {
        assert(approxEq(v.z, expectedPlaneZ, 1e-3f));
        assert(v.x >= 15.99f && v.x <= 18.01f);
        assert(v.y >= 63.99f && v.y <= 67.01f);
    }

    // Disable & re-enable in-world: captured terrain & learned links survive!
    mod.setMasterEnabled(false);
    {
        std::lock_guard<std::mutex> lock(s_snapshotMutex);
        assert(s_snapshot == nullptr);
    }
    mod.setMasterEnabled(true);
    serverPlayerNormalTickHook(serverPlayerBuf);
    {
        std::lock_guard<std::mutex> lock(s_snapshotMutex);
        assert(s_snapshot != nullptr);
        assert(s_snapshot->portals.size() == 1);
        assert(s_snapshot->portals[0].hasRealDestinationBlocks);
    }

    // 4b. Regression test for odd-coordinate Overworld flat-world portal (Y=-60)
    //     + cross-dimension unloaded-chunk terrain fallback!
    //     Matches the exact user scenario: flat Overworld grass at Y=-61, portal
    //     at odd Z=1 (x=43..44, y=-60..-58), player at (44, -60, 2) -> crosses to
    //     Nether at (0, 34, -10) while Overworld chunks unload completely!
    {
        clearWorldState();
        std::map<Key3, const FakeBlockObj*> flatOwBlocks;
        for (int x = 34; x <= 54; ++x)
            for (int z = -8; z <= 12; ++z)
                flatOwBlocks[{x, -61, z}] = &g_blkGrass;
        for (int x = 43; x <= 44; ++x)
            for (int y = -60; y <= -58; ++y)
                flatOwBlocks[{x, y, 1}] = &g_blkPortal; // Odd Z plane!

        std::map<Key3, const FakeBlockObj*> netherPortalBlocks;
        for (int x = 0; x <= 1; ++x)
            for (int y = 34; y <= 36; ++y)
                netherPortalBlocks[{x, y, -10}] = &g_blkPortal;
        for (int x = -6; x <= 6; ++x)
            for (int z = -16; z <= -4; ++z)
                netherPortalBlocks[{x, 33, z}] = &g_blkNetherrack;

        FakeBlockSourceObject flatOwRegion{
            g_blockSourceVtable, ip::kDimensionOverworld, &flatOwBlocks, 1.0f};
        FakeBlockSourceObject netherRegion2{
            g_blockSourceVtable, ip::kDimensionNether, &netherPortalBlocks, 0.72f};

        alignas(8) std::byte flatOwDimBuf[256]{};
        void* flatOwRegPtr = &flatOwRegion;
        std::memcpy(flatOwDimBuf + off::Dimension::mLevel, &levelPtr, sizeof(levelPtr));
        std::memcpy(flatOwDimBuf + off::Dimension::mBlockSource, &flatOwRegPtr, sizeof(flatOwRegPtr));

        auto netherDim2 = std::make_shared<std::array<std::byte, 256>>();
        void* netherReg2Ptr = &netherRegion2;
        std::memcpy(netherDim2->data() + off::Dimension::mLevel, &levelPtr, sizeof(levelPtr));
        std::memcpy(netherDim2->data() + off::Dimension::mBlockSource, &netherReg2Ptr, sizeof(netherReg2Ptr));
        g_fakeNetherDimShared = netherDim2;

        // Tick 1 in Overworld at (44, -60, 2): checkerboard scan MUST find the
        // odd-Z portal; Tick 2 executes deferred capture of real grass blocks!
        void* flatOwDimPtr = flatOwDimBuf;
        bedrocktools::sdk::Vec3 flatPos{44.0f, -60.0f, 2.0f};
        std::memcpy(serverPlayerBuf + off::Actor::mDimension, &flatOwDimPtr, sizeof(flatOwDimPtr));
        std::memcpy(stateVecBuf + off::StateVectorComponent::mPosition, &flatPos, sizeof(flatPos));
        serverPlayerNormalTickHook(serverPlayerBuf);
        {
            std::lock_guard<std::mutex> lock(s_snapshotMutex);
            assert(s_snapshot != nullptr);
            assert(s_snapshot->portals.size() == 1);
            assert(s_snapshot->portals[0].srcFrame.planeCoord == 1);
            assert(s_snapshot->portals[0].srcFrame.minY == -60);
        }
        serverPlayerNormalTickHook(serverPlayerBuf); // Deferred capture tick

        // Now simulate player crossing to Nether AND Bedrock unloading ALL
        // Overworld chunks (flatOwBlocks cleared completely!).
        flatOwBlocks.clear();
        void* netherDim2Ptr = netherDim2->data();
        bedrocktools::sdk::Vec3 netherArrivalPos{0.5f, 34.0f, -8.5f};
        std::memcpy(serverPlayerBuf + off::Actor::mDimension, &netherDim2Ptr, sizeof(netherDim2Ptr));
        std::memcpy(stateVecBuf + off::StateVectorComponent::mPosition, &netherArrivalPos, sizeof(netherArrivalPos));
        serverPlayerNormalTickHook(serverPlayerBuf);
        {
            std::lock_guard<std::mutex> lock(s_snapshotMutex);
            assert(s_snapshot != nullptr);
            assert(s_snapshot->portals.size() == 1);
            assert(s_snapshot->portals[0].dstFrame.minY == -60);
            assert(s_snapshot->portals[0].hasRealDestinationBlocks);
            assert(!s_snapshot->portals[0].frontQuads.empty());
            assert(!s_snapshot->portals[0].backQuads.empty());
        }
    }

    // 5. Config save/load round-trip & clamping.
    mod.renderDepth = 999;
    mod.portalShimmer = 5.0f;
    nlohmann::json saved;
    mod.saveConfig(saved);
    ImmersivePortalsModule mod2;
    mod2.loadConfig(saved);
    assert(mod2.renderDepth == 28);
    assert(approxEq(mod2.portalShimmer, 0.4f));
    assert(mod2.instantCrossing == true);
    assert(mod2.disablePortalWobble == true);

    // 6. Lifecycle teardown clears snapshot and disables local-world flag.
    serverPlayerDtorHook(serverPlayerBuf);
    assert(!s_localWorldActive.load());
    {
        std::lock_guard<std::mutex> lock(s_snapshotMutex);
        assert(s_snapshot == nullptr);
    }
    assert(g_getDimCalls == 0);
    assert(g_getOrCreateDimCalls == 0);
    assert(g_brightnessCalls == 0);

    g_fakeNetherDimShared.reset();
    std::cout << "[PASS] testEndToEndProductionModule\n";
}

int main() {
    testPortalFrameDetection();
    testPortalLinkingAndTransform();
    testFrustumClippingAndProjectiveReprojection();
    testBlockClassificationAndVoxelMesher();
    testEndToEndProductionModule();
    std::cout << "ALL IMMERSIVE PORTALS TESTS PASSED!\n";
    return 0;
}
