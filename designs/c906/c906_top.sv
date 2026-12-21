// SPDX-FileCopyrightText: 2026 HI-REST and the HFIM contributors
// SPDX-License-Identifier: MIT
//
// c906_top: the openC906 core (T-Head, Apache-2.0) with its debug ports tied
// off, for HFIM's Verilator testbench. The 128-bit AXI4 master is brought out
// as-is; the testbench (tb/tb_c906.cpp) is the slave: RAM, the sifive_test
// exit device and a UART transmit register, at the QEMU virt addresses.
// Besides the core's own ports it brings out, read-only, the retire unit's
// exception strobe and cause (rtu_yy_xx_expt_vld/_vec): a bare-metal program
// has no trap handler, so the testbench ends a run that takes one as a crash.
//
// Same tie-offs as smart_run's tr_axi_interconnect.v, except the reset vector
// (RVBA), which is the DRAM base of QEMU virt so the template's link.ld runs
// unchanged.

module c906_top (
    input              clk,
    input              rst_b,
    input      [39:0]  rvba,
    // AXI4 master (read address / data)
    output     [39:0]  araddr,
    output     [1:0]   arburst,
    output     [7:0]   arid,
    output     [7:0]   arlen,
    output     [2:0]   arsize,
    output             arvalid,
    input              arready,
    input      [127:0] rdata,
    input      [7:0]   rid,
    input              rlast,
    input      [1:0]   rresp,
    input              rvalid,
    output             rready,
    // AXI4 master (write address / data / response)
    output     [39:0]  awaddr,
    output     [1:0]   awburst,
    output     [7:0]   awid,
    output     [7:0]   awlen,
    output     [2:0]   awsize,
    output             awvalid,
    input              awready,
    output     [127:0] wdata,
    output     [15:0]  wstrb,
    output             wlast,
    output             wvalid,
    input              wready,
    input      [7:0]   bid,
    input      [1:0]   bresp,
    input              bvalid,
    output             bready,
    // retire port, for instruction counting
    output             retire,
    output     [39:0]  retire_pc,
    // exception taken (the retire unit's strobe) and its mcause code
    output             expt_vld,
    output     [4:0]   expt_vec
);

assign expt_vld = x_cpu_top.x_aq_top_0.x_aq_core.x_aq_rtu_top.rtu_yy_xx_expt_vld
                  & ~x_cpu_top.x_aq_top_0.x_aq_core.x_aq_rtu_top.rtu_yy_xx_expt_int;
assign expt_vec = x_cpu_top.x_aq_top_0.x_aq_core.x_aq_rtu_top.rtu_yy_xx_expt_vec;

reg        sys_apb_clk;
reg [63:0] sys_cnt;

always @(posedge clk or negedge rst_b) begin
  if (!rst_b) sys_apb_clk <= 1'b0;
  else        sys_apb_clk <= ~sys_apb_clk;
end

always @(posedge clk or negedge rst_b) begin
  if (!rst_b) sys_cnt <= 64'b0;
  else        sys_cnt <= sys_cnt + 1'b1;
end

/* verilator lint_off PINCONNECTEMPTY */
openC906 x_cpu_top (
  .axim_clk_en             (1'b1),
  .biu_pad_araddr          (araddr),
  .biu_pad_arburst         (arburst),
  .biu_pad_arcache         (),
  .biu_pad_arid            (arid),
  .biu_pad_arlen           (arlen),
  .biu_pad_arlock          (),
  .biu_pad_arprot          (),
  .biu_pad_arsize          (arsize),
  .biu_pad_arvalid         (arvalid),
  .biu_pad_awaddr          (awaddr),
  .biu_pad_awburst         (awburst),
  .biu_pad_awcache         (),
  .biu_pad_awid            (awid),
  .biu_pad_awlen           (awlen),
  .biu_pad_awlock          (),
  .biu_pad_awprot          (),
  .biu_pad_awsize          (awsize),
  .biu_pad_awvalid         (awvalid),
  .biu_pad_bready          (bready),
  .biu_pad_rready          (rready),
  .biu_pad_wdata           (wdata),
  .biu_pad_wlast           (wlast),
  .biu_pad_wstrb           (wstrb),
  .biu_pad_wvalid          (wvalid),
  .core0_pad_halted        (),
  .core0_pad_lpmd_b        (),
  .core0_pad_retire        (retire),
  .core0_pad_retire_pc     (retire_pc),
  .cpu_debug_port          (),
  .pad_biu_arready         (arready),
  .pad_biu_awready         (awready),
  .pad_biu_bid             (bid),
  .pad_biu_bresp           (bresp),
  .pad_biu_bvalid          (bvalid),
  .pad_biu_rdata           (rdata),
  .pad_biu_rid             (rid),
  .pad_biu_rlast           (rlast),
  .pad_biu_rresp           (rresp),
  .pad_biu_rvalid          (rvalid),
  .pad_biu_wready          (wready),
  .pad_cpu_apb_base        (40'h4000000000),
  .pad_cpu_rst_b           (rst_b),
  .pad_cpu_rvba            (rvba),
  .pad_cpu_sys_cnt         (sys_cnt),
  .pad_plic_int_cfg        (240'b0),
  .pad_plic_int_vld        (240'b0),
  .pad_tdt_dm_core_unavail (1'b0),
  .pad_yy_dft_clk_rst_b    (1'b1),
  .pad_yy_icg_scan_en      (1'b0),
  .pad_yy_mbist_mode       (1'b0),
  .pad_yy_scan_enable      (1'b0),
  .pad_yy_scan_mode        (1'b0),
  .pad_yy_scan_rst_b       (1'b1),
  .pll_core_cpuclk         (clk),
  .sys_apb_clk             (sys_apb_clk),
  .sys_apb_rst_b           (rst_b),
  .pad_tdt_dm_arready      (1'b0),
  .pad_tdt_dm_awready      (1'b0),
  .pad_tdt_dm_bid          (4'b0),
  .pad_tdt_dm_bresp        (2'b0),
  .pad_tdt_dm_bvalid       (1'b0),
  .pad_tdt_dm_rdata        (128'b0),
  .pad_tdt_dm_rid          (4'b0),
  .pad_tdt_dm_rlast        (1'b0),
  .pad_tdt_dm_rresp        (2'b0),
  .pad_tdt_dm_rvalid       (1'b0),
  .pad_tdt_dm_wready       (1'b0),
  .tdt_dm_pad_araddr       (),
  .tdt_dm_pad_arburst      (),
  .tdt_dm_pad_arcache      (),
  .tdt_dm_pad_arid         (),
  .tdt_dm_pad_arlen        (),
  .tdt_dm_pad_arlock       (),
  .tdt_dm_pad_arprot       (),
  .tdt_dm_pad_arsize       (),
  .tdt_dm_pad_arvalid      (),
  .tdt_dm_pad_awaddr       (),
  .tdt_dm_pad_awburst      (),
  .tdt_dm_pad_awcache      (),
  .tdt_dm_pad_awid         (),
  .tdt_dm_pad_awlen        (),
  .tdt_dm_pad_awlock       (),
  .tdt_dm_pad_awprot       (),
  .tdt_dm_pad_awsize       (),
  .tdt_dm_pad_awvalid      (),
  .tdt_dm_pad_bready       (),
  .tdt_dm_pad_rready       (),
  .tdt_dm_pad_wdata        (),
  .tdt_dm_pad_wlast        (),
  .tdt_dm_pad_wstrb        (),
  .tdt_dm_pad_wvalid       (),
  .tdt_dm_pad_hartreset_n  (),
  .tdt_dm_pad_ndmreset_n   (),
  .tdt_dmi_paddr           (12'b0),
  .tdt_dmi_penable         (1'b0),
  .tdt_dmi_prdata          (),
  .tdt_dmi_pready          (),
  .tdt_dmi_psel            (1'b0),
  .tdt_dmi_pslverr         (),
  .tdt_dmi_pwdata          (32'b0),
  .tdt_dmi_pwrite          (1'b0)
);
/* verilator lint_on PINCONNECTEMPTY */

endmodule
