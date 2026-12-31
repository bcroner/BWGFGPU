// BWGFGraphics adapter demo: one 256x256 frame, drawn as four 128x128 windows, using ray-traced
// reflections and shadows, a textured and shaded floor, GPU tessellation, instancing and blending.
// Writes engine_bwgfgpu_frame.ppm; exits non-zero if the frame is not what it should be.
#include <fstream>
#include "../../include/BWGFGraphics/BWGFGPUAdapter.hpp"
#include "../../tb/sim_harness.hpp"

using namespace bwgf::gpu;
using A = BWGFGPUAdapter;

int main(int argc, char** argv) {
    Verilated::commandArgs(argc, argv);
    bwgf::sim::GpuSim sim(/*read latency*/ 6);
    constexpr uint16_t W = 256, H = 256;
    A gpu(sim.bus<HardwareBus>());
    if (!gpu.initialize(W, H)) return 1;

    std::vector<uint64_t> texture;                                  // 64x64 checker plus three box-filtered mip levels
    for (uint32_t size = 64, src = 0; size >= 8; size /= 2) {
        const uint32_t next = uint32_t(texture.size());
        for (uint32_t y = 0; y < size; ++y) for (uint32_t x = 0; x < size; ++x) {
            uint32_t px = 0xFF000000;
            if (size == 64) { const bool c = ((x >> 3) ^ (y >> 3)) & 1; px |= (c ? 30 + x * 3 : 220 - y * 2) | (c ? 200 - y * 2 : 60 + x * 2) << 8 | (c ? 245 : 140 + ((x + y) >> 1)) << 16; }
            else for (int s = 0; s < 24; s += 8) {
                uint32_t sum = 0; for (uint32_t k = 0; k < 4; ++k) sum += texture[src + (2 * y + k / 2) * size * 2 + 2 * x + k % 2] >> s & 255;
                px |= (sum / 4) << s;
            }
            texture.push_back(px);
        }
        src = next;
    }
    std::ifstream file("shaders/textured_tile.bwgsl");
    std::ostringstream source; source << file.rdbuf();
    if (source.str().empty()) { std::fprintf(stderr, "run from the repository root\n"); return 1; }

    constexpr uint16_t UV = 63 << 8, FAR = 0x5DC0, NEAR = 0x3200;   // depths in the ratio of the floor's widths, so it is a flat rectangle
    const std::vector<A::Vertex> crystal = {{36, 56, 0x1C00, 0, 0, 0xFF2020FF}, {220, 128, 0x2800, 0, 0, 0xFF20FF20}, {36, 212, 0x1C00, 0, 0, 0xFFFF4020}};
    const std::vector<A::Vertex> floor = {{64, 32, FAR, 0, 0, ~0u}, {192, 32, FAR, UV, 0, ~0u}, {248, 240, NEAR, UV, UV, ~0u}, {64, 32, FAR, 0, 0, ~0u}, {248, 240, NEAR, UV, UV, ~0u}, {8, 240, NEAR, 0, UV, ~0u}};
    const std::vector<A::Vertex> glass = {{32, 88, 0x1000, 0, 0, 0x8028DCFF}, {224, 88, 0x1000, 0, 0, 0x8028DCFF}, {128, 192, 0x1000, 0, 0, 0x8028DCFF}};

    gpu.enqueue_igdc_asset(texture, sram::TEXTURE * 8);
    gpu.enqueue_bwgsl_shader(source.str());
    for (const auto& window : gpu.windows()) {
        gpu.enqueue_set_window(window);
        gpu.enqueue_bind_mesh(crystal, 0x1000);
        gpu.enqueue_ddg_tessellate(1);                              // splits the crystal in four and binds the result
        gpu.enqueue_raytrace_pass(2);
        gpu.enqueue_raytrace_pass(0);
        gpu.enqueue_bind_mesh(floor);
        gpu.enqueue_raster_draw(6, 1, A::DRAW_CLEAR_AND_SHADE);
        gpu.enqueue_bind_mesh(crystal, 0x1000);
        gpu.enqueue_ddg_tessellate(1);
        gpu.enqueue_instanced_draw(0, {{0, 0, 0}, {-24, -40, 0x400, 31, 20, 12}});
        gpu.enqueue_bind_mesh(glass, 0x2000);
        gpu.enqueue_raster_draw(3);
    }
    std::vector<uint32_t> fb;
    const RenderTelemetry t = gpu.flush_and_present(fb, 60'000'000);
    bwgf::sim::write_ppm("engine_bwgfgpu_frame.ppm", fb, W, H);

    auto at = [&](int x, int y) { return fb[y * W + x]; };
    const bool sky = at(2, 2) == 0xFF6E381C, floor_ok = at(200, 230) != 0xFF6E381C, crystal_ok = at(60, 76) != 0xFF6E381C && (at(60, 76) & 255) > 100;
    const bool ok = t.completed_fence == gpu.last_fence() && gpu.take_errors() == 0 && sky && floor_ok && crystal_ok;
    std::printf("[BWGFGraphics] %ux%u in %zu windows | rays %u | cycles %u | %s\n", W, H, gpu.windows().size(), t.rays_intersected, t.core_cycles, ok ? "PASS" : "FAIL");
    return ok ? 0 : 2;
}
