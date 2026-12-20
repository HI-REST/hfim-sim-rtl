// SPDX-FileCopyrightText: 2026 HI-REST and the HFIM contributors
// SPDX-License-Identifier: MIT
//
// PicoRV32 as tb/tb_picorv32.cpp drives it, for scripts/dead_elements.sh:
// the parameters scripts/build_design.sh verilates it with (the defaults:
// no -G option), the inputs the testbench ties to 0 tied here, and only the
// outputs the testbench reads (the memory interface and trap) left as
// ports. A state element of the core that Yosys removes from this module
// cannot reach anything the testbench observes.
module hfim_tb_env (
	input clk, resetn,
	output trap,
	output mem_valid,
	output mem_instr,
	input mem_ready,
	output [31:0] mem_addr,
	output [31:0] mem_wdata,
	output [ 3:0] mem_wstrb,
	input [31:0] mem_rdata
);
	picorv32 cpu (
		.clk(clk), .resetn(resetn), .trap(trap),
		.mem_valid(mem_valid), .mem_instr(mem_instr), .mem_ready(mem_ready),
		.mem_addr(mem_addr), .mem_wdata(mem_wdata), .mem_wstrb(mem_wstrb),
		.mem_rdata(mem_rdata),
		.pcpi_wr(1'b0), .pcpi_rd(32'b0), .pcpi_wait(1'b0), .pcpi_ready(1'b0),
		.irq(32'b0)
	);
endmodule
