#pragma once
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>
#include "../rtl/bwgf_isa.hpp"

namespace bwgf::asm_ir {

using namespace bwgf::hw;

inline uint8_t parse_reg(const std::string& tok) {
    static const std::unordered_map<std::string, uint8_t> aliases = {
        {"gl_Position", REG_POS_OR_RAY_ORG},  {"RayOrigin",   REG_POS_OR_RAY_ORG},
        {"RayDir",      REG_RAY_DIR_OR_NORM}, {"Normal",      REG_RAY_DIR_OR_NORM},
        {"UV",          REG_UV_OR_BARY},      {"Barycentrics",REG_UV_OR_BARY},
        {"DDG_Curvature",REG_DDG_CURVATURE},  {"FragColor",   REG_FRAG_OR_PAYLOAD},
        {"RayPayload",  REG_FRAG_OR_PAYLOAD}, {"zero",        REG_ZERO_SINK}
    };
    auto it = aliases.find(tok);
    if (it != aliases.end()) return it->second;
    if (tok.size() >= 2 && (tok[0] == 'v' || tok[0] == 'V')) {
        int idx = std::stoi(tok.substr(1));
        if (idx >= 0 && idx <= 255) return static_cast<uint8_t>(idx);
    }
    throw std::runtime_error("Unknown register: " + tok);
}

inline uint32_t parse_imm32(const std::string& tok) {
    if (!tok.empty() && (tok.back() == 'f' || tok.back() == 'F' || tok.find('.') != std::string::npos)) {
        float val = std::stof(tok);
        return static_cast<uint32_t>(static_cast<int32_t>(val * 65536.0f));
    }
    return static_cast<uint32_t>(std::stoul(tok, nullptr, 0));
}

inline std::vector<std::string> tokenize_line(const std::string& raw) {
    std::string clean = raw;
    for (const char* cmt : {"//", ";", "#"}) {
        auto p = clean.find(cmt);
        if (p != std::string::npos) clean = clean.substr(0, p);
    }
    for (char& ch : clean) if (ch == ',' || ch == '(' || ch == ')') ch = ' ';
    std::istringstream iss(clean);
    std::vector<std::string> out;
    std::string w;
    while (iss >> w) out.push_back(w);
    return out;
}

inline std::vector<uint64_t> assemble_bwgsl(const std::string& source) {
    std::istringstream lines(source);
    std::string line;
    std::vector<std::vector<std::string>> parsed;
    std::unordered_map<std::string, uint32_t> labels;

    while (std::getline(lines, line)) {
        auto toks = tokenize_line(line);
        if (toks.empty()) continue;
        if (toks[0].back() == ':') {
            labels[toks[0].substr(0, toks[0].size() - 1)] = static_cast<uint32_t>(parsed.size());
            toks.erase(toks.begin());
        }
        if (!toks.empty()) parsed.push_back(std::move(toks));
    }

    std::vector<uint64_t> bytecode;
    bytecode.reserve(parsed.size());
    for (uint32_t pc = 0; pc < parsed.size(); ++pc) {
        const auto& t = parsed[pc];
        const std::string& op = t[0];
        if (op == "NOP")       bytecode.push_back(encode_ir(IrOpcode::IR_NOP, 0, 0, 0, 0));
        else if (op == "TEX_SAMPLE") bytecode.push_back(encode_ir(IrOpcode::IR_TEX_SAMPLE, parse_reg(t.at(1)), parse_reg(t.at(2)), 0, t.size() > 3 ? parse_imm32(t[3]) : 0));
        else if (op == "TEX_SAMPLE") bytecode.push_back(encode_ir(IrOpcode::IR_TEX_SAMPLE, parse_reg(t.at(1)), parse_reg(t.at(2)), 0, t.size() > 3 ? parse_imm32(t[3]) : 0));
        else if (op == "HALT") bytecode.push_back(encode_ir(IrOpcode::IR_HALT, 0, 0, 0, 0));
        else if (op == "EMIT") bytecode.push_back(encode_ir(IrOpcode::IR_EMIT, 0, 0, 0, 0));
        else if (op == "MOV") {
            uint8_t dst = parse_reg(t.at(1));
            if (t.at(2)[0] == 'v' || t.at(2)[0] == 'V' || std::isalpha(static_cast<unsigned char>(t.at(2)[0])))
                bytecode.push_back(encode_ir(IrOpcode::IR_MOV, dst, parse_reg(t.at(2)), 0, 0));
            else
                bytecode.push_back(encode_ir(IrOpcode::IR_MOV, dst, 0, 1, parse_imm32(t.at(2))));
        }
        else if (op == "FADD")        bytecode.push_back(encode_ir(IrOpcode::IR_FADD, parse_reg(t.at(1)), parse_reg(t.at(2)), parse_reg(t.at(3)), 0));
        else if (op == "FSUB")        bytecode.push_back(encode_ir(IrOpcode::IR_FSUB, parse_reg(t.at(1)), parse_reg(t.at(2)), parse_reg(t.at(3)), 0));
        else if (op == "FMUL")        bytecode.push_back(encode_ir(IrOpcode::IR_FMUL, parse_reg(t.at(1)), parse_reg(t.at(2)), parse_reg(t.at(3)), 0));
        else if (op == "FFMA")        bytecode.push_back(encode_ir(IrOpcode::IR_FFMA, parse_reg(t.at(1)), parse_reg(t.at(2)), parse_reg(t.at(3)), parse_reg(t.at(4))));
        else if (op == "DOT3")        bytecode.push_back(encode_ir(IrOpcode::IR_DOT3, parse_reg(t.at(1)), parse_reg(t.at(2)), parse_reg(t.at(3)), 0));
        else if (op == "DDG_GAUSS_K") bytecode.push_back(encode_ir(IrOpcode::IR_DDG_GAUSS_K, parse_reg(t.at(1)), parse_reg(t.at(2)), 0, 0));
        else if (op == "DDG_MEAN_H")  bytecode.push_back(encode_ir(IrOpcode::IR_DDG_MEAN_H, parse_reg(t.at(1)), parse_reg(t.at(2)), 0, 0));
        else if (op == "L1_LD4")      bytecode.push_back(encode_ir(IrOpcode::IR_L1_LD4, parse_reg(t.at(1)), parse_reg(t.at(2)), 0, t.size() > 3 ? parse_imm32(t[3]) : 0));
        else if (op == "L1_ST4")      bytecode.push_back(encode_ir(IrOpcode::IR_L1_ST4, 0, parse_reg(t.at(1)), parse_reg(t.at(2)), t.size() > 3 ? parse_imm32(t[3]) : 0));
        else if (op == "CMP_LT")      bytecode.push_back(encode_ir(IrOpcode::IR_CMP_LT, parse_reg(t.at(1)), parse_reg(t.at(2)), parse_reg(t.at(3)), 0));
        else if (op == "SEL")         bytecode.push_back(encode_ir(IrOpcode::IR_SEL, parse_reg(t.at(1)), parse_reg(t.at(2)), parse_reg(t.at(3)), parse_reg(t.at(4))));
        else if (op == "JMP") {
            int32_t rel = labels.count(t.at(1)) ? (int32_t(labels[t[1]]) - int32_t(pc + 1)) : std::stoi(t.at(1));
            bytecode.push_back(encode_ir(IrOpcode::IR_JMP, 0, 0, 0, static_cast<uint32_t>(rel)));
        }
        else if (op == "BR_NZ") {
            int32_t rel = labels.count(t.at(1)) ? (int32_t(labels[t[1]]) - int32_t(pc + 1)) : std::stoi(t.at(1));
            bytecode.push_back(encode_ir(IrOpcode::IR_BR_NZ, 0, parse_reg(t.at(2)), 0, static_cast<uint32_t>(rel)));
        }
        else throw std::runtime_error("Unsupported .bwgsl opcode: " + op);
    }
    return bytecode;
}

inline std::vector<uint64_t> build_bind_shader_packet(uint64_t shader_dma_paddr, uint32_t inst_count, uint16_t icache_slot = 0) {
    return {
        pack_cmd_header(CmdOpcode::CMD_BIND_SHADER, 2, 0, icache_slot),
        shader_dma_paddr,
        static_cast<uint64_t>(inst_count)
    };
}

} // namespace bwgf::asm_ir
