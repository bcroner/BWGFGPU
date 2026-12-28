`timescale 1ns/1ps

module bwgf_shader_core (
    input  logic         clk,
    input  logic         rst_n,

    // Shader I-Cache Load Port (from Command Processor CMD_BIND_SHADER)
    input  logic         icache_we,
    input  logic [9:0]   icache_waddr,
    input  logic [63:0]  icache_wdata,

    // Wavefront Dispatch Interface
    input  logic         wave_start,
    input  logic [9:0]   entry_pc,
    input  logic [127:0] init_v250, // gl_Position / RayOrigin
    input  logic [127:0] init_v251, // RayDir / Normal
    input  logic [127:0] init_v252, // UV / Barycentrics
    output logic         wave_done,
    output logic         wave_fault,
    output logic [127:0] out_v254,  // FragColor / RayPayload

    // L1 Scratchpad SRAM Read/Write Port
    output logic         sram_req,
    output logic         sram_we,
    output logic [17:0]  sram_addr,
    output logic [63:0]  sram_wdata,
    input  logic [63:0]  sram_rdata
);

    // 1024 x 64-bit Instruction Cache & 256 x 128-bit Register File
    logic [63:0]  icache [0:1023];
    logic [127:0] vrf    [0:255];

    always_ff @(posedge clk) begin
        if (icache_we) icache[icache_waddr] <= icache_wdata;
    end

    typedef enum logic [2:0] {
        IDLE, FETCH, DECODE_EXEC, MEM_WAIT, WRITEBACK, HALTED
    } state_t;

    state_t state;
    logic [9:0]   pc;
    logic [63:0]  ir;
    logic [127:0] alu_res;
    logic         wb_en;

    wire [7:0]  op    = ir[63:56];
    wire [7:0]  dst   = ir[55:48];
    wire [7:0]  src0  = ir[47:40];
    wire [7:0]  src1  = ir[39:32];
    wire [31:0] imm32 = ir[31:0];

    // Fixed-point Q16.16 lane helpers for deterministic single-cycle synthesis
    function automatic logic [127:0] vec_add_q16(input logic [127:0] a, input logic [127:0] b);
        vec_add_q16[31:0]   = $signed(a[31:0])   + $signed(b[31:0]);
        vec_add_q16[63:32]  = $signed(a[63:32])  + $signed(b[63:32]);
        vec_add_q16[95:64]  = $signed(a[95:64])  + $signed(b[95:64]);
        vec_add_q16[127:96] = $signed(a[127:96]) + $signed(b[127:96]);
    endfunction

    function automatic logic [127:0] vec_sub_q16(input logic [127:0] a, input logic [127:0] b);
        vec_sub_q16[31:0]   = $signed(a[31:0])   - $signed(b[31:0]);
        vec_sub_q16[63:32]  = $signed(a[63:32])  - $signed(b[63:32]);
        vec_sub_q16[95:64]  = $signed(a[95:64])  - $signed(b[95:64]);
        vec_sub_q16[127:96] = $signed(a[127:96]) - $signed(b[127:96]);
    endfunction

    function automatic logic [127:0] vec_mul_q16(input logic [127:0] a, input logic [127:0] b);
        automatic logic signed [63:0] p0 = $signed(a[31:0])   * $signed(b[31:0]);
        automatic logic signed [63:0] p1 = $signed(a[63:32])  * $signed(b[63:32]);
        automatic logic signed [63:0] p2 = $signed(a[95:64])  * $signed(b[95:64]);
        automatic logic signed [63:0] p3 = $signed(a[127:96]) * $signed(b[127:96]);
        vec_mul_q16 = {p3[47:16], p2[47:16], p1[47:16], p0[47:16]};
    endfunction

    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            state <= IDLE; pc <= 10'd0; ir <= 64'd0; alu_res <= 128'd0;
            wb_en <= 1'b0; wave_done <= 1'b0; wave_fault <= 1'b0;
            out_v254 <= 128'd0; sram_req <= 1'b0; sram_we <= 1'b0;
            sram_addr <= 18'd0; sram_wdata <= 64'd0;
        end else begin
            wave_done <= 1'b0; sram_req <= 1'b0; sram_we <= 1'b0; wb_en <= 1'b0;

            case (state)
                IDLE: if (wave_start) begin
                    pc <= entry_pc;
                    wave_fault <= 1'b0;
                    vrf[250] <= init_v250;
                    vrf[251] <= init_v251;
                    vrf[252] <= init_v252;
                    vrf[255] <= 128'd0;
                    state <= FETCH;
                end

                FETCH: begin
                    ir <= icache[pc];
                    state <= DECODE_EXEC;
                end

                DECODE_EXEC: begin
                    pc <= pc + 10'd1;
                    case (op)
                        8'h00: state <= FETCH; // IR_NOP
                        8'h01: begin // IR_MOV (src1==1 broadcasts imm32)
                            alu_res <= (src1 == 8'd1) ? {4{imm32}} : vrf[src0];
                            wb_en <= 1'b1; state <= WRITEBACK;
                        end
                        8'h02: begin // IR_FADD
                            alu_res <= vec_add_q16(vrf[src0], vrf[src1]);
                            wb_en <= 1'b1; state <= WRITEBACK;
                        end
                        8'h03: begin // IR_FSUB
                            alu_res <= vec_sub_q16(vrf[src0], vrf[src1]);
                            wb_en <= 1'b1; state <= WRITEBACK;
                        end
                        8'h04: begin // IR_FMUL
                            alu_res <= vec_mul_q16(vrf[src0], vrf[src1]);
                            wb_en <= 1'b1; state <= WRITEBACK;
                        end
                        8'h05: begin // IR_FFMA: (src0 * src1) + vrf[imm32[7:0]]
                            alu_res <= vec_add_q16(vec_mul_q16(vrf[src0], vrf[src1]), vrf[imm32[7:0]]);
                            wb_en <= 1'b1; state <= WRITEBACK;
                        end
                        8'h08: begin // IR_DOT3
                            automatic logic [127:0] m = vec_mul_q16(vrf[src0], vrf[src1]);
                            automatic logic signed [31:0] d = $signed(m[31:0]) + $signed(m[63:32]) + $signed(m[95:64]);
                            alu_res <= {96'd0, d};
                            wb_en <= 1'b1; state <= WRITEBACK;
                        end
                        8'h24, 8'h25: begin // IR_DDG_GAUSS_K / IR_DDG_MEAN_H from L1 SRAM 0x4000
                            sram_req  <= 1'b1;
                            sram_addr <= 18'h04000 + vrf[src0][17:0];
                            state     <= MEM_WAIT;
                        end
                        8'h40: begin // IR_L1_LD4 (lower 64-bit pair)
                            sram_req  <= 1'b1;
                            sram_addr <= vrf[src0][17:0] + imm32[17:0];
                            state     <= MEM_WAIT;
                        end
                        8'h41: begin // IR_L1_ST4
                            sram_req   <= 1'b1;
                            sram_we    <= 1'b1;
                            sram_addr  <= vrf[src0][17:0] + imm32[17:0];
                            sram_wdata <= vrf[src1][63:0];
                            state      <= FETCH;
                        end
                        8'h50: begin // IR_CMP_LT
                            alu_res <= ($signed(vrf[src0][31:0]) < $signed(vrf[src1][31:0])) ? 128'hFFFFFFFF : 128'd0;
                            wb_en <= 1'b1; state <= WRITEBACK;
                        end
                        8'h51: begin // IR_SEL
                            alu_res <= (vrf[imm32[7:0]][31:0] != 32'd0) ? vrf[src0] : vrf[src1];
                            wb_en <= 1'b1; state <= WRITEBACK;
                        end
                        8'h52: begin // IR_JMP
                            pc <= pc + imm32[9:0];
                            state <= FETCH;
                        end
                        8'h53: begin // IR_BR_NZ
                            if (vrf[src0][31:0] != 32'd0) pc <= pc + imm32[9:0];
                            state <= FETCH;
                        end
                        8'h55: begin // IR_EMIT
                            out_v254 <= vrf[254];
                            state <= FETCH;
                        end
                        8'h5F: begin // IR_HALT
                            out_v254 <= vrf[254];
                            state <= HALTED;
                        end
                        default: begin
                            wave_fault <= 1'b1;
                            state <= HALTED;
                        end
                    endcase
                end

                MEM_WAIT: begin
                    alu_res <= {64'd0, sram_rdata};
                    wb_en <= 1'b1;
                    state <= WRITEBACK;
                end

                WRITEBACK: begin
                    if (wb_en && dst != 8'd255) vrf[dst] <= alu_res;
                    state <= FETCH;
                end

                HALTED: begin
                    wave_done <= 1'b1;
                    state <= IDLE;
                end

                default: state <= IDLE;
            endcase
        end
    end
endmodule
