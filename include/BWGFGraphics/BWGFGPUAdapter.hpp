#pragma once
// Standalone C++20 Hardware Backend Adapter for BWGFGPU (Rev 0.1)
// Drop-in header for bcroner/BWGFGraphics & bcroner/BriansGameEngine

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <functional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_map>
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
    ACTIVE_CORES  = 0x07C
};

// -----------------------------------------------------------------------------
// 2. Command Ring Packet & 64-bit bwgf_ir Instruction Encoding
// -----------------------------------------------------------------------------
enum class CmdOpcode : uint8_t {
    CMD_NOP          = 0x00, CMD_FENCE        = 0x01, CMD_IGDC_DECODE  = 0x02,
    CMD_BIND_SHADER  = 0x03, CMD_BIND_MESH    = 0x04, CMD_DDG_DISPATCH = 0x05,
    CMD_DRAW_RASTER  = 0x06, CMD_TRACE_RAYS   = 0x07, CMD_RUN_SHADER   = 0x08
};

enum class IrOpcode : uint8_t {
    IR_NOP         = 0x00, IR_MOV         = 0x01, IR_FADD        = 0x02,
    IR_FSUB        = 0x03, IR_FMUL        = 0x04, IR_FFMA        = 0x05,
    IR_DOT3        = 0x08, IR_DDG_GAUSS_K = 0x24, IR_DDG_MEAN_H  = 0x25,
    IR_L1_LD4      = 0x40, IR_L1_ST4      = 0x41, IR_TEX_SAMPLE  = 0x43, IR_REFL_BLEND = 0x44, IR_CMP_LT      = 0x50,
    IR_SEL         = 0x51, IR_JMP         = 0x52, IR_BR_NZ       = 0x53,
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
        int idx = std::stoi(tok.substr(1));
        if (idx >= 0 && idx <= 255) return static_cast<uint8_t>(idx);
    }
    throw std::runtime_error("BWGFGPUAdapter: unknown register '" + tok + "'");
}

inline uint32_t parse_imm32(const std::string& tok) {
    if (!tok.empty() && (tok.back() == 'f' || tok.back() == 'F' || tok.find('.') != std::string::npos)) {
        return static_cast<uint32_t>(static_cast<int32_t>(std::stof(tok) * 65536.0f));
    }
    return static_cast<uint32_t>(std::stoul(tok, nullptr, 0));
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

inline std::vector<uint64_t> assemble_bwgsl(const std::string& source) {
    std::istringstream lines(source);
    std::vector<std::vector<std::string>> parsed;
    std::unordered_map<std::string, uint32_t> labels;

    for (std::string line; std::getline(lines, line);) {
        auto toks = detail::tokenize(line);
        if (toks.empty()) continue;
        if (toks[0].back() == ':') {
            labels[toks[0].substr(0, toks[0].size() - 1)] = static_cast<uint32_t>(parsed.size());
            toks.erase(toks.begin());
        }
        if (!toks.empty()) parsed.push_back(std::move(toks));
    }

    std::vector<uint64_t> code;
    code.reserve(parsed.size());
    for (uint32_t pc = 0; pc < parsed.size(); ++pc) {
        const auto& t = parsed[pc];
        const std::string& op = t[0];
        if      (op == "NOP")         code.push_back(encode_ir(IrOpcode::IR_NOP, 0, 0, 0, 0));
        else if (op == "TEX_SAMPLE") code.push_back(encode_ir(IrOpcode::IR_TEX_SAMPLE, detail::parse_reg(t.at(1)), detail::parse_reg(t.at(2)), 0, t.size() > 3 ? detail::parse_imm32(t[3]) : 0));
        else if (op == "REFL_BLEND") code.push_back(encode_ir(IrOpcode::IR_REFL_BLEND, detail::parse_reg(t.at(1)), detail::parse_reg(t.at(2)), detail::parse_reg(t.at(3)), t.size() > 4 ? detail::parse_imm32(t[4]) : 0x18000));
        else if (op == "TEX_SAMPLE") code.push_back(encode_ir(IrOpcode::IR_TEX_SAMPLE, detail::parse_reg(t.at(1)), detail::parse_reg(t.at(2)), 0, t.size() > 3 ? detail::parse_imm32(t[3]) : 0));
        else if (op == "REFL_BLEND") code.push_back(encode_ir(IrOpcode::IR_REFL_BLEND, detail::parse_reg(t.at(1)), detail::parse_reg(t.at(2)), detail::parse_reg(t.at(3)), t.size() > 4 ? detail::parse_imm32(t[4]) : 0x18000));
        else if (op == "HALT")        code.push_back(encode_ir(IrOpcode::IR_HALT, 0, 0, 0, 0));
        else if (op == "EMIT")        code.push_back(encode_ir(IrOpcode::IR_EMIT, 0, 0, 0, 0));
        else if (op == "MOV") {
            uint8_t dst = detail::parse_reg(t.at(1));
            if (std::isalpha(static_cast<unsigned char>(t.at(2)[0])))
                code.push_back(encode_ir(IrOpcode::IR_MOV, dst, detail::parse_reg(t.at(2)), 0, 0));
            else
                code.push_back(encode_ir(IrOpcode::IR_MOV, dst, 0, 1, detail::parse_imm32(t.at(2))));
        }
        else if (op == "FADD")        code.push_back(encode_ir(IrOpcode::IR_FADD, detail::parse_reg(t.at(1)), detail::parse_reg(t.at(2)), detail::parse_reg(t.at(3)), 0));
        else if (op == "FSUB")        code.push_back(encode_ir(IrOpcode::IR_FSUB, detail::parse_reg(t.at(1)), detail::parse_reg(t.at(2)), detail::parse_reg(t.at(3)), 0));
        else if (op == "FMUL")        code.push_back(encode_ir(IrOpcode::IR_FMUL, detail::parse_reg(t.at(1)), detail::parse_reg(t.at(2)), detail::parse_reg(t.at(3)), 0));
        else if (op == "FFMA")        code.push_back(encode_ir(IrOpcode::IR_FFMA, detail::parse_reg(t.at(1)), detail::parse_reg(t.at(2)), detail::parse_reg(t.at(3)), detail::parse_reg(t.at(4))));
        else if (op == "DOT3")        code.push_back(encode_ir(IrOpcode::IR_DOT3, detail::parse_reg(t.at(1)), detail::parse_reg(t.at(2)), detail::parse_reg(t.at(3)), 0));
        else if (op == "DDG_GAUSS_K") code.push_back(encode_ir(IrOpcode::IR_DDG_GAUSS_K, detail::parse_reg(t.at(1)), detail::parse_reg(t.at(2)), 0, 0));
        else if (op == "DDG_MEAN_H")  code.push_back(encode_ir(IrOpcode::IR_DDG_MEAN_H, detail::parse_reg(t.at(1)), detail::parse_reg(t.at(2)), 0, 0));
        else if (op == "L1_LD4")      code.push_back(encode_ir(IrOpcode::IR_L1_LD4, detail::parse_reg(t.at(1)), detail::parse_reg(t.at(2)), 0, t.size() > 3 ? detail::parse_imm32(t[3]) : 0));
        else if (op == "L1_ST4")      code.push_back(encode_ir(IrOpcode::IR_L1_ST4, 0, detail::parse_reg(t.at(1)), detail::parse_reg(t.at(2)), t.size() > 3 ? detail::parse_imm32(t[3]) : 0));
        else if (op == "CMP_LT")      code.push_back(encode_ir(IrOpcode::IR_CMP_LT, detail::parse_reg(t.at(1)), detail::parse_reg(t.at(2)), detail::parse_reg(t.at(3)), 0));
        else if (op == "SEL")         code.push_back(encode_ir(IrOpcode::IR_SEL, detail::parse_reg(t.at(1)), detail::parse_reg(t.at(2)), detail::parse_reg(t.at(3)), detail::parse_reg(t.at(4))));
        else if (op == "JMP") {
            int32_t rel = labels.count(t.at(1)) ? (int32_t(labels[t[1]]) - int32_t(pc + 1)) : std::stoi(t.at(1));
            code.push_back(encode_ir(IrOpcode::IR_JMP, 0, 0, 0, static_cast<uint32_t>(rel)));
        }
        else if (op == "BR_NZ") {
            int32_t rel = labels.count(t.at(1)) ? (int32_t(labels[t[1]]) - int32_t(pc + 1)) : std::stoi(t.at(1));
            code.push_back(encode_ir(IrOpcode::IR_BR_NZ, 0, detail::parse_reg(t.at(2)), 0, static_cast<uint32_t>(rel)));
        }
        else throw std::runtime_error("BWGFGPUAdapter: unsupported opcode '" + op + "'");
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
class BWGFGPUAdapter {
public:
    explicit BWGFGPUAdapter(HardwareBus bus, uint64_t ring=0x10000000ULL, uint64_t asset=0x20000000ULL, uint64_t shd=0x25000000ULL, uint64_t fb=0x30000000ULL, uint32_t rwords=256)
        : bus_(std::move(bus)), ring_(ring), asset_base_(asset), asset_cur_(asset), shd_(shd), fb_(fb), rwords_(rwords) {}
    bool initialize(uint16_t w, uint16_t h) {
        if (!bus_.mmio_read || !bus_.mmio_write || read_mmio(MmioReg::GPU_ID) != GPU_ID_SIGNATURE) return false;
        w_=w; h_=h; tail_=0; fence_=1; asset_cur_=asset_base_; cmd_.clear();
        write_mmio(MmioReg::GPU_CTRL, 2); write_mmio(MmioReg::RING_BASE_LO, uint32_t(ring_)); write_mmio(MmioReg::RING_BASE_HI, uint32_t(ring_>>32));
        write_mmio(MmioReg::RING_SIZE, rwords_); write_mmio(MmioReg::FB_BASE_LO, uint32_t(fb_)); write_mmio(MmioReg::FB_BASE_HI, uint32_t(fb_>>32));
        write_mmio(MmioReg::FB_DIMS, (uint32_t(h)<<16)|w); write_mmio(MmioReg::IRQ_MASK, 7); write_mmio(MmioReg::GPU_CTRL, 1);
        return true;
    }
    uint64_t enqueue_igdc_asset(const std::vector<uint64_t>& wds, uint32_t dst_off) {
        uint64_t src = asset_cur_; size_t b = wds.size()*8; bus_.dma_write(src, wds.data(), b); asset_cur_ += (b+63ULL)&~63ULL;
        cmd_.push_back(pack_cmd(CmdOpcode::CMD_IGDC_DECODE, 2, 0, 0)); cmd_.push_back(src); cmd_.push_back((uint64_t(dst_off)<<32)|uint32_t(b));
        return src;
    }
    bool enqueue_bwgsl_shader(const std::string& src, uint16_t slot=0) {
        auto ir = assemble_bwgsl(src); if (ir.empty()) return false;
        bus_.dma_write(shd_, ir.data(), ir.size()*8);
        cmd_.push_back(pack_cmd(CmdOpcode::CMD_BIND_SHADER, 2, 0, slot)); cmd_.push_back(shd_); cmd_.push_back(ir.size());
        return true;
    }
    void enqueue_shader_wavefronts(uint16_t pc=0, uint8_t cnt=8) { cmd_.push_back(pack_cmd(CmdOpcode::CMD_RUN_SHADER, 0, cnt&0xF, pc)); }
    void enqueue_ddg_pass(uint32_t cnt, uint16_t mode=0) { cmd_.push_back(pack_cmd(CmdOpcode::CMD_DDG_DISPATCH, 0, mode, cnt)); }
    struct Vertex {
        uint16_t x, y, z;
        uint16_t u, v;
        uint32_t abgr;
    };
    void enqueue_ddg_tessellate(uint32_t coarse_tri_count, uint32_t refined_vbo_byte_offset = 0x04000, uint32_t refined_tri_count = 0) {
        cmd_.push_back(pack_cmd(static_cast<CmdOpcode>(0x03), 1, 0x0002, 0));
        cmd_.push_back(coarse_tri_count);
        if (refined_tri_count > 0) {
            cmd_.push_back(pack_cmd(CmdOpcode::CMD_BIND_MESH, 2, 0, 0));
            cmd_.push_back(refined_vbo_byte_offset >> 3);
            cmd_.push_back(refined_tri_count);
        }
    }
    void enqueue_bind_mesh(const std::vector<Vertex>& verts, uint32_t sram_byte_offset = 0) {
        std::vector<uint64_t> vbo_words;
        vbo_words.reserve(verts.size() * 2);
        for (const auto& vt : verts) {
            vbo_words.push_back((uint64_t(vt.z) << 32) | (uint64_t(vt.y) << 16) | vt.x);
            vbo_words.push_back((uint64_t(vt.abgr) << 32) | (uint64_t(vt.v) << 16) | vt.u);
        }
        enqueue_igdc_asset(vbo_words, sram_byte_offset);
        cmd_.push_back(pack_cmd(CmdOpcode::CMD_BIND_MESH, 2, 0, 0));
        cmd_.push_back(sram_byte_offset >> 3);
        cmd_.push_back(verts.size() / 3);
    }
    void enqueue_raster_draw(uint32_t verts, uint32_t inst=1) { cmd_.push_back(pack_cmd(CmdOpcode::CMD_DRAW_RASTER, 2, 0, 0)); cmd_.push_back(verts); cmd_.push_back(inst); }
    void enqueue_raytrace_pass(uint32_t bounces=2) { cmd_.push_back(pack_cmd(CmdOpcode::CMD_TRACE_RAYS, 2, 0, 0)); cmd_.push_back((uint64_t(h_)<<16)|w_); cmd_.push_back(bounces); }
    RenderTelemetry flush_and_present(std::vector<uint32_t>& rgba, uint32_t timeout=2000000) {
        uint32_t fid = fence_++; cmd_.push_back(pack_cmd(CmdOpcode::CMD_FENCE, 0, 0, fid));
        for (uint64_t w : cmd_) { bus_.dma_write(ring_ + uint64_t(tail_&(rwords_-1))*8ULL, &w, 8); tail_++; }
        cmd_.clear(); write_mmio(MmioReg::RING_TAIL, tail_);
        for (uint32_t c=0; c<timeout; c+=64) { if (bus_.advance_clock) bus_.advance_clock(64); if (read_mmio(MmioReg::FENCE_VALUE)>=fid) break; }
        rgba.resize(size_t(w_)*h_); if (bus_.dma_read) bus_.dma_read(fb_, rgba.data(), rgba.size()*4);
        return {read_mmio(MmioReg::FENCE_VALUE), read_mmio(MmioReg::PERF_CYCLES), read_mmio(MmioReg::PERF_RAYS), read_mmio(MmioReg::SHADER_OUT_LO), uint8_t(read_mmio(MmioReg::ACTIVE_CORES))};
    }
    uint32_t read_mmio(MmioReg r) const { return bus_.mmio_read(uint32_t(r)); }
    void write_mmio(MmioReg r, uint32_t v) { bus_.mmio_write(uint32_t(r), v); }
private:
    HardwareBus bus_; uint64_t ring_, asset_base_, asset_cur_, shd_, fb_; uint32_t rwords_, tail_{0}, fence_{1}; uint16_t w_{0}, h_{0}; std::vector<uint64_t> cmd_;
};
} // namespace bwgf::gpu
