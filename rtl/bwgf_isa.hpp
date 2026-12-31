#pragma once
#include <cstdint>

namespace bwgf::hw {

constexpr uint64_t MMIO_BASE_ADDR  = 0x4000'0000ULL;
constexpr uint32_t GPU_ID_EXPECTED = 0x4257'4701U;

enum class MmioReg : uint32_t {
    GPU_ID        = 0x000, GPU_STATUS    = 0x004, GPU_CTRL      = 0x008,
    IRQ_STATUS    = 0x00C, IRQ_MASK      = 0x010, RING_BASE_LO  = 0x020,
    RING_BASE_HI  = 0x024, RING_SIZE     = 0x028, RING_HEAD     = 0x02C,
    RING_TAIL     = 0x030, FENCE_VALUE   = 0x040, FB_BASE_LO    = 0x050,
    FB_BASE_HI    = 0x054, FB_DIMS       = 0x058, IGDC_SRC_LO   = 0x060,
    IGDC_SRC_HI   = 0x064, IGDC_DST_SRAM = 0x068, IGDC_LEN_CTRL = 0x06C,
    PERF_CYCLES   = 0x070, PERF_RAYS     = 0x074, SHADER_OUT_LO = 0x078, ACTIVE_CORES = 0x07C,
    AUD_RING_BASE_LO = 0x080, AUD_RING_BASE_HI = 0x084, AUD_RING_SIZE = 0x088,
    AUD_RING_HEAD = 0x08C, AUD_RING_TAIL = 0x090, AUD_CTRL = 0x094, AUD_SAMPLE_CNT = 0x098,
    DDG_OUT_TRIS  = 0x09C, SCAN_BASE_LO  = 0x0A0, SCAN_BASE_HI  = 0x0A4,
    SCAN_DIMS     = 0x0A8, FRAME_COUNT   = 0x0AC, SCAN_UNDERRUN = 0x0B0,
    MAX_TARGET_PX = 0x0B4, SCAN_HTIMING  = 0x0B8, SCAN_VTIMING  = 0x0BC
};

enum class CmdOpcode : uint8_t {
    CMD_NOP          = 0x00, CMD_FENCE        = 0x01, CMD_IGDC_DECODE  = 0x02,
    CMD_BIND_SHADER  = 0x03, CMD_BIND_MESH    = 0x04, CMD_DDG_DISPATCH = 0x05,
    CMD_DRAW_RASTER  = 0x06, CMD_TRACE_RAYS   = 0x07, CMD_RUN_SHADER   = 0x08,
    CMD_SET_WINDOW   = 0x09, CMD_CLEAR        = 0x0A, CMD_BIND_TARGET  = 0x0B,
    CMD_DISPATCH_COMPUTE = 0x0C
};

// IRQ_STATUS / IRQ_MASK bits
enum IrqBit : uint32_t {
    IRQ_FENCE = 1u << 0, IRQ_ASSET_ERROR = 1u << 1, IRQ_COMMAND_FAULT = 1u << 2,
    IRQ_AUDIO_UNDERRUN = 1u << 3, IRQ_VBLANK = 1u << 4, IRQ_TARGET_TOO_LARGE = 1u << 5,
    IRQ_ERRORS = IRQ_ASSET_ERROR | IRQ_COMMAND_FAULT | IRQ_TARGET_TOO_LARGE
};
enum AssetFormat : uint16_t { ASSET_RAW = 0, ASSET_RLE = 1, ASSET_IGDC = 2 };          // CMD_IGDC_DECODE flags
enum DdgMode     : uint16_t { DDG_GAUSS = 0, DDG_MEAN = 1, DDG_TESSELLATE = 2, DDG_GAUSS_MEAN = 3 };
enum TraceFlags  : uint16_t { TRACE_FROM_CAMERA = 1 };                                    // CMD_TRACE_RAYS flags
enum ClearMask   : uint16_t { CLEAR_DEPTH = 1, CLEAR_COLOR = 2, CLEAR_LIGHTING = 4 };
constexpr uint64_t DRAW_CLEAR_AND_SHADE = 1u << 16, DRAW_SHADE = 1u << 17, DRAW_USE_TABLE = 1u << 18;   // CMD_DRAW_RASTER payload 1

constexpr uint64_t pack_cmd_header(CmdOpcode op, uint8_t payload_words, uint16_t flags, uint32_t imm32) {
    return (static_cast<uint64_t>(op) << 56) | (static_cast<uint64_t>(payload_words) << 48) |
           (static_cast<uint64_t>(flags) << 32) | static_cast<uint64_t>(imm32);
}

enum class IrOpcode : uint8_t {
    IR_NOP = 0x00, IR_MOV = 0x01, IR_FADD = 0x02, IR_FSUB = 0x03,
    IR_FMUL = 0x04, IR_FFMA = 0x05, IR_DOT3 = 0x08,
    IR_DDG_GAUSS_K = 0x24, IR_DDG_MEAN_H = 0x25,
    IR_L1_LD4 = 0x40, IR_L1_ST4 = 0x41, IR_TEX_SAMPLE = 0x43, IR_REFL_BLEND = 0x44, IR_PBR_GGX = 0x45,
    IR_CMP_LT = 0x50, IR_SEL = 0x51, IR_JMP = 0x52, IR_BR_NZ = 0x53,
    IR_SHUF = 0x09, IR_PACK = 0x0A, IR_UNPACK = 0x0B, IR_FMIN = 0x0C, IR_FMAX = 0x0D, IR_DIV = 0x0E, IR_SQRT = 0x0F,
    IR_IMUL = 0x10, IR_AND = 0x11, IR_OR = 0x12, IR_XOR = 0x13, IR_SHL = 0x14, IR_SHR = 0x15, IR_SAR = 0x16, IR_LOG2 = 0x17, IR_EXP2 = 0x18,
    IR_L1_ATOMIC_ADD = 0x46, IR_BARRIER = 0x54, IR_CMP_EQ = 0x56, IR_BR_Z = 0x57,
    IR_EMIT = 0x55, IR_HALT = 0x5F
};

constexpr uint8_t REG_POS_OR_RAY_ORG  = 250;
constexpr uint8_t REG_RAY_DIR_OR_NORM = 251;
constexpr uint8_t REG_UV_OR_BARY      = 252;
constexpr uint8_t REG_DDG_CURVATURE   = 253;
constexpr uint8_t REG_FRAG_OR_PAYLOAD = 254;
constexpr uint8_t REG_ZERO_SINK       = 255;

constexpr uint64_t encode_ir(IrOpcode op, uint8_t dst, uint8_t src0, uint8_t src1, uint32_t src2_or_imm) {
    return (static_cast<uint64_t>(op) << 56) | (static_cast<uint64_t>(dst) << 48) |
           (static_cast<uint64_t>(src0) << 40) | (static_cast<uint64_t>(src1) << 32) |
           static_cast<uint64_t>(src2_or_imm);
}

} // namespace bwgf::hw
