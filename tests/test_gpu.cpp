// Self-checking tests: every unit of the GPU against an independent C++ model.
// Usage: Vbwgfgpu_top [substring]   runs the tests whose name contains the substring.
#include <cmath>
#include <fstream>
#include <map>
#include <random>
#include <set>
#include <sstream>
#include "rig.hpp"

// The adapter header stands alone, so its constants are duplicated on purpose; they must agree.
#define SAME(E, n) static_assert(uint32_t(bwgf::hw::E::n) == uint32_t(bwgf::gpu::E::n))
SAME(MmioReg, RING_TAIL); SAME(MmioReg, FB_DIMS); SAME(MmioReg, PERF_RAYS); SAME(MmioReg, DDG_OUT_TRIS); SAME(MmioReg, SCAN_DIMS); SAME(MmioReg, FRAME_COUNT); SAME(MmioReg, MAX_TARGET_PX);
SAME(CmdOpcode, CMD_FENCE); SAME(CmdOpcode, CMD_IGDC_DECODE); SAME(CmdOpcode, CMD_BIND_SHADER); SAME(CmdOpcode, CMD_BIND_MESH); SAME(CmdOpcode, CMD_DDG_DISPATCH); SAME(CmdOpcode, CMD_DRAW_RASTER);
SAME(CmdOpcode, CMD_TRACE_RAYS); SAME(CmdOpcode, CMD_RUN_SHADER); SAME(CmdOpcode, CMD_SET_WINDOW); SAME(CmdOpcode, CMD_CLEAR); SAME(CmdOpcode, CMD_BIND_TARGET); SAME(CmdOpcode, CMD_DISPATCH_COMPUTE);
SAME(IrOpcode, IR_FFMA); SAME(IrOpcode, IR_DOT3); SAME(IrOpcode, IR_DDG_MEAN_H); SAME(IrOpcode, IR_L1_ST4); SAME(IrOpcode, IR_REFL_BLEND); SAME(IrOpcode, IR_PBR_GGX); SAME(IrOpcode, IR_BR_NZ); SAME(IrOpcode, IR_HALT); SAME(IrOpcode, IR_SHUF); SAME(IrOpcode, IR_DIV); SAME(IrOpcode, IR_SAR); SAME(IrOpcode, IR_EXP2); SAME(IrOpcode, IR_L1_ATOMIC_ADD); SAME(IrOpcode, IR_BARRIER); SAME(IrOpcode, IR_CMP_EQ); SAME(IrOpcode, IR_BR_Z);

static uint32_t rgb_dist(uint32_t a, uint32_t b) { uint32_t m = 0; for (int c = 0; c < 3; ++c) m = std::max<uint32_t>(m, std::abs(int(a >> 8 * c & 255) - int(b >> 8 * c & 255))); return m; }

// ------------------------------------------------------------------------------------------------
static void test_assembler() {
    using bwgf::asm_ir::assemble_bwgsl;
    auto c = assemble_bwgsl("  top: MOV v1, 0x1F ; hex ending in F is an integer\nMOV v2, -0.5f\nMOV v3, -1\nBR_NZ top, v1\nJMP end\nNOP\nend: HALT\n");
    CHECK(c.size() == 7);
    CHECK(uint32_t(c[0]) == 0x1F); CHECK(uint32_t(c[1]) == uint32_t(-32768)); CHECK(uint32_t(c[2]) == 0xFFFFFFFF);
    CHECK(int32_t(c[3]) == -4); CHECK(int32_t(c[4]) == 1);
    for (const char* bad : {"FROB v1", "FADD v1, v2", "MOV v256, 0", "JMP nowhere", "a: NOP\na: NOP", "MOV v1, 12abc", "MOV v1, 40000.0", "MOV vx, 1"}) {
        bool threw = false; std::string msg;
        try { assemble_bwgsl(bad); } catch (const std::runtime_error& e) { threw = true; msg = e.what(); }
        CHECK(threw && msg.rfind("line ", 0) == 0, "'%s' -> '%s'", bad, msg.c_str());
    }
    bool big = false; try { std::string s; for (int i = 0; i < 1025; ++i) s += "NOP\n"; assemble_bwgsl(s); } catch (const std::runtime_error&) { big = true; } CHECK(big);
}

static void test_assets() {
    for (uint32_t lat : {0u, 1u, 9u}) {
        Rig r(128, 128, lat);
        std::mt19937_64 rng(lat + 1);
        std::vector<uint64_t> raw(12); for (auto& x : raw) x = rng(); raw[3] = 0x01AA'BBCC'DDEE'FF00ULL;    // looks like a run tag
        r.load(raw, 0x100); CHECK(r.peek(0x100, 12) == raw);
        r.load({7, (0x01ULL << 56) | (5ULL << 40) | 0xAB'CDEF'0123ULL, 9}, 0x200, ASSET_RLE);
        CHECK(r.peek(0x200, 7) == (std::vector<uint64_t>{7, 0xABCDEF0123, 0xABCDEF0123, 0xABCDEF0123, 0xABCDEF0123, 0xABCDEF0123, 9}));
        CHECK(r.errors() == 0);
        for (size_t n : {0, 1, 7, 8, 9, 16, 17, 23}) {             // IGDC v2 "stored" archives of awkward lengths
            std::vector<uint8_t> body(n), arc{'I', 'G', 'D', 'C', 2, 0}; for (auto& b : body) b = uint8_t(rng());
            for (int i = 0; i < 8; ++i) arc.push_back(uint8_t(n >> 8 * i));
            for (int i = 0; i < 8; ++i) arc.push_back(uint8_t((n + 23) >> 8 * i));
            arc.push_back(1); arc.insert(arc.end(), body.begin(), body.end());
            r.load({1, 2, 3, 4}, 0x300);
            r.cmd(CmdOpcode::CMD_IGDC_DECODE, ASSET_IGDC, 0, {r.put(arc.data(), arc.size()), 0x300ULL * 8 << 32 | arc.size()});
            std::vector<uint64_t> want{1, 2, 3, 4}; for (size_t i = 0; i < n; i += 8) { want[i / 8] = 0; std::memcpy(&want[i / 8], &body[i], std::min<size_t>(8, n - i)); }
            CHECK(r.peek(0x300, 4) == want, "length %zu latency %u", n, lat); CHECK(r.errors() == 0);
            if (n == 9) {
                auto bad = arc; bad[22] = 2;  r.cmd(CmdOpcode::CMD_IGDC_DECODE, ASSET_IGDC, 0, {r.put(bad.data(), bad.size()), 0x300ULL * 8 << 32 | bad.size()}); CHECK(r.go()); CHECK(r.errors() == IRQ_ASSET_ERROR);
                bad = arc; bad[4] = 1;        r.cmd(CmdOpcode::CMD_IGDC_DECODE, ASSET_IGDC, 0, {r.put(bad.data(), bad.size()), 0x300ULL * 8 << 32 | bad.size()}); CHECK(r.go()); CHECK(r.errors() == IRQ_ASSET_ERROR);
                r.cmd(CmdOpcode::CMD_IGDC_DECODE, ASSET_IGDC, 0, {r.put(arc.data(), arc.size()), 0x300ULL * 8 << 32 | 24}); CHECK(r.go()); CHECK(r.errors() == IRQ_ASSET_ERROR);   // truncated
            }
        }
        r.load({1, 2, 3}, 0x3FFFE); CHECK(r.go()); CHECK(r.errors() == IRQ_ASSET_ERROR);                       // runs off the end of SRAM
        // Same engine through MMIO instead of the ring
        const uint64_t src = r.put(raw.data(), 32);
        r.wr(MmioReg::IGDC_SRC_LO, uint32_t(src)); r.wr(MmioReg::IGDC_SRC_HI, 0); r.wr(MmioReg::IGDC_DST_SRAM, 0x400 * 8); r.wr(MmioReg::IGDC_LEN_CTRL, 1u << 31 | 32);
        for (int i = 0; i < 1000 && r.rd(MmioReg::IGDC_LEN_CTRL) >> 31; ++i) r.sim.tick();
        CHECK(!(r.rd(MmioReg::IGDC_LEN_CTRL) >> 31)); CHECK(r.peek(0x400, 4) == std::vector<uint64_t>(raw.begin(), raw.begin() + 4));
    }
    const std::vector<uint64_t> runs(50, 5); auto p = bwgf::gpu::compress_rle(runs); CHECK(p && p->size() == 1); CHECK(!bwgf::gpu::compress_rle({1ULL << 56, 5, 5, 5}));
}

// ------------------------------------------------------------------------------------------------
using V3 = std::array<double, 3>;
static V3 sub(V3 a, V3 b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
static double dot(V3 a, V3 b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
static V3 cross(V3 a, V3 b) { return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]}; }
static double len(V3 a) { return std::sqrt(dot(a, a)); }

struct TriMesh { std::vector<std::array<float, 3>> p; std::vector<std::array<uint32_t, 3>> f; };
static TriMesh icosphere(int levels, float radius) {
    const float t = (1 + std::sqrt(5.0f)) / 2;
    TriMesh m{{{-1,t,0},{1,t,0},{-1,-t,0},{1,-t,0},{0,-1,t},{0,1,t},{0,-1,-t},{0,1,-t},{t,0,-1},{t,0,1},{-t,0,-1},{-t,0,1}},
              {{0,11,5},{0,5,1},{0,1,7},{0,7,10},{0,10,11},{1,5,9},{5,11,4},{11,10,2},{10,7,6},{7,1,8},{3,9,4},{3,4,2},{3,2,6},{3,6,8},{3,8,9},{4,9,5},{2,4,11},{6,2,10},{8,6,7},{9,8,1}}};
    while (levels--) {
        std::map<std::pair<uint32_t, uint32_t>, uint32_t> mid; std::vector<std::array<uint32_t, 3>> nf;
        auto midpoint = [&](uint32_t a, uint32_t b) { auto k = std::minmax(a, b); auto [it, fresh] = mid.emplace(k, uint32_t(m.p.size())); if (fresh) m.p.push_back({(m.p[a][0] + m.p[b][0]) / 2, (m.p[a][1] + m.p[b][1]) / 2, (m.p[a][2] + m.p[b][2]) / 2}); return it->second; };
        for (auto [a, b, c] : m.f) { uint32_t x = midpoint(a, b), y = midpoint(b, c), z = midpoint(c, a); nf.insert(nf.end(), {{a, x, z}, {b, y, x}, {c, z, y}, {x, y, z}}); }
        m.f = nf;
        for (auto& v : m.p) { float l = std::hypot(v[0], v[1], v[2]); for (auto& c : v) c *= 1 / l; }
    }
    for (auto& v : m.p) { float l = std::hypot(v[0], v[1], v[2]); for (auto& c : v) c *= radius / l; }
    return m;
}

static void check_curvature(const TriMesh& m, const char* name, double* sum_k = nullptr, uint32_t latency = 5) {
    Rig r(128, 128, latency);
    const auto he = bwgf::gpu::build_halfedge_mesh(m.p, m.f);
    r.load(he.vertices, sram::DDG_VERTS); r.load(he.halfedges, sram::DDG_HALFEDGES);
    r.cmd(CmdOpcode::CMD_DDG_DISPATCH, DDG_GAUSS_MEAN, uint32_t(m.p.size()), {sram::DDG_VERTS, sram::DDG_HALFEDGES});
    CHECK(r.go(), "%s", name); CHECK(r.errors() == 0, "%s", name);
    // Reference: same formulas as BwgfManifold, face by face, in double, on the quantised positions
    const size_t n = m.p.size();
    std::vector<V3> p(n), lap(n, V3{}); std::vector<double> ang(n, 0), area(n, 0); std::vector<bool> open(n, false);
    for (size_t i = 0; i < n; ++i) for (int k = 0; k < 3; ++k) p[i][k] = std::round(m.p[i][k] * 256.0) / 256.0;
    std::set<std::pair<uint32_t, uint32_t>> e; for (auto& f : m.f) for (int k = 0; k < 3; ++k) e.insert({f[k], f[(k + 1) % 3]});
    for (auto [a, b] : e) if (!e.count({b, a})) open[a] = open[b] = true;
    for (auto& f : m.f) for (int k = 0; k < 3; ++k) {
        const uint32_t v = f[k], b = f[(k + 1) % 3], c = f[(k + 2) % 3];
        const V3 e1 = sub(p[b], p[v]), e2 = sub(p[c], p[v]), e3 = sub(p[c], p[b]); const double s = len(cross(e1, e2));
        if (s == 0) continue;
        ang[v] += std::atan2(s, dot(e1, e2)); area[v] += s / 6; const double cb = -dot(e1, e3) / s, cc = dot(e2, e3) / s;
        for (int q = 0; q < 3; ++q) lap[v][q] += 0.5 * (cc * e1[q] + cb * e2[q]);
    }
    double worst_k = 0, worst_h = 0, total = 0;
    const std::vector<size_t> picks = [&] { std::vector<size_t> s; for (size_t i = 0; i < n; i += std::max<size_t>(1, n / 24)) s.push_back(i); s.push_back(n - 1); return s; }();
    const bool every = sum_k != nullptr;
    for (size_t i = 0; i < n; ++i) {
        if (!every && !std::count(picks.begin(), picks.end(), i)) continue;
        const double k = int32_t(uint32_t(r.peek(sram::GAUSS_K + uint32_t(i), 1)[0])) / 65536.0, h = int32_t(uint32_t(r.peek(sram::MEAN_H + uint32_t(i), 1)[0])) / 65536.0;
        const double wk = (open[i] ? M_PI : 2 * M_PI) - ang[i], wh = open[i] ? 0 : len(lap[i]) / (2 * area[i]);
        worst_k = std::max(worst_k, std::fabs(k - wk)); worst_h = std::max(worst_h, std::fabs(h - wh) / std::max(1.0, wh)); total += k;
    }
    CHECK(worst_k < 3e-5, "%s: K off by %g", name, worst_k); CHECK(worst_h < 2e-4, "%s: H off by %g", name, worst_h);
    if (sum_k) *sum_k = total;
}

static void test_curvature() {
    double s = 0;
    check_curvature({{{0,0,0},{1,0,0},{0,1,0},{0,0,1}}, {{0,2,1},{0,1,3},{0,3,2},{1,2,3}}}, "tetrahedron", &s); CHECK(std::fabs(s - 4 * M_PI) < 1e-3, "Gauss-Bonnet: %f", s);
    check_curvature(icosphere(0, 2.0f), "icosahedron", &s, 0);                                                   CHECK(std::fabs(s - 4 * M_PI) < 1e-3, "Gauss-Bonnet: %f", s);
    check_curvature(icosphere(2, 100.0f), "icosphere r=100");
    TriMesh saddle, torus;
    for (int y = 0; y <= 6; ++y) for (int x = 0; x <= 6; ++x) saddle.p.push_back({float(x), float(y), 0.15f * float((x - 3) * (x - 3) - (y - 3) * (y - 3))});
    for (uint32_t y = 0; y < 6; ++y) for (uint32_t x = 0; x < 6; ++x) { uint32_t a = y * 7 + x; saddle.f.push_back({a, a + 1, a + 8}); saddle.f.push_back({a, a + 8, a + 7}); }
    check_curvature(saddle, "open saddle", &s); CHECK(std::fabs(s - 2 * M_PI) < 1e-2, "Gauss-Bonnet on a disc: %f", s);
    for (int i = 0; i < 8; ++i) for (int j = 0; j < 6; ++j) { float a = float(i * M_PI / 4), b = float(j * M_PI / 3), q = 10 + 4 * std::cos(b); torus.p.push_back({q * std::cos(a), q * std::sin(a), 4 * std::sin(b)}); }
    for (uint32_t i = 0; i < 8; ++i) for (uint32_t j = 0; j < 6; ++j) { uint32_t a = i * 6 + j, b = (i + 1) % 8 * 6 + j, c = (i + 1) % 8 * 6 + (j + 1) % 6, d = i * 6 + (j + 1) % 6; torus.f.push_back({a, b, c}); torus.f.push_back({a, c, d}); }
    check_curvature(torus, "torus", &s); CHECK(std::fabs(s) < 1e-2, "Gauss-Bonnet on a torus: %f", s);

    for (auto& bad : std::vector<TriMesh>{{{{0,0,0},{1,0,0},{0,1,0},{0,0,1}}, {{0,1,2},{0,1,3}}}, {{{0,0,0},{1,0,0},{0,1,0},{-1,0,0},{0,-1,0}}, {{0,1,2},{0,3,4}}}, {{{200,0,0},{1,0,0},{0,1,0}}, {{0,1,2}}}}) {
        bool threw = false; try { bwgf::gpu::build_halfedge_mesh(bad.p, bad.f); } catch (const std::runtime_error&) { threw = true; } CHECK(threw);
    }
    // A corrupt table whose walk never closes must stop with an error, not hang
    Rig r; std::vector<uint64_t> v(3, 0), h; v[1] = 256; v[2] = 256 << 16; for (uint64_t i = 0; i < 6; ++i) h.push_back((i % 3) << 32 | uint64_t(3) << 16 | i % 3);
    r.load(v, sram::DDG_VERTS); r.load(h, sram::DDG_HALFEDGES); r.cmd(CmdOpcode::CMD_DDG_DISPATCH, DDG_GAUSS, 1, {sram::DDG_VERTS, sram::DDG_HALFEDGES}); CHECK(r.go()); CHECK(r.errors() == IRQ_COMMAND_FAULT);
}

static void test_tessellation() {
    Rig r;
    r.mesh({{10, 10, 0x2000, 0, 0, 0xFF0000FF}, {90, 10, 0x2000, 0x400, 0, 0xFF0000FF}, {10, 90, 0x2000, 0, 0x400, 0xFF0000FF},      // large: split in 4
            {100, 100, 0x2000, 0, 0, 0xFF00FF00}, {105, 100, 0x2000, 0, 0, 0xFF00FF00}, {100, 105, 0x2000, 0, 0, 0xFF00FF00}}, 0x200); // small: copied
    r.cmd(CmdOpcode::CMD_DDG_DISPATCH, DDG_TESSELLATE, 2, {0x1000}); CHECK(r.go());
    CHECK(r.rd(MmioReg::DDG_OUT_TRIS) == 5);
    auto xy = [](uint64_t w) { return std::pair<int, int>(w & 0xFFFF, w >> 16 & 0xFFFF); };
    auto o = r.peek(0x1000, 30);
    CHECK(xy(o[0]) == std::make_pair(10, 10)); CHECK(xy(o[2]) == std::make_pair(50, 10)); CHECK(xy(o[4]) == std::make_pair(10, 50));
    CHECK((o[2] >> 32) < 0x2000); CHECK(xy(o[24]) == std::make_pair(100, 100)); CHECK((o[24] >> 32) == 0x2000);
    // Binding with flag 0 takes the hardware's triangle count: the small copied triangle must appear
    r.clear(); r.cmd(CmdOpcode::CMD_BIND_MESH, 1, 0, {0x1000, 0}); r.draw(); CHECK(r.go());
    auto fb = r.fb(); CHECK(fb[101 * 128 + 101] == 0xFF00FF00); CHECK((fb[20 * 128 + 20] & 0xFF) > 0x80);
}

// ------------------------------------------------------------------------------------------------
static void test_shader() {
    Rig r;
    auto eval = [&](const std::string& src) { r.shader(src); r.cmd(CmdOpcode::CMD_RUN_SHADER, 1, 0); CHECK(r.go()); return int32_t(r.rd(MmioReg::SHADER_OUT_LO)); };
    CHECK(eval("MOV v1, 1.5\nMOV v2, -2.25\nFADD v254, v1, v2\nHALT") == int(-0.75 * 65536));
    CHECK(eval("MOV v1, 1.5\nMOV v2, -2.25\nFSUB v254, v1, v2\nHALT") == int(3.75 * 65536));
    CHECK(eval("MOV v1, 1.5\nMOV v2, -2.25\nFMUL v254, v1, v2\nHALT") == int(-3.375 * 65536));
    CHECK(eval("MOV v1, 1.5\nMOV v2, 2.0\nMOV v3, 0.25\nFFMA v254, v1, v2, v3\nHALT") == int(3.25 * 65536));
    CHECK(eval("MOV v1, 2.0\nMOV v2, 0.5\nDOT3 v254, v1, v2\nHALT") == 3 * 65536);
    CHECK(eval("MOV v1, 1\nMOV v2, 2\nMOV v3, 10\nMOV v4, 20\nCMP_LT v5, v1, v2\nSEL v254, v3, v4, v5\nHALT") == 10);
    CHECK(eval("MOV v1, 3\nMOV v2, 2\nMOV v3, 10\nMOV v4, 20\nCMP_LT v5, v1, v2\nSEL v254, v3, v4, v5\nHALT") == 20);
    CHECK(eval("MOV v1, 5\nMOV v2, -1\nMOV v254, 0\nloop: FADD v254, v254, v1\nFADD v1, v1, v2\nBR_NZ loop, v1\nJMP end\nMOV v254, 999\nend: HALT") == 15);
    CHECK(eval("MOV v1, 0x3000\nMOV v2, 1234\nL1_ST4 v1, v2, 5\nL1_LD4 v254, v1, 5\nHALT") == 1234);
    CHECK(eval("MOV zero, 77\nMOV v254, zero\nHALT") == 0);
    CHECK(eval("MOV v254, 7\nEMIT\nMOV v254, 8\nHALT") == 8);
    r.load({111}, sram::GAUSS_K + 3); r.load({222}, sram::MEAN_H + 3);
    CHECK(eval("MOV v1, 3\nDDG_GAUSS_K v254, v1\nHALT") == 111); CHECK(eval("MOV v1, 3\nDDG_MEAN_H v254, v1\nHALT") == 222);
    CHECK(r.errors() == 0); CHECK((r.rd(MmioReg::ACTIVE_CORES) >> 8) == 0xFF);

    // Eight cores contend for memory: each writes its own lane number, three waves in a row
    r.shader("MOV v1, 0x3100\nMOV v3, 1.0\nMOV v4, 0xFFFF\nFMUL v2, v250, v3\nJMP go\nHALT\ngo: L1_ST4 v2, v250, 0x3100\nHALT"); r.cmd(CmdOpcode::CMD_RUN_SHADER, 3, 0); CHECK(r.go());
    const uint64_t lane0 = r.peek(0x3100, 1)[0]; for (uint32_t i = 0; i < 8; ++i) CHECK(uint32_t(r.peek(0x3100 + i, 1)[0]) == uint32_t(lane0) + i, "lane %u", i);

    // Faults: unknown instruction, endless loop, then a normal program still runs
    const uint64_t junk[] = {0xEEULL << 56}; r.cmd(CmdOpcode::CMD_BIND_SHADER, 0, 0, {r.put(junk, 8), 1}); r.cmd(CmdOpcode::CMD_RUN_SHADER, 2, 0); CHECK(r.go()); CHECK(r.errors() == IRQ_COMMAND_FAULT);
    CHECK(r.errors() == 0);
    r.shader("top: JMP top"); r.cmd(CmdOpcode::CMD_RUN_SHADER, 1, 0); CHECK(r.go()); CHECK(r.errors() == IRQ_COMMAND_FAULT);
    CHECK(eval("MOV v254, 42\nHALT") == 42); CHECK(r.errors() == 0);
    std::string full; for (int i = 0; i < 1022; ++i) full += "NOP\n"; CHECK(eval(full + "MOV v254, 5\nHALT") == 5);     // exactly 1024 instructions
}

static void test_vector_ops() {
    Rig r;
    auto eval = [&](const std::string& src) { r.shader(src + "\nHALT"); r.cmd(CmdOpcode::CMD_RUN_SHADER, 1, 0); CHECK(r.go()); return int32_t(r.rd(MmioReg::SHADER_OUT_LO)); };
    // v1 = (1, 2, 3, 4), v2 = (5, 6, 7, 8), as integers
    const std::string setup = "MOV v9, 1\nMOV v8, 2\nSHUF v1, v9, v8, 0x8840\nMOV v9, 3\nMOV v8, 4\nSHUF v7, v9, v8, 0x8840\nSHUF v1, v1, v7, 0x5410\nMOV v9, 4\nFADD v2, v1, v9\n";
    for (int lane = 0; lane < 4; ++lane) {
        const std::string pick = "\nSHUF v254, v3, v3, " + std::to_string(lane);
        auto at = [&](const std::string& op) { return eval(setup + op + pick); };
        const int a = lane + 1, b = lane + 5;
        CHECK(at("SHUF v3, v1, v2") == a); CHECK(at("SHUF v3, v1, v2, 0x7654") == b); CHECK(at("SHUF v3, v1, v2, 0x0123") == 4 - lane);
        CHECK(at("SHUF v3, v1, v2, 0x8F81") == (lane == 0 ? 2 : lane == 3 ? 0 : 0));
        CHECK(at("FMIN v3, v1, v2") == a); CHECK(at("FMAX v3, v1, v2") == b); CHECK(at("IMUL v3, v1, v2") == a * b);
        CHECK(at("AND v3, v1, v2") == (a & b)); CHECK(at("OR v3, v1, v2") == (a | b)); CHECK(at("XOR v3, v1, v2") == (a ^ b));
        CHECK(at("SHL v3, v2, v1") == b << a); CHECK(at("SHR v3, v2, zero, 1") == b >> 1); CHECK(at("SHL v3, v2, v1, 3") == b << (a + 3));
        CHECK(at("IDIV v3, v2, v1") == b / a); CHECK(at("FDIV v3, v1, v2") == (a << 16) / b);
        CHECK(at("SQRT v3, v2") == int(std::floor(std::sqrt(b / 65536.0) * 65536)));
    }
    CHECK(eval("MOV v1, -8\nSAR v254, v1, zero, 1") == -4); CHECK(uint32_t(eval("MOV v1, -8\nSHR v254, v1, zero, 1")) == 0x7FFFFFFC);
    CHECK(eval("MOV v1, -7\nMOV v2, 2\nIDIV v254, v1, v2") == -3); CHECK(uint32_t(eval("MOV v1, -7\nMOV v2, 2\nUDIV v254, v1, v2")) == 0x7FFFFFFC);
    CHECK(eval("MOV v1, -7.5\nMOV v2, 2.5\nFDIV v254, v1, v2") == -3 * 65536); CHECK(eval("MOV v1, 7.5\nFDIV v254, v1, zero") == 0);
    CHECK(eval("MOV v1, 30000.0\nMOV v2, 0.25\nFDIV v254, v1, v2") == INT32_MAX); CHECK(eval("MOV v1, -30000.0\nMOV v2, 0.25\nFDIV v254, v1, v2") == INT32_MIN);
    CHECK(eval("MOV v1, -4.0\nSQRT v254, v1") == 0); CHECK(eval("MOV v1, 2.0\nDOT2 v254, v1, v1") == 8 * 65536); CHECK(eval("MOV v1, 2.0\nDOT4 v254, v1, v1") == 16 * 65536);
    CHECK(eval("MOV v1, 5\nMOV v2, 5\nCMP_EQ v254, v1, v2") == -1); CHECK(eval("MOV v1, 5\nCMP_EQ v254, v1, zero") == 0);
    CHECK(eval("MOV v254, 1\nBR_Z over, zero\nMOV v254, 2\nover: MOV v1, 1\nBR_Z out, v1\nFADD v254, v254, v1\nout: NOP") == 2);
    for (double x : {-100.0, 0.0, 0.25, 1 / 255.0, 0.5, 0.7, 254.6 / 255, 1.0, 2.0, 30000.0})
        CHECK((eval("MOV v1, " + std::to_string(x) + "\nPACK v254, v1") & 255) == int(std::floor(std::clamp(std::round(x * 65536) / 65536, 0.0, 1.0) * 255 + 0.5)), "%f", x);
    for (int c : {0, 1, 127, 128, 200, 255}) { const int got = eval("MOV v1, " + std::to_string(c << 8) + "\nUNPACK v1, v1\nSHUF v254, v1, v1, 1"); CHECK(std::abs(got - c * 65536.0 / 255) < 1.0, "%d -> %d", c, got); }
    for (double x : {0.001, 0.1, 0.5, 1.0, 1.5, 2.0, 3.7, 1000.0, 32000.0}) {
        const double q = std::round(x * 65536) / 65536; CHECK(std::fabs(eval("MOV v1, " + std::to_string(x) + "\nLOG2 v254, v1") / 65536.0 - std::log2(q)) < 3e-5, "log2 %f", x);
    }
    CHECK(eval("LOG2 v254, zero") == INT32_MIN);
    for (double x : {-20.0, -5.3, -1.0, -0.01, 0.0, 0.3, 0.999, 1.0, 7.25, 14.9}) {
        const double q = std::round(x * 65536) / 65536, want = std::exp2(q); CHECK(std::fabs(eval("MOV v1, " + std::to_string(x) + "\nEXP2 v254, v1") / 65536.0 - want) < 1.2e-5 + want * 2e-7, "exp2 %f", x);
    }
    CHECK(eval("MOV v1, 15.0\nEXP2 v254, v1") == INT32_MAX); CHECK(r.errors() == 0);
}

static void test_compute() {
    Rig r;
    auto word = [&](uint32_t a) { return r.peek(a, 1)[0]; };
    auto file = [](const std::string& name) { std::ifstream f("shaders/" + name); std::ostringstream s; s << f.rdbuf(); return s.str(); };
    // Atomic adds from every invocation, with grids that do not divide by eight
    for (auto g : std::vector<std::array<uint64_t, 3>>{{1, 1, 1}, {8, 1, 1}, {13, 3, 2}, {64, 1, 1}, {3, 5, 1}, {0, 4, 4}}) {
        r.load({7ULL << 32}, 0x30000); r.shader(file("compute_reduce.bwgsl"));
        r.cmd(CmdOpcode::CMD_DISPATCH_COMPUTE, 0, 0, {g[2] << 32 | g[1] << 16 | g[0]}); CHECK(r.go());
        CHECK(word(0x30000) == (7ULL << 32 | g[0] * g[1] * g[2]), "%d x %d x %d gave %d", int(g[0]), int(g[1]), int(g[2]), int(uint32_t(word(0x30000))));
    }
    // Each invocation sees its own position exactly once: word x + 16 y + 64 z holds {z, y, x} + 1
    std::vector<uint64_t> blank(256, 0); r.load(blank, 0x31000);
    r.shader("SHUF v1, v250, v250, 0x8881\nSHUF v2, v250, v250, 0x8882\nSHL v1, v1, zero, 4\nSHL v2, v2, zero, 6\nFADD v3, v250, v1\nFADD v3, v3, v2\nFADD v4, v3, zero\nMOV v5, 1\nATOMIC_ADD v6, v4, v5, 0x31000\nHALT");
    r.cmd(CmdOpcode::CMD_DISPATCH_COMPUTE, 0, 0, {3ULL << 32 | 4ULL << 16 | 11}); CHECK(r.go());
    { auto got = r.peek(0x31000, 192); int bad = 0; for (uint32_t i = 0; i < 192; ++i) bad += got[i] != ((i & 15) < 11 ? 1u : 0u); CHECK(bad == 0, "%d words", bad); }
    // The barrier: every core reads the full count, although they reach the counter one after another
    r.load({0}, 0x3F000); r.shader(file("compute_atomic_hist.bwgsl") ); r.cmd(CmdOpcode::CMD_RUN_SHADER, 1, 0); CHECK(r.go()); CHECK(r.rd(MmioReg::SHADER_OUT_LO) == 8);
    r.load({0}, 0x3F000); r.shader("MOV v1, 0x3F000\nMOV v2, 1\nMOV v7, 40\nIMUL v7, v7, v250\nFADD v7, v7, v2\nspin: FSUB v7, v7, v2\nBR_NZ spin, v7\nATOMIC_ADD v3, v1, v2\nBARRIER\nL1_LD4 v4, v1\nL1_ST4 v250, v4, 0x31100\nHALT");
    r.cmd(CmdOpcode::CMD_DISPATCH_COMPUTE, 0, 0, {1ULL << 32 | 1ULL << 16 | 6}); CHECK(r.go());
    for (uint32_t i = 0; i < 6; ++i) CHECK(uint32_t(word(0x31100 + i)) == 6, "invocation %u", i);
    // A core that stops early does not hold the others at the barrier
    r.shader("BR_NZ stay, v250\nHALT\nstay: BARRIER\nMOV v254, 1\nHALT"); r.cmd(CmdOpcode::CMD_DISPATCH_COMPUTE, 0, 0, {1ULL << 32 | 1ULL << 16 | 8}); CHECK(r.go()); CHECK(r.errors() == 0);
    // A fault ends the dispatch, is reported once, and leaves no trace on a later, narrower one
    const uint64_t junk[] = {0xEEULL << 56}; r.cmd(CmdOpcode::CMD_BIND_SHADER, 0, 0, {r.put(junk, 8), 1}); r.cmd(CmdOpcode::CMD_DISPATCH_COMPUTE, 0, 0, {1ULL << 32 | 1ULL << 16 | 8}); CHECK(r.go()); CHECK(r.errors() == IRQ_COMMAND_FAULT);
    r.shader("MOV v254, 5\nHALT"); r.cmd(CmdOpcode::CMD_DISPATCH_COMPUTE, 0, 0, {1ULL << 32 | 1ULL << 16 | 2}); CHECK(r.go()); CHECK(r.errors() == 0);
    r.cmd(CmdOpcode::CMD_DISPATCH_COMPUTE, 0, 0); CHECK(r.go()); CHECK(r.errors() == IRQ_COMMAND_FAULT);     // no grid given
}

// ------------------------------------------------------------------------------------------------
struct RefPx { int cov; double z, c[4]; };
static bool ref_inside(double x, double y, const Vertex* t, double area, bool strict) {
    for (int e = 0; e < 3; ++e) { const Vertex &a = t[e], &b = t[(e + 1) % 3]; double v = (x - a.x) * (double(b.y) - a.y) - (y - a.y) * (double(b.x) - a.x); if (area < 0) v = -v; if (strict ? v <= 0 : v < 0) return false; }
    return true;
}
static void test_raster() {
    std::mt19937 rng(7);
    Rig r;
    // Random triangles of both windings against a floating-point model
    for (int n = 0; n < 12; ++n) {
        Vertex t[3]; for (auto& v : t) v = {uint16_t(rng() % 160), uint16_t(rng() % 160), uint16_t(0x1000 + rng() % 0x6000), 0, 0, 0xFF000000 | uint32_t(rng() & 0xFFFFFF)};
        const double area = (double(t[2].x) - t[0].x) * (double(t[1].y) - t[0].y) - (double(t[2].y) - t[0].y) * (double(t[1].x) - t[0].x);
        r.clear(0xFF000000); r.mesh({t[0], t[1], t[2]}); r.draw(); CHECK(r.go());
        const auto fb = r.fb(); int wrong_cov = 0, wrong_col = 0;
        if (area == 0) continue;
        for (int y = 0; y < 128; ++y) for (int x = 0; x < 128; ++x) {
            static const double ox[4] = {-.125, .375, -.375, .125}, oy[4] = {-.375, -.125, .125, .375};
            int lo = 0, hi = 0; for (int k = 0; k < 4; ++k) { const double sx = x + .5 + ox[k], sy = y + .5 + oy[k]; lo += ref_inside(sx, sy, t, area, true); hi += ref_inside(sx, sy, t, area, false); }
            const bool lit = fb[y * 128 + x] != 0xFF000000;
            if ((lo == 4 && !lit) || (hi == 0 && lit)) ++wrong_cov;
            if (lo == 4) {
                double w[3], s = 0; const double cx = x + .5, cy = y + .5;
                for (int i = 0; i < 3; ++i) { const Vertex &a = t[(i + 1) % 3], &b = t[(i + 2) % 3]; w[i] = std::max(0.0, ((cx - a.x) * (double(b.y) - a.y) - (cy - a.y) * (double(b.x) - a.x)) / area) / t[i].z; s += w[i]; }
                uint32_t want = 0xFF000000; for (int c = 0; c < 3; ++c) { double v = 0; for (int i = 0; i < 3; ++i) v += w[i] * (t[i].abgr >> 8 * c & 255); want |= uint32_t(v / s) << 8 * c; }
                if (rgb_dist(want, fb[y * 128 + x]) > 2) ++wrong_col;
            }
        }
        CHECK(wrong_cov == 0, "triangle %d: %d pixels", n, wrong_cov); CHECK(wrong_col == 0, "triangle %d: %d pixels", n, wrong_col);
    }
    // A fan of triangles sharing edges at odd angles leaves no seam and no double hit
    std::vector<Vertex> fan; const uint16_t rim[][2] = {{10, 13}, {61, 3}, {120, 17}, {117, 71}, {101, 119}, {43, 122}, {5, 90}};
    for (int i = 0; i < 7; ++i) { auto a = rim[i], b = rim[(i + 1) % 7]; fan.insert(fan.end(), {{57, 63, 0x2000, 0, 0, 0xFFFFFFFF}, {a[0], a[1], 0x2000, 0, 0, 0xFFFFFFFF}, {b[0], b[1], 0x2000, 0, 0, 0xFFFFFFFF}}); }
    r.clear(0xFF000000); r.mesh(fan); r.draw(); CHECK(r.go());
    { auto fb = r.fb(); int holes = 0; for (int y = 24; y < 86; ++y) for (int x = 14; x < 100; ++x) holes += fb[y * 128 + x] != 0xFFFFFFFF; CHECK(holes == 0, "%d seam pixels", holes); }
    // A shared vertical edge on a tile and window boundary (once drew a line of background through it)
    r.clear(0xFF000000); r.mesh({{64, 8, 0x2000, 0, 0, 0xFFFFFFFF}, {120, 60, 0x2000, 0, 0, 0xFFFFFFFF}, {64, 120, 0x2000, 0, 0, 0xFFFFFFFF}, {64, 8, 0x2000, 0, 0, 0xFFFFFFFF}, {64, 120, 0x2000, 0, 0, 0xFFFFFFFF}, {8, 60, 0x2000, 0, 0, 0xFFFFFFFF}}); r.draw(); CHECK(r.go());
    { auto fb = r.fb(); int holes = 0; for (int y = 14; y < 112; ++y) for (int x = 62; x < 67; ++x) holes += fb[y * 128 + x] != 0xFFFFFFFF; CHECK(holes == 0, "%d seam pixels", holes); }
    // Edges of earlier shapes must not open holes in a later surface: clutter, then a two-triangle quad, then something behind it
    for (int n = 0; n < 6; ++n) {
        std::vector<Vertex> clutter; for (int i = 0; i < 36; ++i) clutter.push_back({uint16_t(rng() % 128), uint16_t(rng() % 128), 0x4000, 0, 0, 0xFF0000FF});
        const uint16_t d = uint16_t(3 + 17 * n); const std::vector<Vertex> quad{{0, 0, 0x2000, 0, 0, ~0u}, {128, d, 0x2000, 0, 0, ~0u}, {128, 128, 0x2000, 0, 0, ~0u}, {0, 0, 0x2000, 0, 0, ~0u}, {128, 128, 0x2000, 0, 0, ~0u}, {0, uint16_t(128 - d / 2), 0x2000, 0, 0, ~0u}};
        r.clear(0xFF000000); r.mesh(clutter); r.draw(); r.mesh(quad); r.draw(); for (auto& v : clutter) v.z = 0x3000; r.mesh(clutter); r.draw(); CHECK(r.go());
        auto fb = r.fb(); int holes = 0; for (int x = 6; x < 122; ++x) for (int y = x * d / 128 + 2; y < 120 - d / 2 && y < 124; ++y) holes += fb[y * 128 + x] != 0xFFFFFFFF; CHECK(holes == 0, "%d holes", holes);
    }
    // Depth: the nearer triangle wins in either order; equal depth keeps the first
    const std::vector<Vertex> far{{0, 0, 0x4000, 0, 0, 0xFF0000FF}, {128, 0, 0x4000, 0, 0, 0xFF0000FF}, {0, 128, 0x4000, 0, 0, 0xFF0000FF}}, near{{0, 0, 0x1000, 0, 0, 0xFF00FF00}, {128, 0, 0x1000, 0, 0, 0xFF00FF00}, {0, 128, 0x1000, 0, 0, 0xFF00FF00}};
    for (bool swap : {false, true}) { r.clear(); r.mesh(swap ? near : far); r.draw(); r.mesh(swap ? far : near); r.draw(); CHECK(r.go()); CHECK(r.fb()[20 * 128 + 20] == 0xFF00FF00); }
    // Blending over what is there, and translucent pixels do not hide later ones behind them
    auto glass = near; for (auto& v : glass) v.abgr = 0x8000FF00;
    r.clear(0xFFFF0000); r.mesh(glass); r.draw(); CHECK(r.go()); CHECK(rgb_dist(r.fb()[20 * 128 + 20], 0xFF7F8000) <= 1, "%08X", r.fb()[20 * 128 + 20]);
    r.mesh(far); r.draw(); CHECK(r.go()); CHECK(r.fb()[20 * 128 + 20] == 0xFF0000FF);
    // Instancing: offset, depth offset, tint; tint 31 is exact; a one-entry table is honoured
    auto inst = [](int dx, int dy, int dz, int tr, int tg, int tb) { return uint64_t(tb << 10 | tg << 5 | tr) << 48 | uint64_t(uint16_t(dz)) << 32 | uint64_t(uint16_t(dy)) << 16 | uint16_t(dx); };
    r.clear(); r.mesh({{0, 0, 0x2000, 0, 0, 0xFFFFFFFF}, {20, 0, 0x2000, 0, 0, 0xFFFFFFFF}, {0, 20, 0x2000, 0, 0, 0xFFFFFFFF}});
    r.load({inst(10, 10, 0, 31, 31, 31), inst(60, 10, 0, 31, 0, 0), inst(10, 60, 0, 0, 31, 0), inst(12, 12, -0x800, 0, 0, 31)}, sram::INSTANCES); r.draw(4); CHECK(r.go());
    { auto fb = r.fb(); CHECK(fb[11 * 128 + 11] == 0xFFFFFFFF); CHECK(fb[12 * 128 + 62] == 0xFF0000FF); CHECK(fb[62 * 128 + 12] == 0xFF00FF00); CHECK(fb[14 * 128 + 14] == 0xFFFF0000); CHECK(fb[2 * 128 + 2] == 0xFF000000); }
    r.clear(); r.draw(1 | DRAW_USE_TABLE); CHECK(r.go()); CHECK(r.fb()[2 * 128 + 2] == 0xFF000000 && r.fb()[12 * 128 + 12] == 0xFFFFFFFF);
}

// Pictures, bit for bit. The checksums were recorded from the first rasterizer, which
// computed every span in one clock with combinational dividers; the plane-equation one must match it
// exactly. So must the highlight instruction and the ray tracer, which have since been split into steps. BWGF_RECORD=1 prints the checksums instead of checking them.
static void test_exact() {
    static const uint64_t want[] = {
        0xC96E8CC1AAFE5521ULL, 0xB6D4954E31F774E3ULL, 0x374285797DD8A4A7ULL, 0x6DC9FFCA56BE6B40ULL,
        0xDF964622EE4A5239ULL, 0x5C35F6EDCAC8E48BULL, 0xEEEA58EF4F23B7BBULL, 0x6BB8721D6DA375B2ULL,
        0xC8A178110661EC35ULL, 0x97D623562C7AE14AULL, 0x676F50BA8F4FA79FULL, 0x9223AF76474148ABULL,
        0x30E4D130D5FEC9AAULL, 0x583531018E4C1371ULL, 0x5A7018E6E3E4C8E2ULL, 0xE248AFF2D5E06288ULL,
        0xB684F10B8220538EULL, 0x672899F9B1DBD246ULL, 0xCFA43D3D24A0BAE1ULL, 0x125606DD4CC743B2ULL,
        0x4DC72666BD15F54DULL, 0x1F896E901DAC65AFULL, 0x963E1CFDB7D9520EULL, 0xAFFAD698B4D30803ULL,
        0x3F43E31C6102A6ECULL, 0xDFD3CA12AA3BA03EULL, 0x3E621512716C436BULL};
    std::mt19937 rng(20261231);
    std::vector<uint64_t> got;
    Rig r;
    auto sum = [&] { uint64_t h = 1469598103934665603ULL; for (uint32_t px : r.fb()) { h ^= px; h *= 1099511628211ULL; } got.push_back(h); };
    auto tris = [&](int n, int span) {
        std::vector<Vertex> m;
        for (int i = 0; i < n; ++i) {
            const int cx = int(rng() % 150), cy = int(rng() % 150), kind = int(rng() % 8);
            for (int k = 0; k < 3; ++k) {
                const uint32_t a = (rng() % 3 == 0) ? (rng() & 255) << 24 : 0xFF000000;     // some translucent, a few invisible
                m.push_back({uint16_t(std::clamp(cx + int(rng() % span) - span / 2, 0, 170)), uint16_t(std::clamp(cy + int(rng() % span) - span / 2, 0, 170)),
                             uint16_t(kind == 0 ? rng() % 0x300 : 0x100 + rng() % 0xFE00), uint16_t(rng()), uint16_t(rng()), a | uint32_t(rng() & 0xFFFFFF)});
            }
            if (kind == 1) m[m.size() - 1] = m[m.size() - 2];                               // no area
            if (kind == 2) { m[m.size() - 1].x = uint16_t(m[m.size() - 3].x + 1); m[m.size() - 1].y = uint16_t(m[m.size() - 3].y + 1); }   // a sliver
        }
        return m;
    };
    const char* alpha = "MOV v1, 0xFF000000\n";
    r.shader(std::string(alpha) + "OR v254, v251, v1\nHALT\n", 0);                                               // u
    r.shader(std::string(alpha) + "SHUF v2, v251, v251, 0x8881\nOR v254, v2, v1\nHALT\n", 20);                   // v, under the mip level
    r.shader(std::string(alpha) + "SHUF v2, v251, v251, 0x8881\nSHR v3, v2, zero, 29\nOR v254, v3, v1\nHALT\n", 40);   // the mip level
    r.shader(std::string(alpha) + "OR v254, v252, v1\nHALT\n", 60);                                              // the vertex colour
    for (int scene = 0; scene < 3; ++scene) {
        const auto m = tris(scene == 2 ? 60 : 24, scene == 0 ? 90 : scene == 1 ? 30 : 12);
        r.clear(0xFF102030); r.mesh(m); r.draw(); CHECK(r.go()); sum();
        for (uint64_t pc : {0, 20, 40, 60}) { r.clear(0xFF102030); r.draw(1 | DRAW_CLEAR_AND_SHADE, pc); CHECK(r.go()); sum(); }
        r.draw(1 | DRAW_SHADE, 0); CHECK(r.go()); sum();                                                       // over what is there
    }
    // instances: offsets off every side, depth offsets, tints; then inside a window
    auto inst = [](int dx, int dy, int dz, int tint) { return uint64_t(tint) << 48 | uint64_t(uint16_t(dz)) << 32 | uint64_t(uint16_t(dy)) << 16 | uint16_t(dx); };
    const auto m = tris(10, 50);
    r.clear(0xFF000000); r.mesh(m);
    r.load({inst(-60, -45, 0, 0), inst(70, -20, 0x1000, 0x7C1F), inst(-30, 80, -0x2000, 0x03E0), inst(25, 31, 300, 0x4210), inst(-150, 0, 0, 0), inst(0, 0, -0x7000, 0x7FFF)}, sram::INSTANCES);
    r.draw(6); CHECK(r.go()); sum();
    r.cmd(CmdOpcode::CMD_SET_WINDOW, 0, 0, {uint64_t(61) << 48 | uint64_t(83) << 32 | uint64_t(29) << 16 | 19});
    r.clear(0xFF405060); r.draw(6); r.draw(2 | DRAW_SHADE, 0); CHECK(r.go()); sum();
    r.clear(0xFF405060); r.draw(3 | DRAW_CLEAR_AND_SHADE, 40); CHECK(r.go()); sum();
    // the highlight instruction at three roughnesses, then rays: reflections, the camera's view, shadows under a draw
    r.cmd(CmdOpcode::CMD_SET_WINDOW, 0, 0, {uint64_t(128) << 48 | uint64_t(128) << 32});
    int pc = 80;
    for (int rough : {44, 0, 200}) {
        r.shader(std::string(alpha) + "PBR_GGX v2, v252, v250, " + std::to_string(rough) + "\nOR v254, v2, v1\nHALT\n", pc);
        r.clear(0xFF102030); r.draw(1 | DRAW_CLEAR_AND_SHADE, pc); CHECK(r.go()); sum(); pc += 20;
    }
    auto scene = tris(16, 60); for (auto& v : scene) { v.z = uint16_t(0x0800 + v.z % 0x3800); v.abgr |= 0xFF000000; }
    r.clear(0xFF000000); r.mesh(scene, 0, true); r.trace(3); CHECK(r.go()); sum();
    r.trace(2, TRACE_FROM_CAMERA); CHECK(r.go()); sum();
    r.clear(0xFF000000); r.trace(0); r.draw(); CHECK(r.go()); sum();
    CHECK(r.errors() == 0);
    if (std::getenv("BWGF_RECORD")) { for (uint64_t h : got) std::printf("0x%016llXULL, ", (unsigned long long)h); std::printf("\n"); return; }
    CHECK(got.size() == std::size(want), "%zu pictures", got.size());
    for (size_t i = 0; i < got.size() && i < std::size(want); ++i) CHECK(got[i] == want[i], "picture %zu differs", i);
}

static void test_texture() {
    Rig r;
    std::vector<uint64_t> tex(5440);
    for (uint32_t i = 0; i < 4096; ++i) tex[i] = 0xFF000000 | (i % 64 * 4) | (i / 64 * 4) << 8;       // u in red, v in green
    for (uint32_t i = 4096; i < 5440; ++i) tex[i] = i < 5120 ? 0xFFFF0000 : i < 5376 ? 0xFF00FFFF : 0xFFFF00FF;   // flat colours mark mips 1, 2, 3
    r.load(tex, sram::TEXTURE);
    r.shader("TEX_SAMPLE v254, v251\nHALT\n"); r.shader("MOV v254, v252\nHALT\n", 100);
    auto quad = [](uint16_t size, uint16_t uv, uint16_t z1) { return std::vector<Vertex>{{0, 0, 0x2000, 0, 0, 0xFF123456}, {size, 0, z1, uint16_t(uv << 8), 0, 0xFF123456}, {size, size, z1, uint16_t(uv << 8), uint16_t(uv << 8), 0xFF123456},
                                                                                              {0, 0, 0x2000, 0, 0, 0xFF123456}, {size, size, z1, uint16_t(uv << 8), uint16_t(uv << 8), 0xFF123456}, {0, size, 0x2000, 0, uint16_t(uv << 8), 0xFF123456}}; };
    r.clear(); r.mesh(quad(120, 60, 0x6000)); r.draw(1 | DRAW_CLEAR_AND_SHADE); CHECK(r.go());
    auto fb = r.fb(); int bad = 0;
    for (int y = 2; y < 100; ++y) for (int x = y + 3; x < 118; ++x) {       // first triangle: perspective-correct u across x
        const double s = (x + .5) / 120, iz = (1 - s) / 0x2000 + s / 0x6000, u = 60 * (s / 0x6000) / iz;
        bad += std::fabs((fb[y * 128 + x] & 255) - 4 * std::min(u, 63.0)) > 6;
    }
    CHECK(bad == 0, "%d texels off", bad);
    for (auto [size, uv, want] : {std::tuple{120, 60, 0u}, {30, 60, 0xFFFF0000u}, {15, 60, 0xFF00FFFFu}, {7, 60, 0xFFFF00FFu}}) {
        r.clear(); r.mesh(quad(uint16_t(size), uint16_t(uv), 0x2000)); r.draw(1 | DRAW_SHADE); CHECK(r.go());
        const uint32_t c = r.fb()[size / 2 * 128 + size / 4]; CHECK(want == 0 ? (c & 0xFF0000) == 0 : c == want, "quad %d px: %08X", size, c);
    }
    r.clear(); r.mesh(quad(120, 60, 0x2000)); r.draw(1 | DRAW_SHADE, 100); CHECK(r.go()); CHECK(r.fb()[30 * 128 + 60] == 0xFF123456);       // second shader, other entry point
    CHECK(r.errors() == 0);
}

// ------------------------------------------------------------------------------------------------
static std::vector<Vertex> soup(std::mt19937& rng, int n, int extent = 128, int zlo = 0x0800, int zspan = 0x3800) {
    std::vector<Vertex> v;
    for (int i = 0; i < n; ++i) { const int cx = int(rng() % extent), cy = int(rng() % extent), cz = zlo + int(rng() % zspan); const uint32_t c = 0xFF000000 | uint32_t(rng() & 0xFFFFFF);
        for (int k = 0; k < 3; ++k) v.push_back({uint16_t(std::clamp(cx + int(rng() % 41) - 20, 0, extent)), uint16_t(std::clamp(cy + int(rng() % 41) - 20, 0, extent)), uint16_t(cz + rng() % 0x800), 0, 0, c}); }
    return v;
}
struct RefHit { bool hit; double t; uint32_t color; V3 n; int tri; };
static RefHit ref_trace(const std::vector<Vertex>& v, V3 o, V3 d, int skip) {
    RefHit best{false, 1e300, 0, {}, -1};
    for (size_t i = 0; i + 2 < v.size(); i += 3) {
        if (int(i / 3) == skip) continue;
        V3 a{double(v[i].x), double(v[i].y), double(v[i].z)}, b{double(v[i+1].x), double(v[i+1].y), double(v[i+1].z)}, c{double(v[i+2].x), double(v[i+2].y), double(v[i+2].z)};
        V3 e1 = sub(b, a), e2 = sub(c, a), p = cross(d, e2); const double det = dot(e1, p); if (det == 0) continue;
        V3 t = sub(o, a), q = cross(t, e1); const double u = dot(t, p) / det, w = dot(d, q) / det, s = dot(e2, q) / det;
        if (u >= 0 && w >= 0 && u + w <= 1 && s > 0 && s < best.t) best = {true, s, v[i].abgr, cross(e1, e2), int(i / 3)};
    }
    return best;
}
static void test_raytrace() {
    std::mt19937 rng(11);
    const auto scene = soup(rng, 60);
    Rig a, b;
    a.mesh(scene, 0, false); a.trace(1); b.mesh(scene, 0, true); b.trace(1); CHECK(a.go(200'000'000)); CHECK(b.go());
    const auto fa = a.fb(), fb = b.fb();
    CHECK(fa == fb, "BVH and brute force disagree");
    CHECK(b.rd(MmioReg::PERF_CYCLES) * 3 < a.rd(MmioReg::PERF_CYCLES), "BVH %u vs brute %u cycles", b.rd(MmioReg::PERF_CYCLES), a.rd(MmioReg::PERF_CYCLES));
    auto primary = [](int x, int y) { return std::pair<V3, V3>{{double(x), double(y), 20480}, {double((x - 64) >> 2), double((y - 76) >> 2), -16384}}; };
    int bad = 0, hits = 0;
    for (int y = 0; y < 128; ++y) for (int x = 0; x < 128; ++x) { auto [o, d] = primary(x, y); auto h = ref_trace(scene, o, d, -1); hits += h.hit; bad += rgb_dist(fa[y * 128 + x], h.hit ? h.color : 0xFF6E381C) > 1; }
    CHECK(bad == 0, "%d primary rays wrong", bad); CHECK(hits > 4000);
    // Reflections: follow each path in double precision. Rounding the hit point can flip a grazing hit, so allow a few.
    Rig c; const auto small = soup(rng, 14); c.mesh(small, 0, true); c.trace(3); CHECK(c.go());
    const auto fc = c.fb(); const auto order = BWGFGPUAdapter::build_sah_bvh(small).ordered_verts; bad = 0; int bounced = 0;
    for (int y = 0; y < 128; ++y) for (int x = 0; x < 128; ++x) {
        auto [o, d] = primary(x, y); double acc[3] = {}, w = 1; int skip = -1;
        for (int k = 0; k < 3; ++k) {
            auto h = ref_trace(order, o, d, skip); const uint32_t col = h.hit ? h.color : 0xFF6E381C;
            if (!h.hit || k == 2) { for (int q = 0; q < 3; ++q) acc[q] += w * (col >> 8 * q & 255); break; }
            const double cs = std::fabs(dot(d, h.n)) / len(d) / len(h.n), slot = std::min(15.0, std::floor(cs * cs * 16)), f = .25 + .75 * std::pow(1 - std::sqrt((slot + .5) / 16), 5);
            for (int q = 0; q < 3; ++q) acc[q] += w * (1 - f) * (col >> 8 * q & 255);
            w *= f; const double m = 2 * dot(d, h.n) / dot(h.n, h.n); for (int q = 0; q < 3; ++q) { o[q] += d[q] * h.t; d[q] -= m * h.n[q]; } skip = h.tri; ++bounced;
        }
        bad += rgb_dist(fc[y * 128 + x], uint32_t(acc[0]) | uint32_t(acc[1]) << 8 | uint32_t(acc[2]) << 16) > 4;
    }
    CHECK(bounced > 1000); CHECK(bad < bounced / 50, "%d of %d reflected paths differ", bad, bounced);
    // Shadow counts against the model
    c.trace(0); CHECK(c.go()); static const int L[4][2] = {{-14, -18}, {-6, -10}, {9, -13}, {15, -7}}; bad = 0; int dark = 0;
    for (int i = 0; i < 60; ++i) { const int x = int(rng() % 128), y = int(rng() % 128); uint32_t want = 0; for (auto& l : L) want += ref_trace(order, {double(x), double(y), 20480}, {double(l[0]), double(l[1]), -16384}, -1).hit; dark += want > 0; bad += uint32_t(c.peek(sram::SHADOW + y * 128 + x, 1)[0]) != want; }
    CHECK(bad == 0, "%d shadow counts wrong", bad); CHECK(dark > 5);
    // Reflections off a convex solid only ever see the sky, edges and corners included
    const std::vector<Vertex> gem = {{64,64,0x1800,0,0,0xFF000000}, {64,14,0x2400,0,0,0xFF000000}, {114,64,0x2400,0,0,0xFF000000}, {64,64,0x1800,0,0,0xFF000000}, {114,64,0x2400,0,0,0xFF000000}, {64,114,0x2400,0,0,0xFF000000},
                                     {64,64,0x1800,0,0,0xFF000000}, {64,114,0x2400,0,0,0xFF000000}, {14,64,0x2400,0,0,0xFF000000}, {64,64,0x1800,0,0,0xFF000000}, {14,64,0x2400,0,0,0xFF000000}, {64,14,0x2400,0,0,0xFF000000}};
    Rig g; g.mesh(gem, 0, true); g.trace(2, TRACE_FROM_CAMERA); CHECK(g.go()); bad = 0; for (uint32_t p : g.fb()) bad += (p & 0xFF) < 5; CHECK(bad == 0, "%d reflections hit the solid itself", bad);
    // From the camera, the ray-traced picture has the rasterizer's depth order
    g.mesh(scene, 0, true); g.trace(1, TRACE_FROM_CAMERA); CHECK(g.go()); const auto seen = g.fb(); bad = 0;
    for (int y = 0; y < 128; ++y) for (int x = 0; x < 128; ++x) { auto [o, d] = primary(x, y); o[2] = 0; d[2] = -d[2]; auto h = ref_trace(scene, o, d, -1); bad += rgb_dist(seen[y * 128 + x], h.hit ? h.color : 0xFF6E381C) > 1; } CHECK(bad == 0, "%d camera rays wrong", bad);
    // More than 256 triangles: node ids and leaf ranges need their high bits
    Rig e; const auto many = soup(rng, 700); e.mesh(many, 0, true); e.trace(1); CHECK(e.go()); const auto fe = e.fb(); bad = 0;
    for (int i = 0; i < 1500; ++i) { const int x = int(rng() % 128), y = int(rng() % 128); auto [o, d] = primary(x, y); auto h = ref_trace(many, o, d, -1); bad += rgb_dist(fe[y * 128 + x], h.hit ? h.color : 0xFF6E381C) > 1; }
    CHECK(bad == 0, "%d of 1500 rays wrong with 700 triangles", bad);
}

// ------------------------------------------------------------------------------------------------
static void test_windows() {
    std::mt19937 rng(5);
    // One 200x150 frame drawn through 128x128 windows must match a point-by-point model of the whole frame
    GpuSim sim(6, 10); BWGFGPUAdapter gpu(sim.bus<bwgf::gpu::HardwareBus>()); CHECK(gpu.initialize(200, 150));
    std::vector<uint32_t> fb; const auto scene = soup(rng, 30, 150);
    for (auto w : gpu.windows()) { gpu.enqueue_set_window(w); gpu.enqueue_bind_mesh_with_bvh(scene); gpu.enqueue_raytrace_pass(1); }
    CHECK(gpu.windows().size() == 4); auto t = gpu.flush_and_present(fb, 80'000'000); CHECK(t.completed_fence == gpu.last_fence()); CHECK(gpu.take_errors() == 0);
    int bad = 0; for (int y = 0; y < 150; ++y) for (int x = 0; x < 200; ++x) { auto h = ref_trace(scene, {double(x), double(y), 20480}, {double((x - 100) >> 2), double((y - 88) >> 2), -16384}, -1); bad += rgb_dist(fb[y * 200 + x], h.hit ? h.color : 0xFF6E381C) > 1; }
    CHECK(bad == 0, "%d pixels", bad);
    // Raster: the same small scene in a window and in a full target lands on the same pixels
    std::vector<uint32_t> whole, part; const std::vector<Vertex> tri{{70, 60, 0x2000, 0, 0, 0xFF1020F0}, {190, 75, 0x3000, 0, 0, 0xFF20F010}, {90, 140, 0x1000, 0, 0, 0xFFF01020}};
    for (auto w : gpu.windows()) { gpu.enqueue_set_window(w); gpu.enqueue_clear(); gpu.enqueue_bind_mesh(tri); gpu.enqueue_raster_draw(0); } gpu.flush_and_present(whole, 40'000'000);
    for (auto w : gpu.windows(50)) { gpu.enqueue_set_window(w); gpu.enqueue_clear(); gpu.enqueue_bind_mesh(tri); gpu.enqueue_raster_draw(0); } gpu.flush_and_present(part, 40'000'000);
    CHECK(whole == part); CHECK(whole[90 * 200 + 110] != 0xFF000000 && whole[90 * 200 + 140] != 0xFF000000); CHECK(gpu.take_errors() == 0);
    // Without a window this target does not fit on the chip: the draw is refused, not wrapped into other buffers
    gpu.enqueue_full_window(); gpu.enqueue_raster_draw(0); gpu.enqueue_raytrace_pass(1); gpu.flush_and_present(fb); CHECK(gpu.take_errors() == IRQ_TARGET_TOO_LARGE); CHECK(fb == part);
}

static uint8_t tmds_decode(uint16_t s) { uint8_t q = uint8_t(s); if (s >> 9 & 1) q = uint8_t(~q); uint8_t d = q & 1; for (int i = 1; i < 8; ++i) { int b = (q >> i ^ q >> (i - 1)) & 1; if (!(s >> 8 & 1)) b ^= 1; d |= uint8_t(b << i); } return d; }
static void test_display() {
    for (auto [w, h, lat] : {std::tuple{32, 20, 0}, {33, 21, 9}, {64, 16, 11}}) {
        GpuSim sim{uint32_t(lat)}; auto wr = [&](MmioReg r, uint32_t v) { sim.mmio_write(uint32_t(r), v); };
        std::mt19937 rng(3); std::vector<uint32_t> img[2]; const uint64_t base[2] = {0x3000'0000, 0x3100'0000};
        for (int k = 0; k < 2; ++k) { img[k].resize(w * h); for (auto& p : img[k]) p = rng() | 0xFF000000; sim.mem.write(base[k], img[k].data(), img[k].size() * 4); }
        std::vector<std::vector<uint32_t>> frames(1); int balance[3] = {}, worst = 0, hs = 0, lines = 0; bool ctl_ok = true, prev_hs = false;
        sim.on_cycle = [&] {
            auto& t = sim.top; const uint16_t ch[3] = {t.hdmi_tmds_ch0, t.hdmi_tmds_ch1, t.hdmi_tmds_ch2};
            if (t.hdmi_vsync_irq) frames.emplace_back();
            if (t.hdmi_de) { frames.back().push_back(0xFF000000 | tmds_decode(ch[2]) | tmds_decode(ch[1]) << 8 | tmds_decode(ch[0]) << 16); for (int i = 0; i < 3; ++i) { balance[i] += 2 * __builtin_popcount(ch[i]) - 10; worst = std::max(worst, std::abs(balance[i])); } }
            else { static const uint16_t code[4] = {0x354, 0x0AB, 0x154, 0x2AB}; if (frames.size() > 1) ctl_ok &= ch[0] == code[t.hdmi_vsync << 1 | t.hdmi_hsync]; balance[0] = balance[1] = balance[2] = 0; }
            if (t.hdmi_hsync && !prev_hs) ++lines; hs += t.hdmi_hsync; prev_hs = t.hdmi_hsync;
        };
        wr(MmioReg::FB_BASE_LO, uint32_t(base[0])); wr(MmioReg::FB_DIMS, uint32_t(h) << 16 | w); wr(MmioReg::GPU_CTRL, 5);
        const uint32_t frame = uint32_t((w + 16) * (h + 6));
        sim.run(frame * 5 / 2); wr(MmioReg::SCAN_BASE_LO, uint32_t(base[1]));           // flip in the middle of a frame
        sim.run(frame * 3);
        CHECK(frames.size() >= 5); CHECK(frames[0] == img[0], "first frame %dx%d", w, h); CHECK(frames[1] == img[0]); CHECK(frames[2] == img[0], "a flip must not tear"); CHECK(frames[3] == img[1]); CHECK(frames[4] == img[1]);
        CHECK(worst <= 10, "TMDS disparity reached %d", worst); CHECK(ctl_ok); CHECK(hs == lines * 8 || hs > (lines - 1) * 8);
        CHECK(sim.mmio_read(uint32_t(MmioReg::SCAN_UNDERRUN)) == 0); CHECK(sim.mmio_read(uint32_t(MmioReg::FRAME_COUNT)) >= 4); CHECK(sim.mmio_read(uint32_t(MmioReg::IRQ_STATUS)) & IRQ_VBLANK);
        wr(MmioReg::GPU_CTRL, 1); sim.run(3); CHECK(!sim.top.hdmi_de);
    }
    // Memory too slow for the pixel rate: counted, and the picture recovers once it is fast enough again is covered by the per-frame restart
    GpuSim slow(40); slow.mmio_write(uint32_t(MmioReg::FB_BASE_LO), 0x3000'0000); slow.mmio_write(uint32_t(MmioReg::FB_DIMS), 32 << 16 | 96); slow.mmio_write(uint32_t(MmioReg::GPU_CTRL), 5); slow.run(112 * 38 * 3);
    const uint32_t u = slow.mmio_read(uint32_t(MmioReg::SCAN_UNDERRUN)); CHECK(u >= 1 && u <= 4, "%u underruns", u); CHECK(slow.max_outstanding <= 9);
}

static void test_audio() {
    for (uint32_t div : {1u, 3u}) for (bool video : {false, true}) {
        GpuSim sim(8); std::mt19937 rng(9); std::vector<uint32_t> pcm(48); for (auto& s : pcm) s = rng(); sim.mem.write(0x2000'0000, pcm.data(), pcm.size() * 4);
        std::vector<uint32_t> i2s, pkt; uint32_t sh = 0; int n = -1; bool pb = false, pl = false;
        sim.on_cycle = [&] {
            auto& t = sim.top;
            if (t.hdmi_aud_pkt_valid) { pkt.push_back(t.hdmi_aud_pkt_data); }
            if (t.i2s_bclk && !pb) {                              // receivers sample on the rising edge; data trails LRCLK by one bit
                if (n >= 0) { sh = sh << 1 | t.i2s_sdata; if (++n == 32) { i2s.push_back(sh >> 16 | sh << 16); n = 0; } }
                if (pl && !t.i2s_lrclk) n = 0;
                pl = t.i2s_lrclk;
            }
            pb = t.i2s_bclk;
        };
        auto wr = [&](MmioReg r, uint32_t v) { sim.mmio_write(uint32_t(r), v); };
        if (video) { wr(MmioReg::FB_BASE_LO, 0x3000'0000); wr(MmioReg::FB_DIMS, 32 << 16 | 64); wr(MmioReg::GPU_CTRL, 5); }
        wr(MmioReg::AUD_CTRL, 2); wr(MmioReg::AUD_RING_BASE_LO, 0x2000'0000); wr(MmioReg::AUD_RING_SIZE, 32); wr(MmioReg::AUD_RING_TAIL, uint32_t(pcm.size() / 2)); wr(MmioReg::AUD_CTRL, div << 8 | 1);
        sim.run(64 * div * uint32_t(pcm.size() + 6));
        CHECK(sim.mmio_read(uint32_t(MmioReg::AUD_SAMPLE_CNT)) == pcm.size()); CHECK(pkt == pcm, "%zu packets, video %d", pkt.size(), video);
        // The I2S stream starts with silence while the first read is in flight
        auto it = std::search(i2s.begin(), i2s.end(), pcm.begin() + 1, pcm.end()); CHECK(it != i2s.end(), "I2S stream does not contain the samples (div %u)", div);
        CHECK(!(sim.mmio_read(uint32_t(MmioReg::IRQ_STATUS)) & IRQ_AUDIO_UNDERRUN));
    }
}

// ------------------------------------------------------------------------------------------------
static void test_commands() {
    Rig r;
    // Extra payload words are skipped, missing ones and unknown opcodes are reported, and the stream stays in step
    r.cmd(CmdOpcode::CMD_NOP, 0, 0, {1, 2, 3, 4, 5}); CHECK(r.go()); CHECK(r.errors() == 0);
    r.cmd(CmdOpcode::CMD_BIND_MESH, 0, 0, {1}); CHECK(r.go()); CHECK(r.errors() == IRQ_COMMAND_FAULT);
    r.cmd(CmdOpcode(0x77), 0, 0, {9}); CHECK(r.go()); CHECK(r.errors() == IRQ_COMMAND_FAULT);
    r.cmd(CmdOpcode::CMD_BIND_SHADER, 0, 1000, {0, 100}); CHECK(r.go()); CHECK(r.errors() == IRQ_COMMAND_FAULT);
    r.cmd(CmdOpcode::CMD_DDG_DISPATCH, 9, 1); CHECK(r.go()); CHECK(r.errors() == IRQ_COMMAND_FAULT);
    // Interrupt line follows the mask
    r.wr(MmioReg::IRQ_MASK, IRQ_FENCE); CHECK(r.go()); r.sim.tick(); CHECK(r.sim.top.irq_out); r.wr(MmioReg::IRQ_STATUS, IRQ_FENCE); r.sim.tick(); CHECK(!r.sim.top.irq_out);
    // A header published before its payload: the processor waits instead of reading stale words
    const uint64_t a = pack_cmd_header(CmdOpcode::CMD_BIND_TARGET, 2, 0, 0), b = 0x3300'0000, c = 40 << 16 | 40;
    r.sim.mem.write(Rig::RING + (r.tail & 63) * 8, &a, 8); r.wr(MmioReg::RING_TAIL, ++r.tail); r.sim.run(200);
    r.sim.mem.write(Rig::RING + (r.tail & 63) * 8, &b, 8); ++r.tail; r.sim.mem.write(Rig::RING + (r.tail & 63) * 8, &c, 8); r.wr(MmioReg::RING_TAIL, ++r.tail); CHECK(r.go());
    CHECK(r.rd(MmioReg::FB_BASE_LO) == 0x3300'0000); CHECK(r.rd(MmioReg::FB_DIMS) == (40 << 16 | 40)); CHECK(r.errors() == 0);
    // The fence is only signalled once the last pixel is in memory, even when writes are held back
    Rig slow(64, 64, 0, 97); slow.clear(0xFF55AA11, CLEAR_COLOR); CHECK(slow.go(60'000'000, 1)); for (uint32_t p : slow.fb()) if (p != 0xFF55AA11) { CHECK(false, "fence before pixels"); break; }
    // Soft reset in the middle of every kind of work, with reads in flight, then a clean frame
    for (uint32_t when : {30u, 90u, 400u, 1500u, 6000u, 6020u, 6040u, 20000u, 70001u}) {
        Rig x(64, 64, 75); std::mt19937 rng(1); const auto s = soup(rng, 12, 64);
        x.mesh(s, 0, true); x.trace(2); x.shader("TEX_SAMPLE v254, v251\nHALT"); x.draw(1 | DRAW_CLEAR_AND_SHADE);
        for (size_t i = 0; i < x.cmds.size(); ++i) x.sim.mem.write(Rig::RING + i * 8, &x.cmds[i], 8);
        x.wr(MmioReg::RING_TAIL, uint32_t(x.cmds.size())); x.sim.run(when);
        x.reset(); CHECK(x.rd(MmioReg::FENCE_VALUE) == 0); x.cursor = Rig::DATA; x.clear(0xFF010203); x.mesh({{0, 0, 0x1000, 0, 0, 0xFF00FF00}, {64, 0, 0x1000, 0, 0, 0xFF00FF00}, {0, 64, 0x1000, 0, 0, 0xFF00FF00}}); x.draw();
        CHECK(x.go(), "reset at %u", when); auto f = x.fb(); CHECK(f[5 * 64 + 5] == 0xFF00FF00 && f[60 * 64 + 60] == 0xFF010203, "reset at %u: %08X %08X", when, f[5 * 64 + 5], f[60 * 64 + 60]); CHECK(x.errors() == 0);
    }
}

static void test_adapter() {
    GpuSim sim(4, 15); BWGFGPUAdapter gpu(sim.bus<bwgf::gpu::HardwareBus>(), 0x10000000, 0x20000000, 0x25000000, 0x30000000, 16);   // ring far smaller than a batch
    CHECK(gpu.initialize(64, 64)); std::vector<uint32_t> fb;
    for (int frame = 0; frame < 3; ++frame) {
        gpu.enqueue_clear(0xFF200000); gpu.enqueue_bwgsl_shader("MOV v254, v252\nHALT", 0); gpu.enqueue_bwgsl_shader("MOV v254, 0xFF00FFFF\nHALT", 10);   // two programs in one batch
        gpu.enqueue_bind_mesh({{0, 0, 0x1000, 0, 0, 0xFF4080C0}, {30, 0, 0x1000, 0, 0, 0xFF4080C0}, {0, 30, 0x1000, 0, 0, 0xFF4080C0}});
        gpu.enqueue_raster_draw(0, 1, BWGFGPUAdapter::DRAW_SHADE, 0); gpu.enqueue_instanced_draw(0, {{30, 30, 0}}); gpu.enqueue_bind_mesh({{40, 0, 0x1000, 0, 0, ~0u}, {60, 0, 0x1000, 0, 0, ~0u}, {40, 20, 0x1000, 0, 0, ~0u}}); gpu.enqueue_raster_draw(0, 1, BWGFGPUAdapter::DRAW_SHADE, 10);
        auto t = gpu.flush_and_present(fb, 5'000'000); CHECK(t.completed_fence == uint32_t(frame + 1)); CHECK(t.active_shader_cores == 0xFF); CHECK(gpu.take_errors() == 0);
        CHECK(fb[5 * 64 + 5] == 0xFF4080C0); CHECK(fb[35 * 64 + 35] == 0xFF4080C0); CHECK(fb[3 * 64 + 45] == 0xFF00FFFF, "%08X", fb[3 * 64 + 45]); CHECK(fb[60 * 64 + 5] == 0xFF200000);
    }
    CHECK(gpu.initialize(64, 64)); gpu.enqueue_clear(); CHECK(gpu.flush_and_present(fb).completed_fence == 1);         // initialising again must not see old fences
}

static void test_drm() {
    using namespace triados::drm;
    GpuSim sim(5); TriadDrmDevice drm(sim.bus<BusOps>(), 0x1000'0000, 64, 0x100000); CHECK(drm.probe_and_bind(64, 64));
    // Allocator: exhaustion, free, coalesce, reuse
    std::vector<DrmBwgfGemCreate> bo(20); int ok = 0; for (auto& b : bo) { b.size_bytes = 0x10000; ok += drm.ioctl(DrmIoctl::BWGF_GEM_CREATE, &b) == DRM_OK; } CHECK(ok == 15, "%d buffers", ok);
    for (int i : {3, 5, 4}) CHECK(drm.ioctl(DrmIoctl::BWGF_GEM_CLOSE, &bo[i].handle) == DRM_OK);
    DrmBwgfGemCreate big; big.size_bytes = 0x30000; CHECK(drm.ioctl(DrmIoctl::BWGF_GEM_CREATE, &big) == DRM_OK); CHECK(big.dma_paddr == bo[3].dma_paddr);
    CHECK(drm.ioctl(DrmIoctl::BWGF_GEM_CLOSE, &bo[3].handle) == DRM_ENOBUF); uint32_t fbh = drm.primary_fb_handle(); CHECK(drm.ioctl(DrmIoctl::BWGF_GEM_CLOSE, &fbh) == DRM_EBUSY);
    uint8_t byte = 0; CHECK(!drm.gem_write(big.handle, &byte, 1, ~0ULL)); CHECK(!drm.gem_write(big.handle, &byte, 1, 0x30000)); CHECK(drm.gem_write(big.handle, &byte, 1, 0x2FFFF));
    // Render to a back buffer, then flip to it; the batch is longer than the 64-word ring
    std::vector<uint64_t> cmds{pack_cmd_header(CmdOpcode::CMD_BIND_TARGET, 2, 0, 0), bo[0].dma_paddr, 64 << 16 | 64}; for (int i = 0; i < 100; ++i) cmds.push_back(pack_cmd_header(CmdOpcode::CMD_NOP, 0, 0, 0)); cmds.push_back(pack_cmd_header(CmdOpcode::CMD_CLEAR, 0, CLEAR_COLOR, 0xFF00AAFF));
    DrmBwgfSubmit s{cmds.data(), uint32_t(cmds.size()), 0}; CHECK(drm.ioctl(DrmIoctl::BWGF_SUBMIT, &s) == DRM_OK); DrmBwgfWaitFence w{s.out_fence}; CHECK(drm.ioctl(DrmIoctl::BWGF_WAIT_FENCE, &w) == DRM_OK);
    std::vector<uint32_t> px; drm.read_scanout(px); CHECK(px[100] == 0); DrmModePageFlip f{bo[0].handle, 0}; CHECK(drm.ioctl(DrmIoctl::MODE_PAGE_FLIP, &f) == DRM_OK); drm.read_scanout(px); CHECK(px[100] == 0xFF00AAFF);
    DrmModeCrtc crtc{bo[1].handle, 1000, 1000}; CHECK(drm.ioctl(DrmIoctl::MODE_SET_CRTC, &crtc) == DRM_EINVAL);
    const uint64_t junk = pack_cmd_header(CmdOpcode(0x55), 0, 0, 0); s = {&junk, 1, 0}; drm.ioctl(DrmIoctl::BWGF_SUBMIT, &s); w = {s.out_fence}; CHECK(drm.ioctl(DrmIoctl::BWGF_WAIT_FENCE, &w) == DRM_EFAULT); CHECK(drm.last_errors() == IRQ_COMMAND_FAULT);
    DrmBwgfAudioSubmit au{bo[1].handle, 0x10000, 1}; CHECK(drm.ioctl(DrmIoctl::BWGF_AUDIO_SUBMIT, &au) == DRM_EBADAUDIO); CHECK(drm.ioctl(DrmIoctl(0x1234), &au) == DRM_EINVAL);
}

int main(int argc, char** argv) {
    Verilated::commandArgs(argc, argv);
    const std::string filter = argc > 1 ? argv[1] : "";
    const std::pair<const char*, void (*)()> tests[] = {{"assembler", test_assembler}, {"assets", test_assets}, {"commands", test_commands}, {"curvature", test_curvature}, {"tessellation", test_tessellation}, {"shader", test_shader}, {"vector", test_vector_ops}, {"compute", test_compute},
        {"raster", test_raster}, {"exact", test_exact}, {"texture", test_texture}, {"raytrace", test_raytrace}, {"windows", test_windows}, {"display", test_display}, {"audio", test_audio}, {"adapter", test_adapter}, {"drm", test_drm}};
    int ran = 0;
    for (auto& [name, fn] : tests) {
        if (std::string(name).find(filter) == std::string::npos) continue;
        g_test = name; ++ran; const int c0 = g_checks, f0 = g_fails;
        try { fn(); } catch (const std::exception& e) { CHECK(false, "exception: %s", e.what()); }
        std::printf("%-13s %5d checks  %s\n", name, g_checks - c0, g_fails == f0 ? "ok" : "FAILED"); std::fflush(stdout);
    }
    std::printf("%d tests, %d checks, %d failures\n", ran, g_checks, g_fails);
    return (g_fails || !ran) ? 1 : 0;
}
