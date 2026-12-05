// Standalone test of the Wavey Capes grid geometry algorithm.
// Replicates buildCapeGrid() from src/modules/visual/cape.cpp to verify
// the tessellator vertex output is well-formed (correct counts, finite
// coordinates, sensible ranges). Runs on the host with g++ - no game needed.

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

static constexpr int kCapeGridW = 5;
static constexpr int kCapeGridH = 9;
static constexpr int kCapeQuadW = kCapeGridW - 1;
static constexpr int kCapeQuadH = kCapeGridH - 1;

struct CapeVertex {
    float x, y, z;
    float u, v;
    unsigned char r, g, b, a;
};

// Same algorithm as cape.cpp's buildCapeGrid, extracted for testing.
static int buildCapeGrid(CapeVertex* out, int maxVertices,
                         float wavePhase, float swayAngle,
                         float waveHeightBlocks, float windSway,
                         float intensity, float glide,
                         const float color[4]) {
    if (!out || maxVertices < (kCapeQuadW * kCapeQuadH * 8)) return 0;

    static CapeVertex s_grid[kCapeGridW * kCapeGridH];

    const float kPi = 3.14159265358979323846f;
    const float halfW = 0.45f * 8.0f;     // model pixels
    const float height = 0.9f * 8.0f;     // model pixels
    const float rootZ = -0.15f * 8.0f;    // behind the player

    static const float kColOffset[kCapeGridW] = { -0.9f, -0.45f, 0.0f, 0.45f, 0.9f };

    const float resistance = (glide > 0.0f) ? 0.35f : 1.0f;

    int v = 0;
    for (int row = 0; row < kCapeGridH; ++row) {
        const float t = row / static_cast<float>(kCapeGridH - 1);
        const float y = -t * height;
        const float wavePhaseRow = wavePhase + t * 3.0f * kPi;
        const float waveAmp = waveHeightBlocks * 8.0f * intensity;
        const float swayX = std::sin(swayAngle + t * 0.5f) * windSway * 4.0f * intensity;

        for (int col = 0; col < kCapeGridW; ++col) {
            const float cx = (col / static_cast<float>(kCapeGridW - 1) - 0.5f) * 2.0f * halfW;
            const float wx = cx + kColOffset[col] * 8.0f + swayX;
            const float wxWave = wx + std::sin(wavePhaseRow) * waveAmp * resistance * 0.5f;
            const float wz = rootZ + std::cos(wavePhaseRow * 0.7f) * waveAmp * resistance * 0.3f;

            const unsigned char cr = static_cast<unsigned char>(color[0] * 255.0f);
            const unsigned char cg = static_cast<unsigned char>(color[1] * 255.0f);
            const unsigned char cb = static_cast<unsigned char>(color[2] * 255.0f);
            const unsigned char ca = static_cast<unsigned char>(color[3] * 255.0f);

            s_grid[v++] = CapeVertex{ wxWave, y, wz, 0, 0, cr, cg, cb, ca };
        }
    }

    int written = 0;
    for (int row = 0; row < kCapeQuadH; ++row) {
        for (int col = 0; col < kCapeQuadW; ++col) {
            const int tl = row * kCapeGridW + col;
            const int tr = tl + 1;
            const int bl = (row + 1) * kCapeGridW + col;
            const int br = bl + 1;

            out[written++] = s_grid[tl];
            out[written++] = s_grid[tr];
            out[written++] = s_grid[br];
            out[written++] = s_grid[bl];

            out[written++] = s_grid[bl];
            out[written++] = s_grid[br];
            out[written++] = s_grid[tr];
            out[written++] = s_grid[tl];
        }
    }
    return written;
}

static int failures = 0;

static void check(bool cond, const char* msg) {
    if (!cond) {
        std::printf("FAIL: %s\n", msg);
        ++failures;
    } else {
        std::printf("ok: %s\n", msg);
    }
}

int main() {
    CapeVertex out[kCapeQuadW * kCapeQuadH * 8];
    const float color[4] = { 0.4f, 0.4f, 0.4f, 0.9f };

    // 1. Vertex count should be quads * 8 (both windings)
    const int count = buildCapeGrid(out, static_cast<int>(sizeof(out) / sizeof(out[0])),
                                    0.0f, 0.0f, 0.5f, 1.0f, 1.0f, 0.0f, color);
    check(count == kCapeQuadW * kCapeQuadH * 8, "vertex count == 4*8*8 = 256");

    // 2. All coordinates should be finite
    bool allFinite = true;
    for (int i = 0; i < count; ++i) {
        if (!std::isfinite(out[i].x) || !std::isfinite(out[i].y) || !std::isfinite(out[i].z)) {
            allFinite = false;
            break;
        }
    }
    check(allFinite, "all vertex coordinates finite");

    // 3. Y should be <= 0 (cape hangs down from root)
    bool yNonPositive = true;
    for (int i = 0; i < count; ++i) {
        if (out[i].y > 0.0f) { yNonPositive = false; break; }
    }
    check(yNonPositive, "all Y coordinates <= 0 (cape hangs down)");

    // 4. Top row should be at Y == 0 (attached at root)
    check(std::fabs(out[0].y) < 0.001f, "first vertex at Y == 0 (cape root)");

    // 5. Bottom row (hem) should be at Y == -height
    const float expectedHemY = -0.9f * 8.0f;
    float minY = out[0].y;
    for (int i = 1; i < count; ++i) {
        if (out[i].y < minY) minY = out[i].y;
    }
    check(std::fabs(minY - expectedHemY) < 0.5f,
          "minimum Y reaches the hem (~-7.2 px)");

    // 6. Wave displacement should move vertices in X
    CapeVertex out2[kCapeQuadW * kCapeQuadH * 8];
    const int count2 = buildCapeGrid(out2, static_cast<int>(sizeof(out2) / sizeof(out2[0])),
                                     3.14159f / 2.0f, 0.0f, 1.0f, 1.0f, 1.0f, 0.0f, color);
    bool waveMovesX = false;
    for (int i = 0; i < count && i < count2; ++i) {
        if (std::fabs(out[i].x - out2[i].x) > 0.01f) { waveMovesX = true; break; }
    }
    check(waveMovesX, "wave phase displaces vertices in X");

    // 7. Wind sway should displace vertices in X
    CapeVertex out3[kCapeQuadW * kCapeQuadH * 8];
    const int count3 = buildCapeGrid(out3, static_cast<int>(sizeof(out3) / sizeof(out3[0])),
                                     0.0f, 3.14159f / 2.0f, 0.5f, 2.0f, 1.0f, 0.0f, color);
    bool swaysX = false;
    for (int i = 0; i < count && i < count3; ++i) {
        if (std::fabs(out[i].x - out3[i].x) > 0.01f) { swaysX = true; break; }
    }
    check(swaysX, "wind sway displaces vertices in X");

    // 8. Glide (underwater resistance) should reduce wave amplitude
    CapeVertex out4[kCapeQuadW * kCapeQuadH * 8];
    const int count4 = buildCapeGrid(out4, static_cast<int>(sizeof(out4) / sizeof(out4[0])),
                                     3.14159f / 2.0f, 0.0f, 1.0f, 0.0f, 1.0f, 1.0f, color);
    bool glideReducesAmp = false;
    for (int i = 0; i < count && i < count4; ++i) {
        // With glide, resistance = 0.35, so X displacement should be smaller
        const float dxNormal = std::fabs(out[i].x - out[0].x);
        const float dxGlide = std::fabs(out4[i].x - out4[0].x);
        if (dxGlide < dxNormal * 0.8f) { glideReducesAmp = true; break; }
    }
    check(glideReducesAmp, "glide/resistance reduces wave amplitude");

    // 9. Colors should be set from the color parameter
    bool colorsCorrect = true;
    const unsigned char expectedR = static_cast<unsigned char>(color[0] * 255.0f);
    const unsigned char expectedG = static_cast<unsigned char>(color[1] * 255.0f);
    const unsigned char expectedB = static_cast<unsigned char>(color[2] * 255.0f);
    const unsigned char expectedA = static_cast<unsigned char>(color[3] * 255.0f);
    for (int i = 0; i < count; ++i) {
        if (out[i].r != expectedR || out[i].g != expectedG ||
            out[i].b != expectedB || out[i].a != expectedA) {
            colorsCorrect = false;
            break;
        }
    }
    check(colorsCorrect, "all vertices have the configured color");

    // 10. Z should be negative (cape behind player)
    bool zBehind = true;
    for (int i = 0; i < count; ++i) {
        if (out[i].z > 0.0f) { zBehind = false; break; }
    }
    check(zBehind, "all Z coordinates <= 0 (cape behind player)");

    std::printf("\n%d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
