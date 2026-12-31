#pragma once
// Standalone C++20 Hardware Backend Adapter for BWGFGPU 
// Drop-in header for bcroner/BWGFGraphics & bcroner/BriansGameEngine

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <limits>
#include <map>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace bwgf::gpu {

// -----------------------------------------------------------------------------
// 1. Hardware MMIO Register Map (Base Aperture: 0x4000_0000)
// -----------------------------------------------------------------------------
constexpr uint64_t DEFAULT_MMIO_BASE = 0x4000'0000ULL;
constexpr uint32_t GPU_ID_SIGNATURE  = 0x4257'4701U; // "BWG\x01"

enum class MmioReg : uint32_t {
    GPU_ID        = 0x000, GPU_STATUS    = 0x004, GPU_CTRL      = 0x008,
    IRQ_STATUS    = 0x00C, IRQ_MASK      = 0x010, RING_BASE_LO  = 0x020,
    RING_BASE_HI  = 0x024, RING_SIZE     = 0x028, RING_HEAD     = 0x02C,
    RING_TAIL     = 0x030, FENCE_VALUE   = 0x040, FB_BASE_LO    = 0x050,
    FB_BASE_HI    = 0x054, FB_DIMS       = 0x058, IGDC_SRC_LO   = 0x060,
    IGDC_SRC_HI   = 0x064, IGDC_DST_SRAM = 0x068, IGDC_LEN_CTRL = 0x06C,
    PERF_CYCLES   = 0x070, PERF_RAYS     = 0x074, SHADER_OUT_LO = 0x078,
    ACTIVE_CORES  = 0x07C, DDG_OUT_TRIS  = 0x09C, SCAN_BASE_LO  = 0x0A0,
    SCAN_BASE_HI  = 0x0A4, SCAN_DIMS     = 0x0A8, FRAME_COUNT   = 0x0AC,
    MAX_TARGET_PX = 0x0B4
};

// -----------------------------------------------------------------------------
// 2. Command Ring Packet & 64-bit bwgf_ir Instruction Encoding
// -----------------------------------------------------------------------------
enum class CmdOpcode : uint8_t {
    CMD_NOP          = 0x00, CMD_FENCE        = 0x01, CMD_IGDC_DECODE  = 0x02,
    CMD_BIND_SHADER  = 0x03, CMD_BIND_MESH    = 0x04, CMD_DDG_DISPATCH = 0x05,
    CMD_DRAW_RASTER  = 0x06, CMD_TRACE_RAYS   = 0x07, CMD_RUN_SHADER   = 0x08,
    CMD_SET_WINDOW   = 0x09, CMD_CLEAR        = 0x0A, CMD_BIND_TARGET  = 0x0B,
    CMD_DISPATCH_COMPUTE = 0x0C
};

enum class IrOpcode : uint8_t {
    IR_NOP         = 0x00, IR_MOV         = 0x01, IR_FADD        = 0x02,
    IR_FSUB        = 0x03, IR_FMUL        = 0x04, IR_FFMA        = 0x05,
    IR_DOT3        = 0x08, IR_DDG_GAUSS_K = 0x24, IR_DDG_MEAN_H  = 0x25,
    IR_L1_LD4      = 0x40, IR_L1_ST4      = 0x41, IR_TEX_SAMPLE  = 0x43, IR_REFL_BLEND = 0x44, IR_PBR_GGX = 0x45, IR_CMP_LT      = 0x50,
    IR_SEL         = 0x51, IR_JMP         = 0x52, IR_BR_NZ       = 0x53,
    IR_SHUF = 0x09, IR_PACK = 0x0A, IR_UNPACK = 0x0B, IR_FMIN = 0x0C, IR_FMAX = 0x0D, IR_DIV = 0x0E, IR_SQRT = 0x0F,
    IR_IMUL = 0x10, IR_AND = 0x11, IR_OR = 0x12, IR_XOR = 0x13, IR_SHL = 0x14, IR_SHR = 0x15, IR_SAR = 0x16, IR_LOG2 = 0x17, IR_EXP2 = 0x18,
    IR_L1_ATOMIC_ADD = 0x46, IR_BARRIER = 0x54, IR_CMP_EQ = 0x56, IR_BR_Z = 0x57,
    IR_EMIT        = 0x55, IR_HALT        = 0x5F
};

constexpr uint8_t REG_POS_OR_RAY_ORG  = 250;
constexpr uint8_t REG_RAY_DIR_OR_NORM = 251;
constexpr uint8_t REG_UV_OR_BARY      = 252;
constexpr uint8_t REG_DDG_CURVATURE   = 253;
constexpr uint8_t REG_FRAG_OR_PAYLOAD = 254;
constexpr uint8_t REG_ZERO_SINK       = 255;

constexpr uint64_t pack_cmd(CmdOpcode op, uint8_t payload_words, uint16_t flags, uint32_t imm32) {
    return (static_cast<uint64_t>(op) << 56) |
           (static_cast<uint64_t>(payload_words) << 48) |
           (static_cast<uint64_t>(flags) << 32) |
           static_cast<uint64_t>(imm32);
}

constexpr uint64_t encode_ir(IrOpcode op, uint8_t dst, uint8_t src0, uint8_t src1, uint32_t src2_or_imm) {
    return (static_cast<uint64_t>(op) << 56) |
           (static_cast<uint64_t>(dst) << 48) |
           (static_cast<uint64_t>(src0) << 40) |
           (static_cast<uint64_t>(src1) << 32) |
           static_cast<uint64_t>(src2_or_imm);
}

// -----------------------------------------------------------------------------
// 3. Inline .bwgsl -> bwgf_ir Hardware Bytecode Assembler
// -----------------------------------------------------------------------------
namespace detail {

inline uint8_t parse_reg(const std::string& tok) {
    static const std::unordered_map<std::string, uint8_t> aliases = {
        {"gl_Position",   REG_POS_OR_RAY_ORG},  {"RayOrigin",    REG_POS_OR_RAY_ORG},
        {"RayDir",        REG_RAY_DIR_OR_NORM}, {"Normal",       REG_RAY_DIR_OR_NORM},
        {"UV",            REG_UV_OR_BARY},      {"Barycentrics", REG_UV_OR_BARY},
        {"DDG_Curvature", REG_DDG_CURVATURE},   {"FragColor",    REG_FRAG_OR_PAYLOAD},
        {"RayPayload",    REG_FRAG_OR_PAYLOAD}, {"zero",         REG_ZERO_SINK}
    };
    if (auto it = aliases.find(tok); it != aliases.end()) return it->second;
    if (tok.size() >= 2 && (tok[0] == 'v' || tok[0] == 'V')) {
        size_t used = 0;
        const int idx = std::isdigit(static_cast<unsigned char>(tok[1])) ? std::stoi(tok.substr(1), &used) : -1;
        if (used + 1 == tok.size() && idx <= 255) return static_cast<uint8_t>(idx);
    }
    throw std::runtime_error("unknown register '" + tok + "'");
}

// Integers (decimal or 0x hex, optional sign) are used as they are; a decimal point or an f
// suffix makes a Q16.16 constant.
inline uint32_t parse_imm32(const std::string& tok) {
    size_t used = 0;
    const bool hex = tok.find("0x") != std::string::npos || tok.find("0X") != std::string::npos;
    if (!hex && (tok.find('.') != std::string::npos || tok.back() == 'f' || tok.back() == 'F')) {
        const double q = std::round(std::stod(tok, &used) * 65536.0);
        if (used + ((tok.back() == 'f' || tok.back() == 'F') ? 1 : 0) != tok.size()) throw std::runtime_error("bad number '" + tok + "'");
        if (q < -2147483648.0 || q > 2147483647.0) throw std::runtime_error("'" + tok + "' does not fit in Q16.16");
        return static_cast<uint32_t>(static_cast<int32_t>(q));
    }
    const long long v = std::stoll(tok, &used, 0);
    if (used != tok.size()) throw std::runtime_error("bad number '" + tok + "'");
    if (v < -2147483648LL || v > 4294967295LL) throw std::runtime_error("'" + tok + "' does not fit in 32 bits");
    return static_cast<uint32_t>(v);
}

inline std::vector<std::string> tokenize(const std::string& raw) {
    std::string clean = raw;
    for (const char* cmt : {"//", ";", "#"}) {
        if (auto p = clean.find(cmt); p != std::string::npos) clean = clean.substr(0, p);
    }
    for (char& c : clean) if (c == ',' || c == '(' || c == ')') c = ' ';
    std::istringstream iss(clean);
    std::vector<std::string> out;
    for (std::string w; iss >> w;) out.push_back(std::move(w));
    return out;
}

} // namespace detail

// One instruction per line, "OP dst, src..., imm"; labels end with ':'; ';', '#' and '//' start
// comments. Throws std::runtime_error with the line number on any mistake.
inline std::vector<uint64_t> assemble_bwgsl(const std::string& source) {
    struct Line { std::vector<std::string> tok; uint32_t number; };
    // Operand kinds: d/a/b/c = register into dst/src0/src1/imm, i = optional immediate, m = register or
    // immediate (MOV), l = label or relative offset
    struct Form { IrOpcode op; const char* args; uint32_t default_imm; };
    static const std::unordered_map<std::string, Form> forms = {
        {"NOP", {IrOpcode::IR_NOP, "", 0}},           {"MOV", {IrOpcode::IR_MOV, "dm", 0}},
        {"FADD", {IrOpcode::IR_FADD, "dab", 0}},      {"FSUB", {IrOpcode::IR_FSUB, "dab", 0}},
        {"FMUL", {IrOpcode::IR_FMUL, "dab", 0}},      {"FFMA", {IrOpcode::IR_FFMA, "dabc", 0}},
        {"DOT3", {IrOpcode::IR_DOT3, "dab", 0}},      {"DDG_GAUSS_K", {IrOpcode::IR_DDG_GAUSS_K, "da", 0}},
        {"DDG_MEAN_H", {IrOpcode::IR_DDG_MEAN_H, "da", 0}}, {"L1_LD4", {IrOpcode::IR_L1_LD4, "dai", 0}},
        {"L1_ST4", {IrOpcode::IR_L1_ST4, "abi", 0}},  {"TEX_SAMPLE", {IrOpcode::IR_TEX_SAMPLE, "dai", 0}},
        {"REFL_BLEND", {IrOpcode::IR_REFL_BLEND, "dabi", 0x18000}}, {"PBR_GGX", {IrOpcode::IR_PBR_GGX, "dabi", 48}},
        {"CMP_LT", {IrOpcode::IR_CMP_LT, "dab", 0}},  {"SEL", {IrOpcode::IR_SEL, "dabc", 0}},
        // Lane shuffles, packing and per-lane math. DOT2/DOT4 are DOT3 with another width; the three divides share an opcode
        {"DOT2", {IrOpcode::IR_DOT3, "dab", 2}},      {"DOT4", {IrOpcode::IR_DOT3, "dab", 4}},
        {"SHUF", {IrOpcode::IR_SHUF, "dabi", 0x3210}}, {"PACK", {IrOpcode::IR_PACK, "da", 0}}, {"UNPACK", {IrOpcode::IR_UNPACK, "da", 0}},
        {"FMIN", {IrOpcode::IR_FMIN, "dab", 0}},      {"FMAX", {IrOpcode::IR_FMAX, "dab", 0}},
        {"FDIV", {IrOpcode::IR_DIV, "dab", 0}},       {"IDIV", {IrOpcode::IR_DIV, "dab", 1}}, {"UDIV", {IrOpcode::IR_DIV, "dab", 2}},
        {"SQRT", {IrOpcode::IR_SQRT, "da", 0}},       {"LOG2", {IrOpcode::IR_LOG2, "da", 0}}, {"EXP2", {IrOpcode::IR_EXP2, "da", 0}},
        {"IMUL", {IrOpcode::IR_IMUL, "dab", 0}},      {"AND", {IrOpcode::IR_AND, "dab", 0}}, {"OR", {IrOpcode::IR_OR, "dab", 0}}, {"XOR", {IrOpcode::IR_XOR, "dab", 0}},
        {"SHL", {IrOpcode::IR_SHL, "dabi", 0}},       {"SHR", {IrOpcode::IR_SHR, "dabi", 0}}, {"SAR", {IrOpcode::IR_SAR, "dabi", 0}},
        {"ATOMIC_ADD", {IrOpcode::IR_L1_ATOMIC_ADD, "dabi", 0}}, {"ATOM_ADD", {IrOpcode::IR_L1_ATOMIC_ADD, "dabi", 0}},
        {"BARRIER", {IrOpcode::IR_BARRIER, "", 0}},   {"CMP_EQ", {IrOpcode::IR_CMP_EQ, "dab", 0}}, {"BR_Z", {IrOpcode::IR_BR_Z, "la", 0}},
        {"JMP", {IrOpcode::IR_JMP, "l", 0}},          {"BR_NZ", {IrOpcode::IR_BR_NZ, "la", 0}},
        {"EMIT", {IrOpcode::IR_EMIT, "", 0}},         {"HALT", {IrOpcode::IR_HALT, "", 0}}
    };
    std::istringstream lines(source);
    std::vector<Line> parsed;
    std::unordered_map<std::string, uint32_t> labels;
    uint32_t number = 0;
    auto fail = [](uint32_t n, const std::string& why) -> void { throw std::runtime_error("line " + std::to_string(n) + ": " + why); };

    for (std::string text; std::getline(lines, text);) {
        ++number;
        auto toks = detail::tokenize(text);
        if (toks.empty()) continue;
        if (toks[0].back() == ':') {
            const std::string name = toks[0].substr(0, toks[0].size() - 1);
            if (!labels.emplace(name, static_cast<uint32_t>(parsed.size())).second) fail(number, "label '" + name + "' is defined twice");
            toks.erase(toks.begin());
        }
        if (!toks.empty()) parsed.push_back({std::move(toks), number});
    }
    if (parsed.size() > 1024) throw std::runtime_error("program has " + std::to_string(parsed.size()) + " instructions; the instruction cache holds 1024");

    std::vector<uint64_t> code;
    code.reserve(parsed.size());
    for (uint32_t pc = 0; pc < parsed.size(); ++pc) {
        const auto& t = parsed[pc].tok;
        const auto it = forms.find(t[0]);
        if (it == forms.end()) fail(parsed[pc].number, "unknown instruction '" + t[0] + "'");
        const Form& f = it->second;
        const size_t max_args = std::strlen(f.args), min_args = max_args - (std::strchr(f.args, 'i') ? 1 : 0);
        if (t.size() - 1 < min_args || t.size() - 1 > max_args)
            fail(parsed[pc].number, t[0] + " takes " + std::to_string(min_args) + (min_args != max_args ? " or " + std::to_string(max_args) : "") + " operands");
        uint8_t dst = 0, s0 = 0, s1 = 0;
        uint32_t imm = f.default_imm;
        try {
            for (size_t k = 1; k < t.size(); ++k) switch (f.args[k - 1]) {
                case 'd': dst = detail::parse_reg(t[k]); break;
                case 'a': s0  = detail::parse_reg(t[k]); break;
                case 'b': s1  = detail::parse_reg(t[k]); break;
                case 'c': imm = detail::parse_reg(t[k]); break;
                case 'i': imm = detail::parse_imm32(t[k]); break;
                case 'm':
                    if (std::isalpha(static_cast<unsigned char>(t[k][0]))) s0 = detail::parse_reg(t[k]);
                    else { s1 = 1; imm = detail::parse_imm32(t[k]); }
                    break;
                case 'l':
                    if (auto lb = labels.find(t[k]); lb != labels.end()) imm = static_cast<uint32_t>(int32_t(lb->second) - int32_t(pc + 1));
                    else if (std::isalpha(static_cast<unsigned char>(t[k][0])) || t[k][0] == '_') throw std::runtime_error("unknown label '" + t[k] + "'");
                    else imm = detail::parse_imm32(t[k]);
                    break;
                default: break;
            }
        } catch (const std::invalid_argument&) { fail(parsed[pc].number, "bad operand");
        } catch (const std::out_of_range&)     { fail(parsed[pc].number, "number out of range");
        } catch (const std::runtime_error& e)  { fail(parsed[pc].number, e.what()); }
        code.push_back(encode_ir(f.op, dst, s0, s1, imm));
    }
    return code;
}

enum class BackendType : uint8_t { OpenGL = 0, BWGFGPU = 1 };
struct HardwareBus {
    std::function<void(uint32_t, uint32_t)> mmio_write;
    std::function<uint32_t(uint32_t)> mmio_read;
    std::function<void(uint64_t, const void*, size_t)> dma_write;
    std::function<void(uint64_t, void*, size_t)> dma_read;
    std::function<void(uint32_t)> advance_clock;
};
struct RenderTelemetry {
    uint32_t completed_fence{0}, core_cycles{0}, rays_intersected{0}, shader_reg254_q16{0};
    uint8_t active_shader_cores{0};
};


// L1 scratchpad layout, 64-bit word addresses (docs/PROGRAMMING.md has the full map)
namespace sram {
constexpr uint32_t VBO = 0x00000, TESSELLATED = 0x00800, GAUSS_K = 0x04000, MEAN_H = 0x06000, INSTANCES = 0x08000, TEXTURE = 0x0C000,
                   BVH = 0x10000, ROP_COLOR = 0x14000, REFLECTION = 0x18000, SHADOW = 0x1C000, DEPTH = 0x20000, PUSH_CONSTANTS = 0x24000, STORAGE = 0x24100,
                   DDG_VERTS = 0x32000, DDG_HALFEDGES = 0x34000, WORDS = 0x40000;
}

// -----------------------------------------------------------------------------
// 4. Half-edge tables for the curvature engine
// -----------------------------------------------------------------------------
struct HalfEdgeMesh {
    std::vector<uint64_t> vertices;    // {first half-edge, z, y, x}, positions in signed Q8.8
    std::vector<uint64_t> halfedges;   // {corner, twin, origin}
};

// Builds the tables from a triangle mesh (the same inputs as BwgfManifold::from_triangle_mesh).
// scale multiplies every position before it is rounded to Q8.8; mean curvature then comes back
// divided by scale. Throws if the mesh is not an oriented manifold or does not fit the hardware.
inline HalfEdgeMesh build_halfedge_mesh(const std::vector<std::array<float, 3>>& pos, const std::vector<std::array<uint32_t, 3>>& faces, float scale = 1.0f) {
    constexpr uint32_t NONE = 0xFFFF;
    const uint32_t nv = static_cast<uint32_t>(pos.size()), nh = static_cast<uint32_t>(faces.size() * 3);
    if (nv > 8192) throw std::runtime_error("curvature mesh has more than 8192 vertices");
    if (nh > sram::WORDS - sram::DDG_HALFEDGES) throw std::runtime_error("curvature mesh has more than 16384 faces");

    std::vector<uint32_t> origin(nh), twin(nh, NONE), first(nv, NONE), corners(nv, 0);
    std::map<std::pair<uint32_t, uint32_t>, uint32_t> edges;
    for (uint32_t h = 0; h < nh; ++h) {
        const auto& f = faces[h / 3];
        const uint32_t a = f[h % 3], b = f[(h + 1) % 3];
        if (a >= nv || b >= nv) throw std::runtime_error("face refers to a missing vertex");
        if (a == b) throw std::runtime_error("face repeats a vertex");
        origin[h] = a; ++corners[a]; if (first[a] == NONE) first[a] = h;
        if (!edges.emplace(std::make_pair(a, b), h).second) throw std::runtime_error("mesh is not an oriented manifold: two faces use one edge in the same direction");
    }
    for (const auto& [e, h] : edges) if (auto it = edges.find({e.second, e.first}); it != edges.end()) twin[h] = it->second;
    for (uint32_t h = 0; h < nh; ++h) if (twin[h] == NONE) first[origin[h]] = h;    // boundary fans start at the open edge

    HalfEdgeMesh m;
    for (uint32_t v = 0; v < nv; ++v) {
        uint64_t w = uint64_t(first[v]) << 48;
        for (int k = 0; k < 3; ++k) {
            const float q = std::round(pos[v][k] * scale * 256.0f);
            if (!(q >= -32768.0f && q <= 32767.0f)) throw std::runtime_error("position does not fit in Q8.8; use a smaller scale");
            w |= uint64_t(uint16_t(int16_t(q))) << (16 * k);
        }
        m.vertices.push_back(w);
        uint32_t seen = 0, h = first[v];                                             // one fan must reach every corner
        while (h != NONE && seen <= corners[v]) { ++seen; h = twin[h % 3 == 0 ? h + 2 : h - 1]; if (h == first[v]) break; }
        if (seen != corners[v]) throw std::runtime_error("vertex " + std::to_string(v) + " joins separate fans (non-manifold)");
        if (seen > 255) throw std::runtime_error("vertex " + std::to_string(v) + " has more than 255 faces");
    }
    for (uint32_t h = 0; h < nh; ++h) m.halfedges.push_back((uint64_t(h % 3) << 32) | (uint64_t(twin[h]) << 16) | origin[h]);
    return m;
}

// Tagged run-length form of a word stream, or nothing if it would not be smaller or cannot be
// expressed (a lone word whose top byte is 0x01 has no literal form).
inline std::optional<std::vector<uint64_t>> compress_rle(const std::vector<uint64_t>& w) {
    std::vector<uint64_t> out;
    for (size_t i = 0; i < w.size();) {
        size_t n = 1;
        while (i + n < w.size() && w[i + n] == w[i] && n < 0xFFFF) ++n;
        if (n >= 2 && (w[i] >> 40) == 0) { out.push_back((0x01ULL << 56) | (uint64_t(n) << 40) | w[i]); i += n; }
        else { if ((w[i] >> 56) == 0x01) return std::nullopt; out.push_back(w[i]); ++i; }
    }
    if (out.size() >= w.size()) return std::nullopt;
    return out;
}

// -----------------------------------------------------------------------------
// 5. Render adapter
// -----------------------------------------------------------------------------
class BWGFGPUAdapter {
public:
    enum DrawFlags : uint32_t { DRAW_PLAIN = 0, DRAW_CLEAR_AND_SHADE = 1u << 16, DRAW_SHADE = 1u << 17 };
    enum DdgMode : uint16_t { DDG_GAUSS = 0, DDG_MEAN = 1, DDG_TESSELLATE = 2, DDG_GAUSS_MEAN = 3 };
    enum ClearMask : uint16_t { CLEAR_DEPTH = 1, CLEAR_COLOR = 2, CLEAR_LIGHTING = 4, CLEAR_ALL = 7 };
    struct Vertex { uint16_t x, y, z; uint16_t u, v; uint32_t abgr; };
    struct Window { uint16_t x, y, w, h; };
    struct InstanceDesc { int16_t dx{0}, dy{0}, dz{0}; uint8_t r5{31}, g5{31}, b5{31}; };
    struct SahBvhBuildResult {
        std::vector<Vertex>   ordered_verts;
        std::vector<uint64_t> bvh_nodes;   // 2 words per node
    };

    explicit BWGFGPUAdapter(HardwareBus bus, uint64_t ring=0x10000000ULL, uint64_t asset=0x20000000ULL, uint64_t shd=0x25000000ULL, uint64_t fb=0x30000000ULL, uint32_t rwords=256)
        : bus_(std::move(bus)), ring_(ring), asset_base_(asset), asset_cur_(asset), shd_base_(shd), shd_cur_(shd), fb_(fb), rwords_(rwords) {
        if (rwords_ < 4 || (rwords_ & (rwords_ - 1)) != 0) throw std::invalid_argument("ring size must be a power of two, at least 4");
    }

    bool initialize(uint16_t w, uint16_t h) {
        if (!bus_.mmio_read || !bus_.mmio_write || !bus_.dma_write || read_mmio(MmioReg::GPU_ID) != GPU_ID_SIGNATURE) return false;
        w_=w; h_=h; tail_=0; fence_=1; asset_cur_=asset_base_; shd_cur_=shd_base_; cmd_.clear();
        write_mmio(MmioReg::GPU_CTRL, 2); write_mmio(MmioReg::RING_BASE_LO, uint32_t(ring_)); write_mmio(MmioReg::RING_BASE_HI, uint32_t(ring_>>32));
        write_mmio(MmioReg::RING_SIZE, rwords_); write_mmio(MmioReg::FB_BASE_LO, uint32_t(fb_)); write_mmio(MmioReg::FB_BASE_HI, uint32_t(fb_>>32));
        write_mmio(MmioReg::FB_DIMS, (uint32_t(h)<<16)|w); write_mmio(MmioReg::IRQ_STATUS, 0xFFFFFFFFu); write_mmio(MmioReg::IRQ_MASK, 0x27); write_mmio(MmioReg::GPU_CTRL, 1);
        return true;
    }

    // ---- Assets ----
    // Copies words to L1 at a byte offset; run-length encoded when that is smaller.
    uint64_t enqueue_igdc_asset(const std::vector<uint64_t>& wds, uint32_t dst_off) {
        if (dst_off % 8 != 0 || uint64_t(dst_off) / 8 + wds.size() > sram::WORDS) throw std::runtime_error("asset does not fit in L1 SRAM");
        const auto packed = compress_rle(wds);
        const auto& src_words = packed ? *packed : wds;
        const uint64_t src = upload(src_words.data(), src_words.size() * 8);
        push(CmdOpcode::CMD_IGDC_DECODE, packed ? 1 : 0, 0, {src, (uint64_t(dst_off) << 32) | uint32_t(src_words.size() * 8)});
        return src;
    }
    // Loads a BriansDB IGDC v2 archive. The hardware reads "stored" archives; decompress others with igdc::decompress first.
    uint64_t enqueue_igdc_archive(const std::vector<uint8_t>& bytes, uint32_t dst_off) {
        if (bytes.size() < 23 || std::memcmp(bytes.data(), "IGDC\x02", 5) != 0) throw std::runtime_error("not an IGDC v2 archive");
        if (!(bytes[22] & 1)) throw std::runtime_error("IGDC archive has a coded payload: decompress it in software first");
        const uint64_t src = upload(bytes.data(), bytes.size());
        push(CmdOpcode::CMD_IGDC_DECODE, 2, 0, {src, (uint64_t(dst_off) << 32) | uint32_t(bytes.size())});
        return src;
    }

    // ---- Shaders ----
    bool enqueue_bwgsl_shader(const std::string& src, uint16_t slot=0) {
        auto ir = assemble_bwgsl(src); if (ir.empty()) return false;
        if (slot + ir.size() > 1024) throw std::runtime_error("shader does not fit in the instruction cache at this slot");
        bus_.dma_write(shd_cur_, ir.data(), ir.size()*8);
        push(CmdOpcode::CMD_BIND_SHADER, 0, slot, {shd_cur_, ir.size()});
        shd_cur_ += (ir.size()*8+63ULL)&~63ULL;
        return true;
    }
    // Instructions already compiled, for example by `bwgslc --target=bwgfgpu`
    void enqueue_shader_code(const std::vector<uint64_t>& code, uint16_t slot = 0) {
        if (code.empty() || slot + code.size() > 1024) throw std::runtime_error("shader does not fit in the instruction cache at this slot");
        bus_.dma_write(shd_cur_, code.data(), code.size() * 8);
        push(CmdOpcode::CMD_BIND_SHADER, 0, slot, {shd_cur_, code.size()});
        shd_cur_ += (code.size() * 8 + 63ULL) & ~63ULL;
    }
    // Runs the program at pc once per point of an x * y * z grid. v250 = {0, z, y, x} as integers.
    void enqueue_compute(uint16_t x, uint16_t y = 1, uint16_t z = 1, uint16_t pc = 0) {
        push(CmdOpcode::CMD_DISPATCH_COMPUTE, 0, pc, {uint64_t(z) << 32 | uint64_t(y) << 16 | x});
    }
    // 32-bit words that compiled BWGSL reads with push_u32, push_i32 and push_f32 (Q16.16 for push_f32)
    void enqueue_push_constants(const std::vector<uint32_t>& words) {
        enqueue_igdc_asset(std::vector<uint64_t>(words.begin(), words.end()), sram::PUSH_CONSTANTS * 8);
    }
    void enqueue_shader_wavefronts(uint16_t pc=0, uint8_t cnt=8) { push(CmdOpcode::CMD_RUN_SHADER, cnt&0xF, pc); }

    // ---- Geometry ----
    // Curvature per vertex: K at sram::GAUSS_K + v, H at sram::MEAN_H + v (Q16.16), read by DDG_GAUSS_K / DDG_MEAN_H
    void enqueue_ddg_curvature(const HalfEdgeMesh& m, DdgMode mode = DDG_GAUSS_MEAN) {
        if (mode == DDG_TESSELLATE) throw std::invalid_argument("use enqueue_ddg_tessellate");
        enqueue_igdc_asset(m.vertices, sram::DDG_VERTS * 8);
        enqueue_igdc_asset(m.halfedges, sram::DDG_HALFEDGES * 8);
        push(CmdOpcode::CMD_DDG_DISPATCH, mode, uint32_t(m.vertices.size()), {sram::DDG_VERTS, sram::DDG_HALFEDGES});
    }
    // Tessellates the bound mesh and binds the result. The output count is only known to the
    // hardware, so it is taken from there unless refined_tri_count says otherwise.
    void enqueue_ddg_tessellate(uint32_t coarse_tri_count, uint32_t refined_vbo_byte_offset = 0x04000, uint32_t refined_tri_count = 0) {
        push(CmdOpcode::CMD_DDG_DISPATCH, DDG_TESSELLATE, coarse_tri_count, {refined_vbo_byte_offset >> 3});
        push(CmdOpcode::CMD_BIND_MESH, refined_tri_count ? 0 : 1, 0, {refined_vbo_byte_offset >> 3, refined_tri_count});
    }

    static SahBvhBuildResult build_sah_bvh(const std::vector<Vertex>& verts, uint32_t max_leaf_tris = 2) {
        struct TriInfo { uint32_t idx; uint16_t lo[3], hi[3]; float c[3]; };
        struct Box {
            uint16_t lo[3]{0xFFFF, 0xFFFF, 0xFFFF}, hi[3]{0, 0, 0};
            void grow(const TriInfo& t) { for (int k = 0; k < 3; ++k) { lo[k] = std::min(lo[k], t.lo[k]); hi[k] = std::max(hi[k], t.hi[k]); } }
            float area() const {
                const float d[3] = {float(hi[0] - lo[0]) + 1.0f, float(hi[1] - lo[1]) + 1.0f, float(hi[2] - lo[2]) + 1.0f};
                return 2.0f * (d[0] * d[1] + d[1] * d[2] + d[2] * d[0]);
            }
        };
        constexpr uint32_t MAX_NODES = 8192, MAX_TRIS = 0x7FFF;
        SahBvhBuildResult res;
        const uint32_t ntris = static_cast<uint32_t>(verts.size() / 3);
        if (ntris == 0) return res;
        if (ntris > MAX_TRIS) throw std::runtime_error("too many triangles for one BVH");
        if (max_leaf_tris == 0) max_leaf_tris = 1;

        std::vector<TriInfo> tris(ntris);
        for (uint32_t i = 0; i < ntris; ++i) {
            const Vertex *v = &verts[i * 3];
            const uint16_t p[3][3] = {{v[0].x, v[0].y, v[0].z}, {v[1].x, v[1].y, v[1].z}, {v[2].x, v[2].y, v[2].z}};
            tris[i].idx = i;
            for (int k = 0; k < 3; ++k) {
                tris[i].lo[k] = std::min({p[0][k], p[1][k], p[2][k]}); tris[i].hi[k] = std::max({p[0][k], p[1][k], p[2][k]});
                tris[i].c[k] = (float(p[0][k]) + p[1][k] + p[2][k]) / 3.0f;
            }
        }
        auto put_node = [&](size_t id, const Box& b, uint32_t left, uint32_t right, bool leaf) {
            res.bvh_nodes[id * 2] = (uint64_t(left >> 8) << 56) | (uint64_t(right >> 7) << 48) | (uint64_t(b.lo[2]) << 32) | (uint64_t(b.lo[1]) << 16) | b.lo[0];
            res.bvh_nodes[id * 2 + 1] = (uint64_t(left & 0xFF) << 56) | (uint64_t((leaf ? 0x80 : 0) | (right & 0x7F)) << 48) |
                                        (uint64_t(b.hi[2]) << 32) | (uint64_t(b.hi[1]) << 16) | b.hi[0];
        };
        auto sort_axis = [&](uint32_t b, uint32_t e, int axis) {
            std::stable_sort(tris.begin() + b, tris.begin() + e, [axis](const TriInfo& p, const TriInfo& q) { return p.c[axis] < q.c[axis]; });
        };
        std::vector<uint32_t> order;
        auto build = [&](auto& self, uint32_t begin, uint32_t end, uint32_t depth) -> uint32_t {
            Box box;
            for (uint32_t i = begin; i < end; ++i) box.grow(tris[i]);
            const uint32_t id = static_cast<uint32_t>(res.bvh_nodes.size() / 2), count = end - begin;
            res.bvh_nodes.resize(res.bvh_nodes.size() + 2);
            if (count <= max_leaf_tris || depth >= 28 || id + 2 * count >= MAX_NODES) {   // 28: the hardware stack holds 32
                put_node(id, box, static_cast<uint32_t>(order.size()), count, true);
                for (uint32_t i = begin; i < end; ++i) order.push_back(tris[i].idx);
                return id;
            }
            float best = std::numeric_limits<float>::max();
            int best_axis = 0;
            uint32_t best_mid = begin + count / 2;
            std::vector<float> right_area(count);
            for (int axis = 0; axis < 3; ++axis) {
                sort_axis(begin, end, axis);
                Box r, l;
                for (uint32_t i = end - 1; i > begin; --i) { r.grow(tris[i]); right_area[i - begin] = r.area(); }
                for (uint32_t mid = begin + 1; mid < end; ++mid) {
                    l.grow(tris[mid - 1]);
                    const float cost = l.area() * float(mid - begin) + right_area[mid - begin] * float(end - mid);
                    if (cost < best) { best = cost; best_axis = axis; best_mid = mid; }
                }
            }
            sort_axis(begin, end, best_axis);
            const uint32_t l = self(self, begin, best_mid, depth + 1), r = self(self, best_mid, end, depth + 1);
            put_node(id, box, l, r, false);
            return id;
        };
        build(build, 0, ntris, 0);
        res.ordered_verts.reserve(ntris * 3);
        for (uint32_t t : order) for (int k = 0; k < 3; ++k) res.ordered_verts.push_back(verts[t * 3 + k]);
        return res;
    }

    void enqueue_bind_mesh_with_bvh(const std::vector<Vertex>& verts, uint32_t sram_byte_offset = 0) {
        const SahBvhBuildResult bvh = build_sah_bvh(verts);
        if (!bvh.bvh_nodes.empty()) enqueue_igdc_asset(bvh.bvh_nodes, sram::BVH * 8);
        bind_vertices(bvh.ordered_verts, sram_byte_offset);
    }
    // Also drops any earlier BVH, which would not describe this mesh: rays then test every triangle.
    void enqueue_bind_mesh(const std::vector<Vertex>& verts, uint32_t sram_byte_offset = 0) {
        enqueue_igdc_asset({0, 0}, sram::BVH * 8);
        bind_vertices(verts, sram_byte_offset);
    }

    // ---- Passes ----
    void enqueue_clear(uint32_t abgr = 0xFF000000u, uint16_t mask = CLEAR_ALL) { push(CmdOpcode::CMD_CLEAR, mask, abgr); }
    void enqueue_instanced_draw(uint32_t verts, const std::vector<InstanceDesc>& instances, uint32_t flags = DRAW_PLAIN) {
        if (instances.empty()) return;
        if (instances.size() > sram::TEXTURE - sram::INSTANCES) throw std::runtime_error("too many instances for one draw");
        std::vector<uint64_t> words;
        for (const auto& ins : instances) {
            uint16_t tint = (uint16_t(ins.b5 & 0x1F) << 10) | (uint16_t(ins.g5 & 0x1F) << 5) | uint16_t(ins.r5 & 0x1F);
            words.push_back((uint64_t(tint) << 48) | (uint64_t(uint16_t(ins.dz)) << 32) | (uint64_t(uint16_t(ins.dy)) << 16) | uint16_t(ins.dx));
        }
        enqueue_igdc_asset(words, sram::INSTANCES * 8);
        push(CmdOpcode::CMD_DRAW_RASTER, 0, 0, {verts, instances.size() | flags | (1u << 18)});
    }
    // verts = 0 draws the whole bound mesh. With inst > 1 the transforms already in the instance table apply.
    void enqueue_raster_draw(uint32_t verts, uint32_t inst=1, uint32_t flags = DRAW_PLAIN, uint16_t shader_pc = 0) {
        push(CmdOpcode::CMD_DRAW_RASTER, 0, 0, {(uint64_t(shader_pc) << 32) | verts, (inst & 0xFFFF) | flags});
    }
    // bounces = 0: shadow mask; 1: primary rays; 2 and up: that many path segments.
    // Colour rays look from the floor plane toward the viewer (what a reflection needs) unless from_camera is set.
    void enqueue_raytrace_pass(uint32_t bounces=2, bool from_camera=false) {
        push(CmdOpcode::CMD_TRACE_RAYS, from_camera ? 1 : 0, 0, {(uint64_t(win_.h ? win_.h : h_)<<16)|(win_.w ? win_.w : w_), bounces});
    }

    // ---- Large targets ----
    // The on-chip buffers hold 16384 pixels. For a larger target, draw the scene once per window.
    void enqueue_set_window(const Window& w) { win_ = w; push(CmdOpcode::CMD_SET_WINDOW, 0, 0, {(uint64_t(w.h) << 48) | (uint64_t(w.w) << 32) | (uint64_t(w.y) << 16) | w.x}); }
    void enqueue_full_window() { enqueue_set_window({0, 0, 0, 0}); }
    std::vector<Window> windows(uint16_t size = 128) const {
        std::vector<Window> out;
        for (uint32_t y = 0; y < h_; y += size) for (uint32_t x = 0; x < w_; x += size)
            out.push_back({uint16_t(x), uint16_t(y), uint16_t(std::min<uint32_t>(size, w_ - x)), uint16_t(std::min<uint32_t>(size, h_ - y))});
        return out;
    }

    // Submits everything queued, waits for it and reads the framebuffer back. On a timeout
    // completed_fence is lower than last_fence().
    RenderTelemetry flush_and_present(std::vector<uint32_t>& rgba, uint32_t timeout=2000000) {
        const uint32_t fid = fence_++; push(CmdOpcode::CMD_FENCE, 0, fid);
        uint32_t spent = 0;
        auto step = [&] { if (bus_.advance_clock) bus_.advance_clock(64); spent += 64; return spent < timeout; };
        bool alive = true;
        for (uint64_t w : cmd_) {
            while (alive && tail_ - read_mmio(MmioReg::RING_HEAD) >= rwords_) { write_mmio(MmioReg::RING_TAIL, tail_); alive = step(); }
            if (!alive) break;
            bus_.dma_write(ring_ + uint64_t(tail_&(rwords_-1))*8ULL, &w, 8); tail_++;
        }
        cmd_.clear(); write_mmio(MmioReg::RING_TAIL, tail_);
        while (alive && int32_t(read_mmio(MmioReg::FENCE_VALUE) - fid) < 0) alive = step();
        if (alive) { asset_cur_ = asset_base_; shd_cur_ = shd_base_; }     // everything uploaded for this batch has been read
        rgba.resize(size_t(w_)*h_); if (bus_.dma_read) bus_.dma_read(fb_, rgba.data(), rgba.size()*4);
        return {read_mmio(MmioReg::FENCE_VALUE), read_mmio(MmioReg::PERF_CYCLES), read_mmio(MmioReg::PERF_RAYS), read_mmio(MmioReg::SHADER_OUT_LO), uint8_t(read_mmio(MmioReg::ACTIVE_CORES) >> 8)};
    }
    uint32_t last_fence() const { return fence_ - 1; }
    // Error bits raised since the last call: 2 = bad asset, 4 = bad command, shader fault or bad mesh, 32 = target over 16384 pixels
    uint32_t take_errors() { const uint32_t e = read_mmio(MmioReg::IRQ_STATUS) & 0x26u; if (e) write_mmio(MmioReg::IRQ_STATUS, e); return e; }
    uint32_t read_mmio(MmioReg r) const { return bus_.mmio_read(uint32_t(r)); }
    void write_mmio(MmioReg r, uint32_t v) { bus_.mmio_write(uint32_t(r), v); }

private:
    void push(CmdOpcode op, uint16_t flags, uint32_t imm, std::initializer_list<uint64_t> payload = {}) {
        cmd_.push_back(pack_cmd(op, uint8_t(payload.size()), flags, imm)); cmd_.insert(cmd_.end(), payload.begin(), payload.end());
    }
    uint64_t upload(const void* p, size_t bytes) { const uint64_t src = asset_cur_; bus_.dma_write(src, p, bytes); asset_cur_ += (bytes+63ULL)&~63ULL; return src; }
    void bind_vertices(const std::vector<Vertex>& verts, uint32_t sram_byte_offset) {
        std::vector<uint64_t> vbo;
        vbo.reserve(verts.size() * 2);
        for (const auto& vt : verts) {
            vbo.push_back((uint64_t(vt.z) << 32) | (uint64_t(vt.y) << 16) | vt.x);
            vbo.push_back((uint64_t(vt.abgr) << 32) | (uint64_t(vt.v) << 16) | vt.u);
        }
        if (sram_byte_offset / 8 + vbo.size() > sram::INSTANCES) throw std::runtime_error("mesh does not fit in the vertex region of L1 SRAM");
        enqueue_igdc_asset(vbo, sram_byte_offset);
        push(CmdOpcode::CMD_BIND_MESH, 0, 0, {sram_byte_offset >> 3, verts.size() / 3});
    }

    HardwareBus bus_; uint64_t ring_, asset_base_, asset_cur_, shd_base_, shd_cur_, fb_; uint32_t rwords_, tail_{0}, fence_{1}; uint16_t w_{0}, h_{0}; Window win_{0, 0, 0, 0}; std::vector<uint64_t> cmd_;
};
} // namespace bwgf::gpu
