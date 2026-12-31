#pragma once
// What the test programs share: a check macro, and a simulated GPU with a command list.
#include "../drivers/triados/bwgfgpu_drm.hpp"
#include "../tb/sim_harness.hpp"
#include "../tools/bwgsl_asm.hpp"

using namespace bwgf::hw;
using bwgf::gpu::BWGFGPUAdapter;
using bwgf::sim::GpuSim;
using Vertex = BWGFGPUAdapter::Vertex;
namespace sram = bwgf::gpu::sram;

inline int g_checks = 0, g_fails = 0;
inline const char* g_test = "";
inline void check(bool ok, int line, const char* expr) { ++g_checks; if (!ok && ++g_fails <= 40) std::printf("  FAIL %s:%d  %s\n", g_test, line, expr); }
template <class... A> inline void check(bool ok, int line, const char* expr, const char* fmt, A... a) {
    check(ok, line, expr);
    if (!ok && g_fails <= 40) { std::printf("       "); if constexpr (sizeof...(a) == 0) std::printf("%s", fmt); else std::printf(fmt, a...); std::printf("\n"); }
}
#define CHECK(c, ...) check(bool(c), __LINE__, #c __VA_OPT__(,) __VA_ARGS__)

// A GPU with a command list. Memory latency and write stalls default to something awkward.
struct Rig {
    static constexpr uint64_t RING = 0x1000'0000, DATA = 0x2000'0000, FB = 0x3000'0000;
    static constexpr uint32_t RING_WORDS = 64;
    GpuSim sim;
    uint32_t w, h, tail{0}, fence{0};
    uint64_t cursor{DATA};
    std::vector<uint64_t> cmds;

    explicit Rig(uint32_t width = 128, uint32_t height = 128, uint32_t latency = 7, uint32_t stall = 20) : sim(latency, stall), w(width), h(height) { reset(); }
    void wr(MmioReg r, uint32_t v) { sim.mmio_write(uint32_t(r), v); }
    uint32_t rd(MmioReg r) { return sim.mmio_read(uint32_t(r)); }
    void reset() {
        tail = fence = 0; cmds.clear();
        wr(MmioReg::GPU_CTRL, 2); wr(MmioReg::RING_BASE_LO, uint32_t(RING)); wr(MmioReg::RING_SIZE, RING_WORDS);
        wr(MmioReg::FB_BASE_LO, uint32_t(FB)); wr(MmioReg::FB_DIMS, h << 16 | w); wr(MmioReg::IRQ_STATUS, ~0u); wr(MmioReg::GPU_CTRL, 1);
    }
    void cmd(CmdOpcode op, uint16_t flags, uint32_t imm, std::vector<uint64_t> pay = {}) {
        cmds.push_back(pack_cmd_header(op, uint8_t(pay.size()), flags, imm)); cmds.insert(cmds.end(), pay.begin(), pay.end());
    }
    uint64_t put(const void* p, size_t n) { const uint64_t a = cursor; sim.mem.write(a, p, n); cursor += (n + 63) & ~63ULL; return a; }
    void load(const std::vector<uint64_t>& d, uint64_t word, uint16_t fmt = ASSET_RAW) {
        cmd(CmdOpcode::CMD_IGDC_DECODE, fmt, 0, {put(d.data(), d.size() * 8), word * 8 << 32 | d.size() * 8});
    }
    void mesh(const std::vector<Vertex>& v, uint32_t word = 0, bool bvh = false) {
        std::vector<Vertex> o = v;
        if (bvh) { auto b = BWGFGPUAdapter::build_sah_bvh(v); o = b.ordered_verts; load(b.bvh_nodes, sram::BVH); } else load({0, 0}, sram::BVH);
        std::vector<uint64_t> d;
        for (auto& t : o) { d.push_back(uint64_t(t.z) << 32 | uint64_t(t.y) << 16 | t.x); d.push_back(uint64_t(t.abgr) << 32 | uint64_t(t.v) << 16 | t.u); }
        load(d, word); cmd(CmdOpcode::CMD_BIND_MESH, 0, 0, {word, v.size() / 3});
    }
    void shader(const std::string& src, uint32_t slot = 0) {
        auto c = bwgf::asm_ir::assemble_bwgsl(src); cmd(CmdOpcode::CMD_BIND_SHADER, 0, slot, {put(c.data(), c.size() * 8), c.size()});
    }
    void draw(uint64_t inst = 1, uint64_t pc = 0) { cmd(CmdOpcode::CMD_DRAW_RASTER, 0, 0, {pc << 32, inst}); }
    void clear(uint32_t c = 0xFF000000, uint16_t mask = 7) { cmd(CmdOpcode::CMD_CLEAR, mask, c); }
    void trace(uint32_t bounces, uint16_t flags = 0) { cmd(CmdOpcode::CMD_TRACE_RAYS, flags, 0, {uint64_t(h) << 16 | w, bounces}); }
    bool go(uint32_t limit = 60'000'000, uint32_t poll = 16) {                 // feeds the ring as it drains
        cmd(CmdOpcode::CMD_FENCE, 0, ++fence);
        uint32_t spent = 0;
        for (uint64_t word : cmds) {
            while (tail - rd(MmioReg::RING_HEAD) >= RING_WORDS) { wr(MmioReg::RING_TAIL, tail); sim.run(16); if ((spent += 16) > limit) return false; }
            sim.mem.write(RING + (tail++ & (RING_WORDS - 1)) * 8, &word, 8);
        }
        cmds.clear(); wr(MmioReg::RING_TAIL, tail);
        while (rd(MmioReg::FENCE_VALUE) != fence) { sim.run(poll); if ((spent += poll) > limit) return false; }
        cursor = DATA; return true;
    }
    std::vector<uint32_t> fb(uint64_t base = FB) { std::vector<uint32_t> v(size_t(w) * h); sim.mem.read(base, v.data(), v.size() * 4); return v; }
    uint32_t errors() { const uint32_t e = rd(MmioReg::IRQ_STATUS) & IRQ_ERRORS; wr(MmioReg::IRQ_STATUS, ~0u); return e; }
    // Reads scratchpad words by running a shader once per word
    std::vector<uint64_t> peek(uint32_t word, uint32_t n) {
        std::vector<uint64_t> out;
        for (uint32_t i = 0; i < n; ++i) {
            uint64_t v = 0;
            for (int half = 0; half < 2; ++half) {   // the high half is lane 1, picked out by DOT3 with (0, 1, 0)
                shader(std::string("MOV v1, ") + std::to_string(word + i) + "\nL1_LD4 v2, v1\nMOV v254, v2\n" +
                       (half ? "MOV v6, 0x3FFF9\nL1_LD4 v7, v6\nDOT3 v254, v2, v7\n" : "") + "HALT\n", 900);
                if (half) load({0x00010000'00000000ULL}, 0x3FFF9);
                cmd(CmdOpcode::CMD_RUN_SHADER, 1, 900);
                if (!go()) { CHECK(false, "peek timed out"); return out; }
                v |= uint64_t(rd(MmioReg::SHADER_OUT_LO)) << (32 * half);
            }
            out.push_back(v);
        }
        return out;
    }
};
