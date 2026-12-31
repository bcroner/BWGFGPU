#pragma once
// Assembler front end for the driver-side headers. The assembler itself lives in the drop-in
// adapter header so that there is only one implementation.
#include "../include/BWGFGraphics/BWGFGPUAdapter.hpp"
#include "../rtl/bwgf_isa.hpp"

namespace bwgf::asm_ir {

using bwgf::gpu::assemble_bwgsl;

inline std::vector<uint64_t> build_bind_shader_packet(uint64_t shader_dma_paddr, uint32_t inst_count, uint16_t icache_slot = 0) {
    return {hw::pack_cmd_header(hw::CmdOpcode::CMD_BIND_SHADER, 2, 0, icache_slot), shader_dma_paddr, inst_count};
}

} // namespace bwgf::asm_ir
