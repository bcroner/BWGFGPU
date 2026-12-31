// BWGSL on the GPU: each shader is compiled by BWGFGraphics, run on the simulated hardware and on
// BWGFGraphics' reference VM, and the results are compared.
// Usage: Vbwgfgpu_top [substring]   runs the tests whose name contains the substring.
#include <bit>
#include <cmath>
#include <fstream>
#include <random>
#include <sstream>
#include "bwgf/bwgf_gpu_codegen.hpp"
#include "bwgf/bwgf_ref_backend.hpp"
#include "bwgf/bwgsl_compiler.hpp"
#include "rig.hpp"

namespace gc = bwgf::gpu_codegen;
namespace ref = bwgf::ref;
namespace ir = bwgf::ir;
using Vec4 = std::array<float, 4>;

static constexpr uint32_t IN = sram::STORAGE, OUT = 0x28000;

// The reference VM with buffers, a texture and push constants
struct Host final : ref::ShaderHost {
    std::vector<Vec4> in, out;
    std::vector<uint32_t> texels = std::vector<uint32_t>(64 * 64, ~0u), push;
    ref::Register load_buffer(uint32_t slot, uint32_t i) override { const Vec4& v = (slot ? out : in).at(i); return ref::Register::vec(v[0], v[1], v[2], v[3]); }
    void store_buffer(uint32_t slot, uint32_t i, const ref::Register& r) override { (slot ? out : in).at(i) = {r.f(0), r.f(1), r.f(2), r.f(3)}; }
    uint32_t push_constant(uint32_t i) override { return push.at(i); }
    ref::Vec4f sample_texel(uint32_t, float u, float v) override {
        const float x = u * 64 - 0.5f, y = v * 64 - 0.5f, fx = x - std::floor(x), fy = y - std::floor(y);
        const int x0 = int(std::floor(x)), y0 = int(std::floor(y)); Vec4 s{};
        for (int k = 0; k < 4; ++k) { const uint32_t t = texels[size_t((y0 + k / 2) & 63) * 64 + size_t((x0 + k % 2) & 63)]; const float w = (k % 2 ? fx : 1 - fx) * (k / 2 ? fy : 1 - fy); for (int c = 0; c < 4; ++c) s[c] += w * float(t >> 8 * c & 255) / 255; }
        return {s[0], s[1], s[2], s[3]};
    }
};

static ir::Module compile(const std::string& src) { return bwgf::compiler::Compiler().compile(src); }
static std::string file(const std::string& name) { std::ifstream f(std::string(BWGSL_SHADER_DIR) + "/" + name); std::ostringstream s; s << f.rdbuf(); CHECK(f.good(), "%s", name.c_str()); return s.str(); }
static uint64_t word(float lo, float hi) { return uint64_t(uint32_t(gc::to_fixed(hi))) << 32 | uint32_t(gc::to_fixed(lo)); }
static void bind(Rig& r, const gc::Program& p) { r.cmd(CmdOpcode::CMD_BIND_SHADER, 0, 0, {r.put(p.code.data(), p.code.size() * 8), p.code.size()}); }
static void dispatch(Rig& r, uint64_t x, uint64_t y = 1, uint64_t z = 1) { r.cmd(CmdOpcode::CMD_DISPATCH_COMPUTE, 0, 0, {z << 32 | y << 16 | x}); }
static void load_vectors(Rig& r, const std::vector<Vec4>& v, uint32_t at) { std::vector<uint64_t> w; for (auto& e : v) { w.push_back(word(e[0], e[1])); w.push_back(word(e[2], e[3])); } r.load(w, at); }
static std::vector<Vec4> read_vectors(Rig& r, uint32_t at, uint32_t n) {
    std::vector<Vec4> out; auto w = r.peek(at, n * 2);
    for (uint32_t i = 0; i < n; ++i) out.push_back({gc::from_fixed(int32_t(w[i * 2])), gc::from_fixed(int32_t(w[i * 2] >> 32)), gc::from_fixed(int32_t(w[i * 2 + 1])), gc::from_fixed(int32_t(w[i * 2 + 1] >> 32))});
    return out;
}

// Runs `body`, which returns a vec4 from a and b (vec4) and i (u32), once per pair of inputs.
// absolute and relative bound the difference between the two machines.
static void compare(const std::string& body, const std::vector<Vec4>& pairs, double absolute, double relative = 0, const std::string& helpers = "") {
    static Rig r(64, 64, 3, 0);
    const uint32_t n = uint32_t(pairs.size() / 2);
    const auto mod = compile(helpers + "\nfn f(a: vec4, b: vec4, i: u32) -> vec4 {" + body + "}\n"
                             "@compute fn main(i: u32) { buffer_store(1, i, f(buffer_load(0, i * 2), buffer_load(0, i * 2 + 1), i)); }");
    const auto& fn = mod.functions.at(0);
    const auto prog = gc::compile(fn, {{{0, IN}, {1, OUT}}});
    Host host; host.out.resize(n);
    for (Vec4 v : pairs) { for (float& c : v) c = gc::from_fixed(gc::to_fixed(c)); host.in.push_back(v); }      // both start from the same numbers
    for (uint32_t i = 0; i < n; ++i) { const ref::Register id = ref::Register::word(i); ref::ShaderVM().run(fn, {&id, 1}, {}, host); }
    load_vectors(r, pairs, IN); bind(r, prog); dispatch(r, n);
    CHECK(r.go(), "%s", body.c_str()); CHECK(r.errors() == 0, "%s", body.c_str());
    const auto got = read_vectors(r, OUT, n);
    for (uint32_t i = 0; i < n; ++i) for (int c = 0; c < 4; ++c) {
        const double want = std::clamp<double>(host.out[i][c], -32768, 32767.99999), err = std::fabs(got[i][c] - want);
        if (!(err <= absolute + relative * std::fabs(want))) {
            const auto &a = host.in[i * 2], &b = host.in[i * 2 + 1];
            CHECK(false, "%s\n       lane %d: %.6f, expected %.6f; a = (%g, %g, %g, %g), b = (%g, %g, %g, %g)", body.c_str(), c, got[i][c], want, a[0], a[1], a[2], a[3], b[0], b[1], b[2], b[3]); return;
        }
    }
    CHECK(true);
}

static std::vector<Vec4> randoms(float lo, float hi, uint32_t pairs = 12, uint32_t seed = 1) {
    std::mt19937 rng(seed); std::uniform_real_distribution<float> d(lo, hi); std::vector<Vec4> v(pairs * 2);
    for (auto& e : v) for (float& c : e) c = d(rng);
    return v;
}
static const double LSB = 1.0 / 65536, F32 = 1.2e-7;   // the GPU's resolution, and the VM's
// Constants are rounded to the GPU's resolution too, so x * c is off by up to |x| * LSB / 2; the bounds below allow for that.

static void test_arithmetic() {
    const auto s = randoms(-20, 20);
    compare("return a + b;", s, LSB); compare("return a - b * 2.0;", s, 2 * LSB); compare("return a * b;", s, LSB, F32); compare("return -a;", s, 0);
    compare("return a / b;", s, 2 * LSB); compare("return a / vec4(0.0);", s, 0); compare("return a % b;", s, 2 * LSB); compare("return fma(a, b, a);", s, 2 * LSB);
    compare("return vec4(a.x * b.y, a.wz, 1);", s, LSB, F32); compare("return a.wzyx + b.xxzz;", s, LSB);
    compare("var v = a; v.y = b.x; v.zw = b.yw; v[0] += 1.0; return v;", s, LSB); compare("return vec4(a.xy, b.x, b.w);", s, 0); compare("return vec4(1.0, a.xyz);", s, 0);
    compare("return vec4(dot(a.xy, b.xy), dot(a.xyz, b.xyz), dot(a, b), 0);", s, 5 * LSB); compare("return vec4(cross(a.xyz, b.xyz), 0);", s, 4 * LSB);
}

static void test_integers() {
    const auto s = randoms(-40, 40);
    compare("let x = i32(a.x); let y = i32(b.x); return vec4(f32(x + y), f32(x * y), f32(x / y), f32(x % y));", s, 0);
    compare("let x = i32(a.x); return vec4(f32(x >> 2), f32(x << 3), f32(-x), f32(abs(x)));", s, 0);
    compare("let x = u32(a.x); let y = u32(b.y); return vec4(f32(x & y), f32(x | y), f32(x ^ y), f32((x + 9) / (y + 2)));", s, 0);
    compare("let x = i32(a.x); let y = i32(b.x); return vec4(f32(min(x, y)), f32(max(x, y)), f32(clamp(x, -5, 5)), f32(sign(x)));", s, 0);
    compare("let big = 4000000000 - i; let small = i + 5; return vec4(f32(big > small), f32(min(big, small)), f32(big / 1000000), f32(big % 1000));", s, 0);
    compare("return vec4(f32(i), f32(u32(-3.5)), f32(i32(-3.5)), f32(bool(i & 1)));", s, 0);
    compare("return vec4(f32(i * 100000), f32(1000000 - i32(i)), 0, 0);", s, 1);           // whole numbers beyond the format stop at 32767
}

static void test_logic() {
    auto s = randoms(-2, 2, 24); for (size_t i = 0; i < s.size(); i += 4) s[i + 1] = s[i];     // some equal pairs
    compare("return vec4(f32(a.x < b.x), f32(a.x <= b.x), f32(a.x == b.x), f32(a.x != b.x));", s, 0);
    compare("return vec4(f32(a.x > b.x && a.y > b.y), f32(a.x > b.x || a.y > b.y), f32(!(a.x >= b.x)), f32(true));", s, 0);
    compare("return select(a, b, a.x < b.x);", s, 0); compare("let same = (a.x < 0.0) == (b.x < 0.0); return vec4(select(1.0, 2.0, same));", s, 0);
    compare("if a.x > 1.0 { return vec4(1); } else if a.x > 0.0 { return vec4(2); } return vec4(3);", s, 0);
    compare("var t = vec4(0); for (var k = 0; k < 10; k += 1) { if k == i32(i % 7) { continue; } if k > 7 { break; } t += a * f32(k); } return t;", s, 40 * LSB);
    compare("var n = i + 6; var steps = 0; while n != 1 { if n % 2 == 0 { n = n / 2; } else { n = 3 * n + 1; } steps += 1; } return vec4(f32(steps));", s, 0);
    compare("var t = 0.0; for (var y = 0; y < 3; y += 1) { let row = f32(y) * a.x; for (var x = 0; x < 3; x += 1) { t += row + f32(x) * b.x; } } return vec4(t);", s, 30 * LSB);
}

static void test_math() {
    const auto s = randoms(-20, 20), p = randoms(0.01f, 12, 12, 2), u = randoms(-0.999f, 0.999f, 12, 3);
    compare("return vec4(floor(a.x), ceil(a.y), fract(a.z), round(a.w));", s, LSB); compare("return round(vec4(0.5, 1.5, -0.5, -2.5));", s, 0); compare("return abs(a) + sign(b);", s, LSB);
    compare("return min(a, b) + max(a, b) * 2.0 - clamp(a, -1.0, 1.0);", s, 4 * LSB); compare("return saturate(a) + step(a, b);", s, LSB);
    compare("return mix(a, b, 0.3);", s, 0.001); compare("return smoothstep(-5.0, 9.0, a);", s, 5 * LSB);
    compare("return sqrt(a);", p, 1.5 * LSB); compare("return inverse_sqrt(a);", p, 3 * LSB, 1e-3);
    compare("return exp2(a * 0.7);", s, 3 * LSB, 20 * 0.7 * LSB / 2); compare("return log2(a);", p, 3 * LSB, 1e-5); compare("return exp(a * 0.4);", s, 4 * LSB, 2e-4); compare("return log(a);", p, 4 * LSB, 2e-5);
    compare("return pow(a, vec4(2.5));", p, 4 * LSB, 2e-4); compare("return pow(max(a, vec4(0.0)), vec4(48.0)) * 0.5;", u, 1e-3);
    compare("return sin(a);", s, 4e-4); compare("return cos(a);", s, 4e-4); compare("return vec4(sin(a.x * 30.0));", s, 4e-3); compare("return tan(a * 0.05);", s, 1.5e-3, 1e-3);
    compare("return atan(a);", s, 8e-5); compare("return atan2(a, b);", s, 8e-5); compare("return asin(a);", u, 1.5e-3); compare("return acos(a);", u, 1.5e-3);
    compare("return atan2(vec4(0, 0, 1, -1), vec4(1, -1, 0, 0));", s, 6e-5);
}

static void test_vectors() {
    for (float scale : {0.01f, 1.0f, 150.0f, 9000.0f}) {        // plain fixed-point squares would underflow at one end and overflow at the other
        const auto s = randoms(-scale, scale); const double rel = scale < 0.1f ? 8e-3 : 1e-4;
        compare("return vec4(normalize(a.xyz), 0);", s, 5 * LSB + rel); compare("return normalize(a);", s, 5 * LSB + rel); compare("return vec4(normalize(a.xy), 0, 0);", s, 5 * LSB + rel);
        compare("return vec4(length(a.xy), length(a.xyz), length(a), distance(a.xyz, b.xyz));", s, 4 * LSB, 1e-4);
    }
    const auto s = randoms(-3, 3);
    compare("return normalize(vec4(0.0));", s, 0); compare("return vec4(reflect(a.xyz, normalize(b.xyz)), 0);", s, 1e-3);
    compare("let m = mat3(a.xyz, b.xyz, a.yzw); return vec4(m * b.xyz, m[1].z);", s, 6 * LSB); compare("let m = mat4(a, b, a.wzyx, b.yxwz); return m * (transpose(m) * a);", s, 3e-3);
    compare("let m = mat4(a, b, a.wzyx, b.yxwz); return (m * m)[2] + transpose(m)[1];", s, 1e-3); compare("let m = transpose(mat3(a.xyz, b.xyz, a.yzw)); return vec4(m[0] + m[1] + m[2], 1) * 0.5;", s, 6 * LSB);
    compare("var r = Ray(a.xyz, normalize(b.xyz)); r.o += r.d * 2.0; return vec4(at(r, 1.5), 1);", s, 1e-3, 0,
            "struct Ray { o: vec3; d: vec3; }; fn at(r: Ray, t: f32) -> vec3 { return r.o + r.d * t; }");
}

static void test_dispatch() {
    // The example compute shader over a grid whose rows are not a multiple of eight, with a push constant
    Rig r(64, 64, 5, 10);
    const auto mod = compile(file("fill_gradient.bwgsl"));
    r.load({21}, sram::PUSH_CONSTANTS); r.load(std::vector<uint64_t>(21 * 6 * 2, ~0ULL), OUT);
    bind(r, gc::compile(mod.functions.at(0), {{{0, OUT}}})); dispatch(r, 21, 6); CHECK(r.go()); CHECK(r.errors() == 0);
    const auto got = read_vectors(r, OUT, 21 * 6);
    for (uint32_t y = 0; y < 6; ++y) for (uint32_t x = 0; x < 21; ++x) CHECK((got[y * 21 + x] == Vec4{float(x), float(y), float((x ^ y) & 1), 1.0f}), "%u, %u", x, y);
}

static void draw_and_compare(const std::string& src, double tolerance, const char* name) {
    Rig r(128, 128, 4, 5);
    Host host; std::mt19937 rng(5);
    for (uint32_t y = 0; y < 64; ++y) for (uint32_t x = 0; x < 64; ++x) host.texels[y * 64 + x] = 0xFF000000 | ((x / 8 + y / 8) % 2 ? 0xE0A040 : 0x3060C0) + (rng() & 0x0F0F0F);
    host.push = {uint32_t(gc::to_fixed(0.25f)), 3};
    r.load(std::vector<uint64_t>(host.texels.begin(), host.texels.end()), sram::TEXTURE); r.load({host.push[0], host.push[1]}, sram::PUSH_CONSTANTS);
    const auto mod = compile(src); const auto& fn = mod.functions.at(0);
    bind(r, gc::compile(fn));
    const uint32_t tint = 0xFFC0E0FF; auto v = [&](uint16_t x, uint16_t y) { return Vertex{x, y, 0x2000, uint16_t(x * 128), uint16_t(y * 128), tint}; };   // 64 texels across 128 pixels, Q8.8
    r.clear(0xFF000000); r.mesh({v(0, 0), v(128, 0), v(128, 128), v(0, 0), v(128, 128), v(0, 128)});
    r.cmd(CmdOpcode::CMD_DRAW_RASTER, 0, 0, {0, 1 | DRAW_SHADE}); CHECK(r.go(), "%s", name); CHECK(r.errors() == 0, "%s", name);
    const auto fb = r.fb(); uint32_t off = 0, worst = 0;
    for (uint32_t y = 0; y < 128; ++y) for (uint32_t x = 0; x < 128; ++x) {
        std::vector<ref::Register> in(fn.input_slots); uint32_t scalar = 0; bool mesh = false;
        for (const auto& p : fn.params) {
            const float px = float(x) + 0.5f, py = float(y) + 0.5f;
            if (p.name == "uv") in[p.reg] = ref::Register::vec(px / 128, py / 128);
            else if (p.name == "pixel") in[p.reg] = ref::Register::vec(px, py);
            else if (p.name == "color") in[p.reg] = ref::Register::vec(1.0f, 0xE0 / 255.0f, 0xC0 / 255.0f, 1.0f);
            else if (p.type == ir::DataType::U32 && !mesh) mesh = true;
            else { const uint32_t raw = host.push.at(scalar++); in[p.reg] = p.type == ir::DataType::F32 ? ref::Register::scalar(gc::from_fixed(int32_t(raw))) : ref::Register::word(raw); }
        }
        ref::Register out; ref::ShaderVM().run(fn, in, {&out, 1}, host);
        uint32_t want = 0; for (int c = 0; c < 4; ++c) want |= uint32_t(std::clamp(out.f(size_t(c)), 0.0f, 1.0f) * 255 + 0.5f) << 8 * c;
        uint32_t d = 0; for (int c = 0; c < 3; ++c) d = std::max<uint32_t>(d, uint32_t(std::abs(int(want >> 8 * c & 255) - int(fb[y * 128 + x] >> 8 * c & 255))));
        worst = std::max(worst, d); off += d > tolerance;
    }
    CHECK(off == 0, "%s: %u pixels differ by more than %g; worst %u of 255", name, off, tolerance, worst);
    bwgf::sim::write_ppm(std::string("bwgsl_") + name + ".ppm", fb, 128, 128);
}

static void test_fragments() {
    draw_and_compare("@fragment fn m(uv: vec2) -> vec4 { return vec4(uv, 0.5, 1); }", 1, "uv");
    draw_and_compare("@fragment fn m(pixel: vec2, color: vec4) -> vec3 { return color.rgb * fract(pixel / 32.0).x; }", 1, "pixel_color");
    draw_and_compare("@fragment fn m(uv: vec2, mesh: u32, gain: f32, n: u32) -> vec4 { return vec4(vec3(gain * f32(n % 4) * uv.x), 1); }", 1, "push");
    draw_and_compare("@fragment fn m(uv: vec2) -> vec4 { return bdb_decode_texel(0, uv); }", 3, "texture");
    draw_and_compare(file("textured_glow.bwgsl"), 3, "glow");
}

static void test_limits() {
    auto refuse = [](const std::string& src, const std::string& text, gc::Options o = {}) {
        std::string msg; try { gc::compile(compile(src).functions.at(0), o); } catch (const std::runtime_error& e) { msg = e.what(); }
        CHECK(msg.find(text) != std::string::npos, "'%s' for %s", msg.c_str(), src.c_str());
    };
    refuse("@fragment fn m(v: ddg_vertex) -> vec4 { return vec4(v.normal, 1); }", "composite parameter");
    refuse("@fragment fn m() -> vec4 { return vec4(camera_position(), 1); }", "camera");
    refuse("@fragment fn m(uv: vec2) -> vec4 { return vec4(uv.x * 40000.0); }", "between -32768 and 32768");
    refuse("@fragment fn m() -> vec4 { return buffer_load(4, 0); }", "slot 4");
    refuse("@compute fn m(x: u32) { buffer_store(x, 0, vec4(1)); }", "not a constant");
    refuse("@ddg_eval fn m(v: ddg_vertex) -> vec4 { return vec4(1); }", "runs @fragment and @compute");
    std::string many = "@fragment fn m(uv: vec2) -> f32 { var t = uv.x; "; for (int i = 0; i < 300; ++i) many += "t = t * uv.y + sin(t); "; refuse(many + "return t; }", "holds 1024");
    std::string wide = "@fragment fn m(uv: vec2) -> f32 { "; for (int i = 0; i < 240; ++i) wide += "let v" + std::to_string(i) + " = uv.x + " + std::to_string(i) + ".0; "; wide += "return v0"; for (int i = 1; i < 240; ++i) wide += " + v" + std::to_string(i); refuse(wide + "; }", "registers at once");
}

int main(int argc, char** argv) {
    Verilated::commandArgs(argc, argv);
    const std::string filter = argc > 1 ? argv[1] : "";
    const std::pair<const char*, void (*)()> tests[] = {{"arithmetic", test_arithmetic}, {"integers", test_integers}, {"logic", test_logic}, {"math", test_math}, {"vectors", test_vectors}, {"dispatch", test_dispatch}, {"fragments", test_fragments}, {"limits", test_limits}};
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
