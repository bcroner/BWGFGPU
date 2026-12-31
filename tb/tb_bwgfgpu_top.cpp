// Top-level smoke test through raw ring packets: asset DMA, half-edge curvature, shader readback,
// BVH ray tracing. Writes bwgfgpu_out.ppm and exits non-zero if any result is wrong.
#include <cmath>
#include "../rtl/bwgf_isa.hpp"
#include "../tools/bwgsl_asm.hpp"
#include "sim_harness.hpp"

using namespace bwgf::hw;
using bwgf::gpu::BWGFGPUAdapter;
namespace sram = bwgf::gpu::sram;

int main(int argc, char** argv) {
    Verilated::commandArgs(argc, argv);
    bwgf::sim::GpuSim sim;
    constexpr uint32_t W = 128, H = 128;
    constexpr uint64_t RING = 0x1000'0000, DATA = 0x2000'0000, FB = 0x3000'0000;

    std::vector<uint64_t> ring;
    uint64_t cursor = DATA;
    auto load = [&](const std::vector<uint64_t>& w, uint64_t word) {
        sim.mem.write(cursor, w.data(), w.size() * 8);
        ring.insert(ring.end(), {pack_cmd_header(CmdOpcode::CMD_IGDC_DECODE, 2, ASSET_RAW, 0), cursor, (word * 8) << 32 | w.size() * 8});
        cursor += w.size() * 8;
    };

    // 1. Curvature of a unit cube: every corner has an angle defect of pi/2
    std::vector<std::array<float, 3>> p;
    for (int i = 0; i < 8; ++i) p.push_back({float(i & 1), float(i >> 1 & 1), float(i >> 2 & 1)});
    const auto he = bwgf::gpu::build_halfedge_mesh(p, {{0,2,3},{0,3,1},{4,5,7},{4,7,6},{0,1,5},{0,5,4},{2,6,7},{2,7,3},{0,4,6},{0,6,2},{1,3,7},{1,7,5}});
    load(he.vertices, sram::DDG_VERTS);
    load(he.halfedges, sram::DDG_HALFEDGES);
    ring.insert(ring.end(), {pack_cmd_header(CmdOpcode::CMD_DDG_DISPATCH, 2, DDG_GAUSS_MEAN, 8), sram::DDG_VERTS, sram::DDG_HALFEDGES});

    // 2. A shader reads K(0) back
    const auto shader = bwgf::asm_ir::assemble_bwgsl("MOV v0, 0\nDDG_GAUSS_K FragColor, v0\nHALT\n");
    sim.mem.write(cursor, shader.data(), shader.size() * 8);
    ring.insert(ring.end(), {pack_cmd_header(CmdOpcode::CMD_BIND_SHADER, 2, 0, 0), cursor, shader.size()});
    cursor += shader.size() * 8;
    ring.push_back(pack_cmd_header(CmdOpcode::CMD_RUN_SHADER, 0, 1, 0));

    // 3. Ray trace an octahedron facing the camera through its BVH
    const std::vector<BWGFGPUAdapter::Vertex> gem = {
        {64, 64, 0x1800, 0, 0, 0xFF3030F0}, {64, 14, 0x2400, 0, 0, 0xFF3030F0}, {114, 64, 0x2400, 0, 0, 0xFF3030F0},
        {64, 64, 0x1800, 0, 0, 0xFF30F030}, {114, 64, 0x2400, 0, 0, 0xFF30F030}, {64, 114, 0x2400, 0, 0, 0xFF30F030},
        {64, 64, 0x1800, 0, 0, 0xFFF08030}, {64, 114, 0x2400, 0, 0, 0xFFF08030}, {14, 64, 0x2400, 0, 0, 0xFFF08030},
        {64, 64, 0x1800, 0, 0, 0xFF30D0F0}, {14, 64, 0x2400, 0, 0, 0xFF30D0F0}, {64, 14, 0x2400, 0, 0, 0xFF30D0F0}};
    const auto bvh = BWGFGPUAdapter::build_sah_bvh(gem);
    std::vector<uint64_t> vbo;
    for (const auto& v : bvh.ordered_verts) { vbo.push_back(uint64_t(v.z) << 32 | uint64_t(v.y) << 16 | v.x); vbo.push_back(uint64_t(v.abgr) << 32); }
    load(vbo, sram::VBO);
    load(bvh.bvh_nodes, sram::BVH);
    ring.insert(ring.end(), {pack_cmd_header(CmdOpcode::CMD_BIND_MESH, 2, 0, 0), sram::VBO, gem.size() / 3,
                             pack_cmd_header(CmdOpcode::CMD_TRACE_RAYS, 2, TRACE_FROM_CAMERA, 0), uint64_t(H) << 16 | W, 2ULL,
                             pack_cmd_header(CmdOpcode::CMD_FENCE, 0, 0, 0xCAFEBABE)});
    sim.mem.write(RING, ring.data(), ring.size() * 8);

    auto wr = [&](MmioReg r, uint32_t v) { sim.mmio_write(uint32_t(r), v); };
    auto rd = [&](MmioReg r) { return sim.mmio_read(uint32_t(r)); };
    wr(MmioReg::RING_BASE_LO, uint32_t(RING)); wr(MmioReg::RING_SIZE, 64);
    wr(MmioReg::FB_BASE_LO, uint32_t(FB)); wr(MmioReg::FB_DIMS, H << 16 | W);
    wr(MmioReg::GPU_CTRL, 1); wr(MmioReg::RING_TAIL, uint32_t(ring.size()));
    for (int c = 0; c < 8'000'000 && rd(MmioReg::FENCE_VALUE) != 0xCAFEBABE; ++c) sim.tick();

    const double k0 = int32_t(rd(MmioReg::SHADER_OUT_LO)) / 65536.0;
    std::vector<uint32_t> fb(W * H);
    sim.mem.read(FB, fb.data(), fb.size() * 4);
    bwgf::sim::write_ppm("bwgfgpu_out.ppm", fb, W, H);
    const uint32_t red = fb[40 * W + 80];
    const bool drawn = (red & 0xFF) > 100 && (red & 0xFF) > (red >> 8 & 0xFF) + 50 && fb[0] == 0xFF6E381C;    // red facet lit by reflected sky, sky corner
    const bool ok = rd(MmioReg::FENCE_VALUE) == 0xCAFEBABE && std::fabs(k0 - M_PI / 2) < 1e-3 && drawn && (rd(MmioReg::IRQ_STATUS) & IRQ_ERRORS) == 0;
    std::printf("Fence 0x%08X | K(cube corner) = %.5f rad (pi/2 = %.5f) | rays %u | cycles %u | %s\n",
                rd(MmioReg::FENCE_VALUE), k0, M_PI / 2, rd(MmioReg::PERF_RAYS), rd(MmioReg::PERF_CYCLES), ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
