// SPDX-FileCopyrightText: 2026 HI-REST and the HFIM contributors
// SPDX-License-Identifier: MIT
//
// hfim-rtl-rocket4: HFIM's Verilator testbench for four Rocket cores,
// protocol 1 (PROTOCOL.md, rocket4).
//
// The model is Rocket Chip's own TestHarness (designs/rocket4/verilog): the
// 4-core system, its DRAM (SimAXIMem, a Verilog array) and a 4 KiB MMIO
// memory at 0x60000000 that holds the UART and the exit device. The
// testbench writes the program into the DRAM array before reset, watches
// the MMIO memory's write port, each core's write-back stage and the
// DRAM's write port before every rising edge, and writes a fault into one
// of the four integer register files right after a rising edge.
//
//   0x00010000  boot ROM: every core jumps to 0x80000000, a0 = mhartid
//   0x60000000  UART (16550 subset, reg-shift 2): THR bytes go to "uart", LSR reads 0x60
//   0x60000800  sifive_test: 0x5555 pass, (code<<16)|0x3333 fail
//   0x80000000  DRAM (the design's size)
//
// The run ends at the exit device's write, a trap (any exception without
// --crash-addr; with it, only before the core has a handler), the
// retirement of --crash-addr or of --exit-addr by any core, or
// --max-cycles.
//
//   hfim-rtl-rocket4 --program <elf|-> [--max-cycles N] [--init-addr A] [--exit-addr A]
//                    [--crash-addr A] [--observe ADDR:SIZE]... [--fault TARGET:BIT:CYCLE:bitflip]
//                    [--arrival-addr A] [--dcache-check] [--checkpoints-out <file|-> [--checkpoint-count N]]
//                    [--checkpoints <file|-> [--early-stop M]] [--gprs] [--trace-retire]
//   hfim-rtl-rocket4 --batch --program <elf|-> [...] [--checkpoints <file|-> [--early-stop M]]
//   hfim-rtl-rocket4 --list-targets
//
// Cycle 0 is the first rising edge with reset low (after 40 reset cycles).

#include "VTestHarness.h"
#include "VTestHarness___024root.h"
#include "verilated.h"

#include "checkpoint.h"

#include <elf.h>

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

// The debug module's transport (SimDTM): idle. HFIM drives no debugger;
// rocket-chip's SimDTM.cc (fesvr) is not linked.
extern "C" int debug_tick(unsigned char* debug_req_valid, unsigned char debug_req_ready, int* debug_req_bits_addr,
                          int* debug_req_bits_op, int* debug_req_bits_data, unsigned char debug_resp_valid,
                          unsigned char* debug_resp_ready, int debug_resp_bits_resp, int debug_resp_bits_data) {
    (void)debug_req_ready;
    (void)debug_resp_valid;
    (void)debug_resp_bits_resp;
    (void)debug_resp_bits_data;
    *debug_req_valid = 0;
    *debug_req_bits_addr = 0;
    *debug_req_bits_op = 0;
    *debug_req_bits_data = 0;
    *debug_resp_ready = 1;
    return 0;
}

static const int PROTOCOL = 1;
static const int CORES = 4;
static const int REGS = 31;  // x1..x31; xN is Memory[31 - N]
static const int RESET_CYCLES = 40;
static const uint64_t DRAM_BASE = 0x80000000ull;
static const uint64_t MMIO_BASE = 0x60000000ull;
static const uint64_t EXIT_ADDR = 0x60000800ull;  // MMIO word 256
static const uint64_t LINE = 64;
static const int SETS = 64, WAYS = 8;
static const int FULL_CHECKS = 3;          // whole-state comparisons a run (G0)
static const size_t MAX_ARRIVALS = 65536;
static const uint64_t FIRST_EVERY = 65536;  // the checkpoints' first interval
static const char* TILE_NAME[CORES] = {"ldut.tile_prci_domain", "ldut.tile_prci_domain_1", "ldut.tile_prci_domain_2",
                                       "ldut.tile_prci_domain_3"};

// -- the model's variables the testbench reads (designs/rocket4/rocket4.vlt) --

#define ROOT_T VTestHarness___024root
#define R(x) TestHarness__DOT__##x
#define TILE_V(x) R(ldut__DOT__tile_prci_domain__DOT__element_reset_domain_rockettile__DOT__##x)
#define TYPE_OF(x) decltype(&std::declval<ROOT_T&>().x)

using DramT = std::remove_reference<decltype(std::declval<ROOT_T&>().R(mem__DOT__srams__DOT__mem_ext__DOT__Memory))>::type;
static const uint64_t DRAM_WORDS = sizeof(DramT) / 8;
static const uint64_t DRAM_BYTES = DRAM_WORDS * 8;

struct CoreRef {
    TYPE_OF(TILE_V(core__DOT__rf_ext__DOT__Memory)) rf;
    TYPE_OF(TILE_V(core__DOT__wb_valid)) wb_valid;
    TYPE_OF(TILE_V(core__DOT__wb_xcpt)) wb_xcpt;
    TYPE_OF(TILE_V(core__DOT__csr__DOT__io_cause)) wb_cause;
    TYPE_OF(TILE_V(core__DOT__wb_reg_pc)) wb_pc;
    TYPE_OF(TILE_V(core__DOT__wb_reg_valid)) wb_reg_valid;
    TYPE_OF(TILE_V(core__DOT__csr__DOT__reg_mtvec)) mtvec;
    TYPE_OF(TILE_V(dcache__DOT__rockettile_dcache_tag_array_ext__DOT__Memory)) tag;
    TYPE_OF(TILE_V(dcache__DOT__data__DOT__rockettile_dcache_data_arrays_0_ext__DOT__Memory)) data;
    TYPE_OF(TILE_V(dcache__DOT__release_ack_wait)) release_ack_wait;
    TYPE_OF(TILE_V(dcache__DOT__release_ack_addr)) release_ack_addr;
    TYPE_OF(TILE_V(dcache__DOT__pstore1_held)) pstore1_held;
    TYPE_OF(TILE_V(dcache__DOT__pstore1_addr)) pstore1_addr;
    TYPE_OF(TILE_V(dcache__DOT__pstore1_data)) pstore1_data;
    TYPE_OF(TILE_V(dcache__DOT__pstore1_mask)) pstore1_mask;
    TYPE_OF(TILE_V(dcache__DOT__pstore2_valid)) pstore2_valid;
    TYPE_OF(TILE_V(dcache__DOT__pstore2_addr)) pstore2_addr;
    TYPE_OF(TILE_V(dcache__DOT__pstore2_storegen_mask)) pstore2_mask;
    TYPE_OF(TILE_V(dcache__DOT__pstore2_storegen_data_r)) pstore2_data[8];
    TYPE_OF(TILE_V(dcache__DOT__pstore_drain)) drain;
    TYPE_OF(TILE_V(dcache__DOT__dataArb_io_in_0_bits_wdata)) drain_data;
    TYPE_OF(TILE_V(dcache__DOT__dataArb_io_in_0_bits_eccMask)) drain_mask;
    TYPE_OF(R(ldut__DOT__tile_prci_domain__DOT__auto_tl_master_clock_xing_out_a_valid)) a_valid;
    TYPE_OF(R(ldut__DOT__tile_prci_domain__DOT__auto_tl_master_clock_xing_out_a_ready)) a_ready;
    TYPE_OF(R(ldut__DOT__tile_prci_domain__DOT__auto_tl_master_clock_xing_out_a_bits_address)) a_addr;
    TYPE_OF(R(ldut__DOT__tile_prci_domain__DOT__auto_tl_master_clock_xing_out_a_bits_opcode)) a_opcode;
};

#define TILE_OF(t, x) R(ldut__DOT__##t##__DOT__element_reset_domain_rockettile__DOT__##x)
#define FILL(k, t)                                                                                        \
    do {                                                                                                  \
        CoreRef& c = m.core[k];                                                                           \
        c.rf = &r->TILE_OF(t, core__DOT__rf_ext__DOT__Memory);                                            \
        c.wb_valid = &r->TILE_OF(t, core__DOT__wb_valid);                                                 \
        c.wb_xcpt = &r->TILE_OF(t, core__DOT__wb_xcpt);                                                   \
        c.wb_cause = &r->TILE_OF(t, core__DOT__csr__DOT__io_cause);                                             \
        c.wb_pc = &r->TILE_OF(t, core__DOT__wb_reg_pc);                                                   \
        c.wb_reg_valid = &r->TILE_OF(t, core__DOT__wb_reg_valid);                                         \
        c.mtvec = &r->TILE_OF(t, core__DOT__csr__DOT__reg_mtvec);                                         \
        c.tag = &r->TILE_OF(t, dcache__DOT__rockettile_dcache_tag_array_ext__DOT__Memory);                \
        c.data = &r->TILE_OF(t, dcache__DOT__data__DOT__rockettile_dcache_data_arrays_0_ext__DOT__Memory); \
        c.release_ack_wait = &r->TILE_OF(t, dcache__DOT__release_ack_wait);                               \
        c.release_ack_addr = &r->TILE_OF(t, dcache__DOT__release_ack_addr);                               \
        c.pstore1_held = &r->TILE_OF(t, dcache__DOT__pstore1_held);                                       \
        c.pstore1_addr = &r->TILE_OF(t, dcache__DOT__pstore1_addr);                                       \
        c.pstore1_data = &r->TILE_OF(t, dcache__DOT__pstore1_data);                                       \
        c.pstore1_mask = &r->TILE_OF(t, dcache__DOT__pstore1_mask);                                       \
        c.pstore2_valid = &r->TILE_OF(t, dcache__DOT__pstore2_valid);                                     \
        c.pstore2_addr = &r->TILE_OF(t, dcache__DOT__pstore2_addr);                                       \
        c.pstore2_mask = &r->TILE_OF(t, dcache__DOT__pstore2_storegen_mask);                              \
        c.pstore2_data[0] = &r->TILE_OF(t, dcache__DOT__pstore2_storegen_data_r);                         \
        c.pstore2_data[1] = &r->TILE_OF(t, dcache__DOT__pstore2_storegen_data_r_1);                       \
        c.pstore2_data[2] = &r->TILE_OF(t, dcache__DOT__pstore2_storegen_data_r_2);                       \
        c.pstore2_data[3] = &r->TILE_OF(t, dcache__DOT__pstore2_storegen_data_r_3);                       \
        c.pstore2_data[4] = &r->TILE_OF(t, dcache__DOT__pstore2_storegen_data_r_4);                       \
        c.pstore2_data[5] = &r->TILE_OF(t, dcache__DOT__pstore2_storegen_data_r_5);                       \
        c.pstore2_data[6] = &r->TILE_OF(t, dcache__DOT__pstore2_storegen_data_r_6);                       \
        c.pstore2_data[7] = &r->TILE_OF(t, dcache__DOT__pstore2_storegen_data_r_7);                       \
        c.drain = &r->TILE_OF(t, dcache__DOT__pstore_drain);                                              \
        c.drain_data = &r->TILE_OF(t, dcache__DOT__dataArb_io_in_0_bits_wdata);                           \
        c.drain_mask = &r->TILE_OF(t, dcache__DOT__dataArb_io_in_0_bits_eccMask);                         \
        c.a_valid = &r->R(ldut__DOT__##t##__DOT__auto_tl_master_clock_xing_out_a_valid);                  \
        c.a_ready = &r->R(ldut__DOT__##t##__DOT__auto_tl_master_clock_xing_out_a_ready);                  \
        c.a_addr = &r->R(ldut__DOT__##t##__DOT__auto_tl_master_clock_xing_out_a_bits_address);           \
        c.a_opcode = &r->R(ldut__DOT__##t##__DOT__auto_tl_master_clock_xing_out_a_bits_opcode);          \
    } while (0)

// The broadcast hub's four trackers: a line one of them is busy with may be
// on its way between a core and the DRAM.
#define HUB(n, x) R(ldut__DOT__coh_wrapper__DOT__broadcast_1__DOT__TLBroadcastTracker##n##__DOT__##x)
struct HubRef {
    TYPE_OF(HUB(, got_e)) got_e;
    TYPE_OF(HUB(, sent_d)) sent_d;
    TYPE_OF(HUB(, address)) address;
};

static void usage_error(const std::string& msg) {
    fprintf(stderr, "error: %s\n", msg.c_str());
    exit(2);
}

// A fault the testbench cannot run: a usage error in the one-fault mode, an
// error line in batch mode.
struct BadFault : std::runtime_error {
    using std::runtime_error::runtime_error;
};

static std::string hex64(uint64_t v) {
    char b[24];
    snprintf(b, sizeof b, "0x%llx", (unsigned long long)v);
    return b;
}

static std::string json_str(const std::string& s) {
    std::string o = "\"";
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') {
            o += '\\';
            o += (char)c;
        } else if (c < 0x20 || c >= 0x7f) {
            char b[8];
            snprintf(b, sizeof b, "\\u%04x", c);
            o += b;
        } else {
            o += (char)c;
        }
    }
    return o + "\"";
}

static std::string num(long long v) { return v < 0 ? std::string("null") : std::to_string(v); }

static inline uint64_t mix(uint64_t x) {
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdull;
    x ^= x >> 33;
    x *= 0xc4ceb9fe1a85ec53ull;
    x ^= x >> 33;
    return x;
}
// A DRAM word's share of the DRAM hash: a sum over the words that are not
// zero, kept up to date from the write port.
static inline uint64_t wordh(uint64_t i, uint64_t v) { return v ? mix(i * 0x9e3779b97f4a7c15ull ^ mix(v)) : 0; }

// -- the model ---------------------------------------------------------------

// A new model at reset: the register files and the caches are not reset, so
// the batch mode builds the context and the model again for every fault.
struct Sim {
    std::unique_ptr<VerilatedContext> ctx;
    std::unique_ptr<VTestHarness> top;
    ROOT_T* r = nullptr;
    CoreRef core[CORES];
    HubRef hub[4];
    Sim() : ctx(std::make_unique<VerilatedContext>()) {
        ctx->threads(1);
        top = std::make_unique<VTestHarness>(ctx.get());
        r = top->rootp;
        Sim& m = *this;
        FILL(0, tile_prci_domain);
        FILL(1, tile_prci_domain_1);
        FILL(2, tile_prci_domain_2);
        FILL(3, tile_prci_domain_3);
        hub[0] = HubRef{&r->HUB(, got_e), &r->HUB(, sent_d), &r->HUB(, address)};
        hub[1] = HubRef{&r->HUB(_1, got_e), &r->HUB(_1, sent_d), &r->HUB(_1, address)};
        hub[2] = HubRef{&r->HUB(_2, got_e), &r->HUB(_2, sent_d), &r->HUB(_2, address)};
        hub[3] = HubRef{&r->HUB(_3, got_e), &r->HUB(_3, sent_d), &r->HUB(_3, address)};
        top->clock = 0;
        top->reset = 1;
    }
    ~Sim() {
        top->final();
        top.reset();
        ctx.reset();
    }
    DramT& dram() { return r->R(mem__DOT__srams__DOT__mem_ext__DOT__Memory); }
    uint64_t gpr(int k, int n) const { return (*core[k].rf)[31 - n]; }
};

#define DW(x) m.r->R(mem__DOT__srams__DOT__mem_ext__DOT__##x)
#define MW(x) m.r->R(mmio_mem__DOT__srams__DOT__mem_ext__DOT__##x)

// -- targets -----------------------------------------------------------------

static std::string target_name(int k, int n) {
    return std::string(TILE_NAME[k]) + ".element_reset_domain_rockettile.core.rf_ext.Memory[" +
           std::to_string(31 - n) + "]";
}

// The target list as share/rocket4/targets.json holds it: a JSON array, one
// target a line (the other designs' layout).
static int list_targets() {
    printf("[");
    for (int k = 0; k < CORES; k++)
        for (int n = 1; n <= REGS; n++)
            printf("%s\n {\"name\": %s, \"width\": 64, \"kind\": \"flop\", \"core\": %d, \"arch_reg\": \"x%d\"}",
                   k || n > 1 ? "," : "", json_str(target_name(k, n)).c_str(), k, n);
    printf("\n]\n");
    return 0;
}

// -- fault -------------------------------------------------------------------

struct Fault {
    bool on = false;
    std::string name;
    int core = 0, reg = 0, bit = 0;
    long long cycle = 0;
    bool applied = false;
    uint64_t before = 0, after = 0;
    long long instret = -1;
    // --unflip-after N (a diagnosis of when a register is read, not used by
    // HFIM): the bit is XORed back right after the rising edge of cycle + N.
    long long unflip = 0;
};

static Fault parse_fault(const std::string& spec) {
    std::vector<std::string> parts;
    std::stringstream ss(spec);
    std::string p;
    while (std::getline(ss, p, ':')) parts.push_back(p);
    if (!parts.empty() && parts[0] == "memory") throw BadFault("rocket4 takes no memory faults: " + spec);
    if (parts.size() != 4) throw BadFault("--fault is TARGET:BIT:CYCLE:bitflip, got " + spec);
    Fault f;
    f.on = true;
    f.name = parts[0];
    f.reg = -1;
    for (int k = 0; k < CORES && f.reg < 0; k++)
        for (int n = 1; n <= REGS; n++)
            if (target_name(k, n) == f.name) {
                f.core = k;
                f.reg = n;
                break;
            }
    if (f.reg < 0) throw BadFault("no state element " + f.name);
    char* end = nullptr;
    errno = 0;
    long b = strtol(parts[1].c_str(), &end, 10);
    if (end == parts[1].c_str() || *end || b < 0 || b >= 64)
        throw BadFault("bit " + parts[1] + " outside " + f.name + " (width 64)");
    f.bit = (int)b;
    long long c = strtoll(parts[2].c_str(), &end, 10);
    if (end == parts[2].c_str() || *end || c < 0) throw BadFault("fault cycle must be >= 0, got " + parts[2]);
    f.cycle = c;
    if (parts[3] == "stuck0" || parts[3] == "stuck1") throw BadFault("rocket4 takes bit flips only, got " + parts[3]);
    if (parts[3] != "bitflip") throw BadFault("fault model must be bitflip, got " + parts[3]);
    return f;
}

// -- program -----------------------------------------------------------------

static std::vector<char> read_program(const std::string& path) {
    if (path == "-") {
        char line[32];
        char* end = nullptr;
        if (!fgets(line, sizeof line, stdin)) usage_error("--program -: no size line on stdin");
        long long n = strtoll(line, &end, 10);
        if (end == line || (*end != '\n' && *end != '\0') || n <= 0 || n > 256 * 1024 * 1024)
            usage_error("--program -: the first line of stdin must be the program's size in bytes");
        std::vector<char> img((size_t)n);
        if (fread(img.data(), 1, img.size(), stdin) != img.size())
            usage_error("--program -: stdin ended before " + std::to_string(n) + " bytes");
        return img;
    }
    std::ifstream f(path, std::ios::binary);
    if (!f) usage_error("cannot open program " + path);
    return std::vector<char>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

// Every PT_LOAD segment into the DRAM image; then, when the program leaves
// the first 12 bytes of the DRAM unloaded and its entry elsewhere, a jump
// there (auipc t0; addi t0; jalr x0, 0(t0)): the boot ROM sends every core
// to 0x80000000.
static uint64_t load_elf(const std::vector<char>& img, std::vector<uint8_t>& ram) {
    if (img.size() < sizeof(Elf64_Ehdr) || memcmp(img.data(), ELFMAG, SELFMAG) != 0)
        usage_error("the program is not an ELF");
    Elf64_Ehdr eh;
    memcpy(&eh, img.data(), sizeof eh);
    if (eh.e_ident[EI_CLASS] != ELFCLASS64 || eh.e_machine != EM_RISCV)
        usage_error("program is not a 64-bit RISC-V ELF");
    bool low = false;  // something loaded in [DRAM_BASE, DRAM_BASE + 12)
    for (int i = 0; i < eh.e_phnum; i++) {
        Elf64_Phdr ph;
        size_t off = eh.e_phoff + (size_t)i * eh.e_phentsize;
        if (off + sizeof ph > img.size()) usage_error("ELF program header out of file");
        memcpy(&ph, img.data() + off, sizeof ph);
        if (ph.p_type != PT_LOAD || ph.p_memsz == 0) continue;
        if (ph.p_paddr < DRAM_BASE || ph.p_paddr + ph.p_memsz > DRAM_BASE + DRAM_BYTES)
            usage_error("ELF segment at " + hex64(ph.p_paddr) + " lies outside the DRAM " + hex64(DRAM_BASE) + "-" +
                        hex64(DRAM_BASE + DRAM_BYTES - 1));
        if ((uint64_t)ph.p_offset + ph.p_filesz > img.size()) usage_error("ELF segment out of file");
        memcpy(ram.data() + (ph.p_paddr - DRAM_BASE), img.data() + ph.p_offset, ph.p_filesz);
        if (ph.p_paddr < DRAM_BASE + 12) low = true;
    }
    if (eh.e_entry < DRAM_BASE || eh.e_entry >= DRAM_BASE + DRAM_BYTES)
        usage_error("ELF entry " + hex64(eh.e_entry) + " is not in the DRAM");
    if (!low && eh.e_entry != DRAM_BASE) {
        int64_t d = (int64_t)(eh.e_entry - DRAM_BASE);
        uint32_t hi = (uint32_t)((d + 0x800) >> 12) & 0xfffff, lo = (uint32_t)(d & 0xfff);
        uint32_t ins[3] = {(hi << 12) | (5 << 7) | 0x17,                       // auipc t0, hi
                           (lo << 20) | (5 << 15) | (5 << 7) | 0x13,           // addi t0, t0, lo
                           (5 << 15) | 0x67};                                  // jalr x0, 0(t0)
        memcpy(ram.data(), ins, sizeof ins);
    }
    return eh.e_entry;
}

// -- the testbench's own state -------------------------------------------------

struct CoreCount {
    long long instret = 0, fim_init_cycle = -1, fim_init_instret = -1;
};

struct Bench {
    CoreCount core[CORES];
    long long fim_init_cycle = -1;
    int fim_init_core = -1;
    int putter = -1;  // the last core whose A channel put to the exit device
    uint32_t lcr = 0;
    uint64_t dram_hash = 0;
    std::string uart;
};

// How a run ended.
struct End {
    std::string status = "timeout", crash_reason;
    long long exit_code = -1, cycle = 0;
    int exit_core = -1;
};

// The cheap state compared first by early stop: the four register files,
// each write-back stage's PC and valid bit and the DRAM's hash.
static uint64_t cheap_hash(Sim& m, const Bench& b) {
    uint64_t h = b.dram_hash ^ 0x5bd1e995ull;
    for (int k = 0; k < CORES; k++) {
        for (int i = 0; i < REGS; i++) h = mix(h ^ (*m.core[k].rf)[i]) + (uint64_t)(i + 31 * k);
        h = mix(h ^ (uint64_t)*m.core[k].wb_pc ^ ((uint64_t)*m.core[k].wb_reg_valid << 63));
    }
    return h;
}

// A Bench as a checkpoint holds it, the cheap hash first.
static std::vector<uint8_t> bench_bytes(const Bench& b, uint64_t cheap) {
    hfim_ckpt::Writer w;
    w.put(cheap);
    for (const CoreCount& c : b.core) {
        w.put((int64_t)c.instret);
        w.put((int64_t)c.fim_init_cycle);
        w.put((int64_t)c.fim_init_instret);
    }
    w.put((int64_t)b.fim_init_cycle);
    w.put((int32_t)b.fim_init_core);
    w.put((int32_t)b.putter);
    w.put(b.lcr);
    w.put(b.dram_hash);
    w.str(b.uart);
    return w.b;
}

static Bench bench_from(const std::vector<uint8_t>& bytes, uint64_t* cheap = nullptr) {
    hfim_ckpt::Reader r(bytes);
    Bench b;
    uint64_t ch = r.get<uint64_t>();
    if (cheap) *cheap = ch;
    for (CoreCount& c : b.core) {
        c.instret = r.get<int64_t>();
        c.fim_init_cycle = r.get<int64_t>();
        c.fim_init_instret = r.get<int64_t>();
    }
    b.fim_init_cycle = r.get<int64_t>();
    b.fim_init_core = r.get<int32_t>();
    b.putter = r.get<int32_t>();
    b.lcr = r.get<uint32_t>();
    b.dram_hash = r.get<uint64_t>();
    b.uart = r.str();
    if (r.pos != bytes.size()) throw hfim_ckpt::BadCheckpoints("bytes after a checkpoint's testbench state");
    return b;
}

// The model's state, encoded: its 8-byte words that differ from `base`
// (checkpoint 0's state; with none, from zero), `[u32 index, u64 word]` in
// index order after the u64 length. The DRAM array is most of the state and
// most of it never changes, so a checkpoint holds what the run wrote.
static void encode(const std::vector<uint8_t>& raw, const std::vector<uint8_t>* base, std::vector<uint8_t>& out) {
    out.clear();
    uint64_t n = raw.size();
    out.insert(out.end(), reinterpret_cast<uint8_t*>(&n), reinterpret_cast<uint8_t*>(&n) + 8);
    size_t words = (raw.size() + 7) / 8;
    for (size_t i = 0; i < words; i++) {
        uint64_t v = 0, g = 0;
        size_t len = std::min<size_t>(8, raw.size() - 8 * i);
        memcpy(&v, raw.data() + 8 * i, len);
        if (base && 8 * i < base->size()) memcpy(&g, base->data() + 8 * i, std::min<size_t>(8, base->size() - 8 * i));
        if (v == g) continue;
        uint32_t idx = (uint32_t)i;
        out.insert(out.end(), reinterpret_cast<uint8_t*>(&idx), reinterpret_cast<uint8_t*>(&idx) + 4);
        out.insert(out.end(), reinterpret_cast<uint8_t*>(&v), reinterpret_cast<uint8_t*>(&v) + 8);
    }
}

static void decode(const std::vector<uint8_t>& enc, const std::vector<uint8_t>* base, std::vector<uint8_t>& raw) {
    if (enc.size() < 8 || (enc.size() - 8) % 12) throw hfim_ckpt::BadCheckpoints("a checkpoint's model is damaged");
    uint64_t n;
    memcpy(&n, enc.data(), 8);
    if (n > (1ull << 33)) throw hfim_ckpt::BadCheckpoints("a checkpoint's model is damaged");
    if (base) {
        if (base->size() != n) throw hfim_ckpt::BadCheckpoints("a checkpoint's model is of another size");
        raw = *base;
    } else {
        raw.assign(n, 0);
    }
    for (size_t p = 8; p < enc.size(); p += 12) {
        uint32_t idx;
        uint64_t v;
        memcpy(&idx, enc.data() + p, 4);
        memcpy(&v, enc.data() + p + 4, 8);
        if ((uint64_t)idx * 8 >= n) throw hfim_ckpt::BadCheckpoints("a checkpoint's model word out of range");
        memcpy(raw.data() + (size_t)idx * 8, &v, std::min<size_t>(8, n - (size_t)idx * 8));
    }
}

static uint64_t state_hash(const std::vector<uint8_t>& model, const std::vector<uint8_t>& bench) {
    return hfim_ckpt::hash_bytes(bench.data(), bench.size(), hfim_ckpt::hash_bytes(model.data(), model.size()));
}

struct Observe {
    uint64_t addr, size;
};

// What the run depends on besides the build: the DRAM at reset and the
// options that change a record.
static uint64_t run_key(const std::vector<uint8_t>& ram, long long init_addr, long long exit_addr,
                        long long crash_addr, const std::vector<Observe>& observe) {
    uint64_t h = hfim_ckpt::hash_bytes(ram.data(), ram.size());
    for (long long v : {init_addr, exit_addr, crash_addr}) h = hfim_ckpt::hash_bytes(&v, sizeof v, h);
    for (const Observe& o : observe) {
        h = hfim_ckpt::hash_bytes(&o.addr, sizeof o.addr, h);
        h = hfim_ckpt::hash_bytes(&o.size, sizeof o.size, h);
    }
    return h;
}

static std::vector<uint8_t> end_bytes(const End& e, const std::vector<uint8_t>& bench,
                                      const std::vector<uint8_t>& model, const std::string& observed) {
    hfim_ckpt::Writer w;
    w.str(e.status);
    w.str(e.crash_reason);
    w.put((int64_t)e.exit_code);
    w.put((int64_t)e.cycle);
    w.put((int32_t)e.exit_core);
    w.blob(bench);
    w.blob(model);
    w.str(observed);
    return w.b;
}

// The fault-free run's end, for a fault run's state_equal_at_end.
struct GoldenEnd {
    bool have = false;
    End end;
    std::vector<uint8_t> model, bench;  // the model as encode() against the run's base, the Bench
};

struct Run {
    std::vector<uint8_t> ram;  // the DRAM at reset, the program loaded
    long long max_cycles = 1000000;
    long long init_addr = -1, exit_addr = -1, crash_addr = -1, arrival_addr = -1;
    std::vector<Observe> observe;
    bool gprs = false, trace_retire = false, dcache_check = false;
    std::string checkpoints_out;
    size_t checkpoint_count = 64;
    bool checkpoints = false;
    hfim_ckpt::File ck;
    std::vector<uint8_t> base;  // checkpoint 0's model state, decoded
    long long early_stop = 0;
    End ck_end;
    std::vector<uint8_t> ck_end_bench, ck_end_model;
    std::string ck_end_observed;
    GoldenEnd golden;
};

static void load_checkpoints(Run& run, const std::string& path) {
    run.ck = hfim_ckpt::File::parse(hfim_ckpt::read_input(path));
    if (run.ck.build != hfim_ckpt::build_id())
        throw hfim_ckpt::BadCheckpoints("the checkpoints were taken by another build of the testbench");
    if (run.ck.key != run_key(run.ram, run.init_addr, run.exit_addr, run.crash_addr, run.observe))
        throw hfim_ckpt::BadCheckpoints(
            "the checkpoints are of another program or other --init-addr/--exit-addr/--crash-addr/--observe options");
    if (run.ck.cps.empty() || run.ck.cps[0].cycle != 0) throw hfim_ckpt::BadCheckpoints("no checkpoint at cycle 0");
    decode(run.ck.cps[0].model, nullptr, run.base);
    hfim_ckpt::Reader r(run.ck.end);
    run.ck_end.status = r.str();
    run.ck_end.crash_reason = r.str();
    run.ck_end.exit_code = r.get<int64_t>();
    run.ck_end.cycle = r.get<int64_t>();
    run.ck_end.exit_core = r.get<int32_t>();
    run.ck_end_bench = r.blob();
    run.ck_end_model = r.blob();
    run.ck_end_observed = r.str();
    if (r.pos != run.ck.end.size()) throw hfim_ckpt::BadCheckpoints("bytes after the golden's end");
    bench_from(run.ck_end_bench);
    for (const hfim_ckpt::Checkpoint& c : run.ck.cps) bench_from(c.bench);  // every one readable
    run.checkpoints = true;
}

static void checkpoints_from(Run& run, const std::string& path) {
    try {
        load_checkpoints(run, path);
    } catch (const hfim_ckpt::BadCheckpoints& e) {
        usage_error(e.what());
    }
}

// -- the D-caches ----------------------------------------------------------------

// Way w of set s: the tag (physical address bits 31:12) and the TileLink
// state (0 Nothing, 1 Branch, 2 Trunk, 3 Dirty), bits 22w to 22w + 21 of the
// tag array's word s.
static void tag_of(const CoreRef& c, int s, int w, uint32_t& tag, int& state) {
    const auto& word = (*c.tag)[s];
    uint32_t v = 0;
    for (int i = 0; i < 22; i++) {
        int b = 22 * w + i;
        v |= ((word[b / 32] >> (b % 32)) & 1u) << i;
    }
    tag = v & 0xfffff;
    state = (int)(v >> 20);
}

// Byte `i` (0-63) of the line in way w of set s.
static uint8_t line_byte(const CoreRef& c, int s, int w, int i) {
    const auto& word = (*c.data)[(s << 3) | (i >> 3)];
    int b = 64 * w + 8 * (i & 7);
    return (uint8_t)(word[b / 32] >> (b % 32));
}

static uint64_t dram_word(Sim& m, uint64_t i) { return m.dram()[i]; }
static uint8_t dram_byte(Sim& m, uint64_t off) { return (uint8_t)(dram_word(m, off >> 3) >> (8 * (off & 7))); }

// Where a load reads the DRAM line holding `addr` at the end: the core
// whose D-cache holds it Dirty (-1: the DRAM) and its way.
struct Holder {
    int core = -1, way = -1;
};

struct Lines {
    std::map<uint64_t, Holder> dirty;  // line address -> holder
    void scan(Sim& m) {
        dirty.clear();
        for (int k = 0; k < CORES; k++)
            for (int s = 0; s < SETS; s++)
                for (int w = 0; w < WAYS; w++) {
                    uint32_t tag;
                    int st;
                    tag_of(m.core[k], s, w, tag, st);
                    if (st != 3) continue;
                    uint64_t a = ((uint64_t)tag << 12) | ((uint64_t)s << 6);
                    // A line the core is writing back or answering a probe
                    // with is still Dirty in its tags, and its data array
                    // holds it, until the meta write that ends the release
                    // (no grant is taken meanwhile): it is read from there.
                    dirty[a] = Holder{k, w};
                }
    }
};

struct Pending {
    std::map<uint64_t, uint8_t> bytes;  // DRAM offset -> value
    int stores = 0, releases = 0;
};

// The stores each core has committed and not yet written into its data
// array: pstore2, then a held pstore1 (older first); and the lines on their
// way (a core releasing one, a busy hub tracker).
static Pending pending(Sim& m, const std::vector<Observe>& observe) {
    Pending p;
    auto observed = [&](uint64_t a, uint64_t n) {
        for (const Observe& o : observe)
            if (a < o.addr + o.size && o.addr < a + n) return true;
        return false;
    };
    for (int k = 0; k < CORES; k++) {
        CoreRef& c = m.core[k];
        auto lay = [&](uint64_t addr, uint64_t data, uint32_t mask) {
            uint64_t a = addr & ~7ull;
            if (a < DRAM_BASE || a + 8 > DRAM_BASE + DRAM_BYTES) return;
            bool hit = false;
            for (int i = 0; i < 8; i++)
                if (mask & (1u << i)) {
                    p.bytes[a - DRAM_BASE + i] = (uint8_t)(data >> (8 * i));
                    hit |= observed(a + i, 1);
                }
            p.stores += hit;
        };
        if (*c.pstore2_valid) {
            uint64_t d = 0;
            for (int i = 0; i < 8; i++) d |= (uint64_t)*c.pstore2_data[i] << (8 * i);
            lay(*c.pstore2_addr, d, *c.pstore2_mask);
        }
        if (*c.pstore1_held) lay(*c.pstore1_addr, *c.pstore1_data, *c.pstore1_mask);
        // After that meta write the line is Nothing and its data is on its
        // way to the DRAM (a voluntary release goes through the hub as a put)
        // until the ReleaseAck: release_ack_wait, on release_ack_addr.
        if (*c.release_ack_wait && observed((uint64_t)*c.release_ack_addr & ~(LINE - 1), LINE)) p.releases++;
    }
    // A probe's answer goes through one of the hub's trackers, busy until done.
    for (const HubRef& h : m.hub)
        if (!(*h.got_e && *h.sent_d) && observed((uint64_t)*h.address & ~(LINE - 1), LINE)) p.releases++;
    return p;
}

static uint8_t coherent_byte(Sim& m, const Lines& lines, const Pending& p, uint64_t addr) {
    uint64_t off = addr - DRAM_BASE;
    auto pb = p.bytes.find(off);
    if (pb != p.bytes.end()) return pb->second;
    auto it = lines.dirty.find(addr & ~(LINE - 1));
    if (it != lines.dirty.end())
        return line_byte(m.core[it->second.core], (int)((addr >> 6) & (SETS - 1)), it->second.way, (int)(addr & 63));
    return dram_byte(m, off);
}

static std::string observed_json(Sim& m, const std::vector<Observe>& observe) {
    Lines lines;
    lines.scan(m);
    Pending p = pending(m, observe);
    std::string o = "{";
    for (size_t i = 0; i < observe.size(); i++) {
        std::string hex;
        for (uint64_t a = observe[i].addr; a < observe[i].addr + observe[i].size; a++) {
            char b[4];
            snprintf(b, sizeof b, "%02x", coherent_byte(m, lines, p, a));
            hex += b;
        }
        o += (i ? ", " : "") + json_str(hex64(observe[i].addr)) + ": " + json_str(hex);
    }
    o += "}";
    if (p.stores || p.releases)
        o += ", \"observed_pending\": {\"stores\": " + std::to_string(p.stores) +
             ", \"releases\": " + std::to_string(p.releases) + "}";
    return o;
}

// --dcache-check: every valid line of each D-cache against what it should
// hold (a clean one the DRAM, a dirty one the cores' stores applied to the
// DRAM at reset), and every stored byte read as `observed` reads it.
static std::string dcache_check(Sim& m, const std::vector<uint8_t>& image, const std::vector<uint8_t>& stored) {
    long long tv = 0, tc = 0, td = 0, te = 0;
    std::string per;
    for (int k = 0; k < CORES; k++) {
        long long v = 0, cl = 0, di = 0, eq = 0;
        for (int s = 0; s < SETS; s++)
            for (int w = 0; w < WAYS; w++) {
                uint32_t tag;
                int st;
                tag_of(m.core[k], s, w, tag, st);
                if (!st) continue;
                uint64_t a = ((uint64_t)tag << 12) | ((uint64_t)s << 6);
                if (a < DRAM_BASE || a + LINE > DRAM_BASE + DRAM_BYTES) continue;
                v++;
                bool dirty = st == 3;
                (dirty ? di : cl)++;
                bool same = true;
                for (int i = 0; i < 64 && same; i++) {
                    uint64_t off = a - DRAM_BASE + i;
                    same = line_byte(m.core[k], s, w, i) == (dirty ? image[off] : dram_byte(m, off));
                }
                eq += same;
            }
        per += std::string(k ? ", " : "") + "{\"valid\": " + std::to_string(v) + ", \"clean\": " + std::to_string(cl) +
               ", \"dirty\": " + std::to_string(di) + ", \"equal\": " + std::to_string(eq) + "}";
        tv += v, tc += cl, td += di, te += eq;
    }
    Lines lines;
    lines.scan(m);
    Pending p = pending(m, {});
    long long bytes = 0, same = 0;
    for (uint64_t off = 0; off < stored.size(); off++) {
        if (!stored[off]) continue;
        bytes++;
        same += coherent_byte(m, lines, p, DRAM_BASE + off) == image[off];
    }
    return "{\"valid\": " + std::to_string(tv) + ", \"clean\": " + std::to_string(tc) + ", \"dirty\": " +
           std::to_string(td) + ", \"equal\": " + std::to_string(te) + ", \"stored\": {\"bytes\": " +
           std::to_string(bytes) + ", \"equal\": " + std::to_string(same) + "}, \"cores\": [" + per + "]}";
}

// -- one run -----------------------------------------------------------------

static const char* cause_name(uint64_t v) {
    switch (v) {
        case 0: return "instruction address misaligned";
        case 1: return "instruction access fault";
        case 2: return "illegal instruction";
        case 3: return "breakpoint";
        case 4: return "load address misaligned";
        case 5: return "load access fault";
        case 6: return "store address misaligned";
        case 7: return "store access fault";
        case 8: return "ecall from U-mode";
        case 9: return "ecall from S-mode";
        case 11: return "ecall from M-mode";
        case 12: return "instruction page fault";
        case 13: return "load page fault";
        case 15: return "store page fault";
        default: return "exception";
    }
}

static std::string record(const Run& run, const End& end, const Bench& b, const Fault& fault,
                          const std::string& observed, const std::string& extra, const std::string& gprs,
                          const std::string& golden, const std::string& checkpoint, int equal) {
    std::string o = "{\"protocol\": " + std::to_string(PROTOCOL) + ", \"status\": " + json_str(end.status);
    o += ", \"crash_reason\": " + (end.crash_reason.empty() ? std::string("null") : json_str(end.crash_reason));
    o += ", \"exit_code\": " + (end.status == "completed" ? std::to_string(end.exit_code) : std::string("null"));
    o += ", \"cycles\": " + std::to_string(end.cycle);
    o += ", \"max_cycles\": " + std::to_string(run.max_cycles);
    o += ", \"fim_init_cycle\": " + num(b.fim_init_cycle);
    o += ", \"mmio_result\": null";
    o += ", \"fim_init_core\": " + num(b.fim_init_core);
    o += ", \"exit_core\": " + num(end.exit_core);
    o += ", \"cores\": [";
    for (int k = 0; k < CORES; k++)
        o += std::string(k ? ", " : "") + "{\"core\": " + std::to_string(k) + ", \"instret\": " +
             std::to_string(b.core[k].instret) + ", \"fim_init_cycle\": " + num(b.core[k].fim_init_cycle) +
             ", \"fim_init_instret\": " + num(b.core[k].fim_init_instret) + "}";
    o += "]";
    o += ", \"uart\": " + json_str(b.uart);
    o += ", \"observed\": " + observed;
    o += extra;
    if (!gprs.empty()) o += ", \"gprs\": " + gprs;
    o += ", \"fault\": ";
    if (!fault.on) {
        o += "null";
    } else {
        o += "{\"target\": " + json_str(fault.name) + ", \"bit\": " + std::to_string(fault.bit) +
             ", \"cycle\": " + std::to_string(fault.cycle) + ", \"model\": \"bitflip\", \"width\": 64" +
             ", \"core\": " + std::to_string(fault.core) + ", \"arch_reg\": \"x" + std::to_string(fault.reg) + "\"";
        o += std::string(", \"applied\": ") + (fault.applied ? "true" : "false");
        if (fault.applied)
            o += ", \"before\": " + json_str(hex64(fault.before)) + ", \"after\": " + json_str(hex64(fault.after)) +
                 ", \"reapplied\": 0, \"instret\": " + std::to_string(fault.instret);
        o += std::string(", \"state_equal_at_end\": ") + (equal ? "true" : "false") + "}";
    }
    o += golden;
    if (!checkpoint.empty()) o += ", \"checkpoint\": " + checkpoint;
    o += "}";
    return o;
}

static std::string gprs_json(Sim& m) {
    std::string o = "[";
    for (int k = 0; k < CORES; k++) {
        o += k ? ", {" : "{";
        for (int n = 1; n <= REGS; n++)
            o += (n > 1 ? ", " : "") + json_str("x" + std::to_string(n)) + ": " + json_str(hex64(m.gpr(k, n)));
        o += "}";
    }
    return o + "]";
}

// The DRAM array from the program, and the DRAM hash of it.
static uint64_t load_dram(Sim& m, const std::vector<uint8_t>& ram) {
    DramT& d = m.dram();
    uint64_t h = 0;
    for (uint64_t i = 0; i < DRAM_WORDS; i++) {
        uint64_t v;
        memcpy(&v, ram.data() + 8 * i, 8);
        d[i] = v;
        h += wordh(i, v);
    }
    return h;
}

// The UART's LSR (MMIO word 2, bits 39:32): THR empty, line idle.
static void force_lsr(Sim& m) {
    auto& w = MW(Memory)[2];
    w = (w & ~(0xffull << 32)) | (0x60ull << 32);
}

// Whether the checkpoint file's golden end is this run's: the golden ended
// before this run's --max-cycles, and not by its own --max-cycles (a golden
// that timed out at a smaller limit says nothing of how the program ends:
// unknown, so no early stop, and the fault-free end is run here instead).
static bool golden_known(const Run& run) {
    return run.checkpoints && run.ck_end.status != "timeout" && run.ck_end.cycle < run.max_cycles;
}

// One run on `m`; its JSON record. From reset, or with --checkpoints from the
// golden's last checkpoint at or before the fault's cycle. With `out` (a run
// without a fault) also its end, as a fault run compares it.
static std::string simulate(const Run& run, Fault& fault, Sim& m, GoldenEnd* out = nullptr) {
    VTestHarness* top = m.top.get();
    const long long max_cycles = run.max_cycles;
    Bench b;
    End end;
    const bool recording = !run.checkpoints_out.empty();
    hfim_ckpt::Recorder rec;
    rec.most = run.checkpoint_count;
    // The interval starts at FIRST_EVERY cycles, not 1: a save copies the
    // whole model (the 256 MiB DRAM array among it, about 0.6 s).
    rec.file.every = FIRST_EVERY;
    std::vector<uint8_t> base;  // a golden's checkpoint 0 (or, without --checkpoints, the run's own model at cycle 0)
    hfim_ckpt::MemSave saver;
    std::vector<uint8_t> raw, enc, bench;
    long long cycle = -RESET_CYCLES;
    long long restored = -1, compared = 0, full = 0, cut = -1, compare_left = 0, full_left = FULL_CHECKS;

    b.dram_hash = load_dram(m, run.ram);
    force_lsr(m);
    top->reset = 1;
    top->clock = 0;
    top->eval();
    if (run.checkpoints && fault.on) {
        const hfim_ckpt::Checkpoint* c = run.ck.at_or_before(fault.cycle);
        if (c && c->cycle < max_cycles) {
            if (c->cycle == 0) raw = run.base;
            else decode(c->model, &run.base, raw);
            hfim_ckpt::restore_model(*top, raw);
            b = bench_from(c->bench);
            cycle = restored = c->cycle;
        }
        if (golden_known(run)) compare_left = run.early_stop;
    }

    // --dcache-check: the DRAM with every store a core wrote into its data
    // array applied in order, and the bytes stored.
    std::vector<uint8_t> image, stored;
    if (run.dcache_check) {
        image = run.ram;
        stored.assign(DRAM_BYTES, 0);
    }
    std::string arrivals;
    size_t n_arrivals = 0;
    bool truncated = false;

    while (cycle < max_cycles) {
        if (cycle >= 0 && recording && rec.due(cycle)) {
            hfim_ckpt::Checkpoint c;
            c.cycle = cycle;
            saver.save(*top, raw);
            if (cycle == 0) base = raw;
            encode(raw, cycle == 0 ? nullptr : &base, c.model);
            c.bench = bench_bytes(b, cheap_hash(m, b));
            c.hash = state_hash(c.model, c.bench);
            rec.add(std::move(c));
        } else if (compare_left > 0 && fault.applied && cycle > fault.cycle && (uint64_t)cycle % run.ck.every == 0) {
            const hfim_ckpt::Checkpoint* g = run.ck.at(cycle);
            if (!g) {
                compare_left = 0;  // the golden had ended by now
            } else {
                compare_left--;
                compared++;
                // The cheap state first; the whole state, byte for byte, only
                // when it is equal and at most FULL_CHECKS times a run.
                uint64_t gc = 0;
                bench_from(g->bench, &gc);
                uint64_t ch = cheap_hash(m, b);
                if (ch == gc && full_left > 0) {
                    full_left--;
                    full++;
                    saver.save(*top, raw);
                    encode(raw, &run.base, enc);
                    if (enc == g->model) {
                        bench = bench_bytes(b, ch);
                        if (bench == g->bench && state_hash(enc, bench) == g->hash) {
                            cut = cycle;
                            break;
                        }
                    }
                }
            }
        }

        top->reset = cycle < 0;
        // What this rising edge does, read before it: the retirements and
        // traps of the write-back stages, the DRAM's and the MMIO memory's
        // writes, the A channels' puts and the data arrays' store drains.
        bool wbv[CORES] = {false, false, false, false}, xcpt[CORES] = {false, false, false, false};
        uint64_t pc[CORES] = {0, 0, 0, 0}, cause[CORES] = {0, 0, 0, 0};
        uint32_t mtvec[CORES] = {0, 0, 0, 0};
        bool mmio = false;
        uint64_t mmio_addr = 0, mmio_data = 0;
        uint32_t mmio_mask = 0;
        if (cycle >= 0) {
            if (DW(W0_en)) {
                uint64_t a = DW(W0_addr), old = m.dram()[a], d = DW(W0_data), nw = old;
                uint32_t mk = DW(W0_mask);
                for (int i = 0; i < 8; i++)
                    if (mk >> i & 1) nw = (nw & ~(0xffull << 8 * i)) | (d & (0xffull << 8 * i));
                b.dram_hash += wordh(a, nw) - wordh(a, old);
            }
            if (MW(W0_en)) {
                mmio = true;
                mmio_addr = (uint64_t)MW(W0_addr);
                mmio_data = MW(W0_data);
                mmio_mask = MW(W0_mask);
            }
            for (int k = 0; k < CORES; k++) {
                CoreRef& c = m.core[k];
                wbv[k] = *c.wb_valid;
                xcpt[k] = *c.wb_xcpt;
                pc[k] = *c.wb_pc;
                cause[k] = *c.wb_cause;
                mtvec[k] = *c.mtvec;
                if (*c.a_valid && *c.a_ready && (*c.a_opcode == 0 || *c.a_opcode == 1) &&
                    ((uint64_t)*c.a_addr & ~7ull) == EXIT_ADDR)
                    b.putter = k;
                if (run.dcache_check && *c.drain) {
                    uint64_t a = (*c.pstore2_valid ? (uint64_t)*c.pstore2_addr : (uint64_t)*c.pstore1_addr) & ~7ull;
                    uint64_t d = *c.drain_data;
                    uint32_t mk = *c.drain_mask;
                    if (a >= DRAM_BASE && a + 8 <= DRAM_BASE + DRAM_BYTES)
                        for (int i = 0; i < 8; i++)
                            if (mk >> i & 1) {
                                image[a - DRAM_BASE + i] = (uint8_t)(d >> (8 * i));
                                stored[a - DRAM_BASE + i] = 1;
                            }
                }
            }
        }

        top->clock = 1;
        top->eval();
        if (fault.on && !fault.applied && cycle == fault.cycle) {
            // Right after the rising edge; evaluated again so that every
            // read until the next edge sees it.
            auto& word = (*m.core[fault.core].rf)[31 - fault.reg];
            fault.before = word;
            word ^= 1ull << fault.bit;
            top->eval();
            fault.after = (*m.core[fault.core].rf)[31 - fault.reg];
            fault.applied = true;
            fault.instret = b.core[fault.core].instret + (wbv[fault.core] ? 1 : 0);
        } else if (fault.on && fault.applied && fault.unflip > 0 && cycle == fault.cycle + fault.unflip) {
            (*m.core[fault.core].rf)[31 - fault.reg] ^= 1ull << fault.bit;
            top->eval();
        }
        top->clock = 0;
        top->eval();

        if (cycle >= 0) {
            for (int k = 0; k < CORES; k++) {
                if (!wbv[k]) continue;
                CoreCount& cc = b.core[k];
                cc.instret++;
                if ((long long)pc[k] == run.init_addr && cc.fim_init_cycle < 0) {
                    cc.fim_init_cycle = cycle;
                    cc.fim_init_instret = cc.instret;
                    if (b.fim_init_cycle < 0) b.fim_init_cycle = cycle, b.fim_init_core = k;
                }
                if (run.arrival_addr >= 0 && (long long)pc[k] == run.arrival_addr) {
                    if (n_arrivals < MAX_ARRIVALS) {
                        arrivals += std::string(n_arrivals ? ", [" : "[") + std::to_string(cycle) + ", " +
                                    std::to_string(k) + "]";
                        n_arrivals++;
                    } else {
                        truncated = true;
                    }
                }
                if (run.trace_retire) fprintf(stderr, "retire %lld %d %llx\n", cycle, k, (unsigned long long)pc[k]);
            }
            bool done = false;
            if (mmio) {
                uint64_t a = mmio_addr << 3;
                if (a == 0 && (mmio_mask & 1) && !(b.lcr & 0x80)) b.uart += (char)(mmio_data & 0xff);
                if (a == 8 && (mmio_mask & 0x10)) b.lcr = (uint32_t)((mmio_data >> 32) & 0xff);
                if (a == 0x10) force_lsr(m);
                if (a == EXIT_ADDR - MMIO_BASE && (mmio_mask & 0xf)) {
                    uint32_t v = (uint32_t)mmio_data;
                    if ((v & 0xffff) == 0x5555) end.status = "completed", end.exit_code = 0;
                    else if ((v & 0xffff) == 0x3333) end.status = "completed", end.exit_code = v >> 16;
                    else end.status = "crash", end.crash_reason = "sifive_test write " + hex64(v);
                    end.exit_core = b.putter;
                    done = true;
                }
            }
            for (int k = 0; k < CORES && !done; k++) {
                if (!xcpt[k] || (cause[k] >> 63)) continue;
                if (run.crash_addr >= 0 && mtvec[k] != 0) continue;
                end.status = "crash";
                end.crash_reason = std::string(run.crash_addr >= 0 ? "trap before a handler: " : "trap: ") +
                                   cause_name(cause[k]) + " (mcause " + std::to_string(cause[k]) + ") on core " +
                                   std::to_string(k);
                end.exit_core = k;
                done = true;
            }
            for (int k = 0; k < CORES && !done; k++)
                if (wbv[k] && run.crash_addr >= 0 && (long long)pc[k] == run.crash_addr) {
                    end.status = "crash";
                    end.crash_reason = "fatal handler " + hex64(pc[k]) + " on core " + std::to_string(k);
                    end.exit_core = k;
                    done = true;
                }
            for (int k = 0; k < CORES && !done; k++)
                if (wbv[k] && run.exit_addr >= 0 && (long long)pc[k] == run.exit_addr) {
                    end.status = "completed";
                    end.exit_code = (int32_t)(uint32_t)m.gpr(k, 10);
                    end.exit_core = k;
                    done = true;
                }
            if (done) {
                end.cycle = cycle;
                break;
            }
        }
        cycle++;
    }
    if (cycle >= max_cycles && cut < 0 && end.status == "timeout") end.cycle = max_cycles;

    std::string observed, extra, golden, checkpoint, gprs;
    int equal = 1;
    Bench rb = b;  // the record's testbench fields
    End rend = end;
    if (cut >= 0) {
        // The rest of the run is the golden's: its end, as the file holds it.
        rend = run.ck_end;
        rb = bench_from(run.ck_end_bench);
        observed = run.ck_end_observed;
    } else {
        observed = observed_json(m, run.observe);
        if (run.dcache_check) extra = ", \"dcache_check\": " + dcache_check(m, image, stored);
        if (run.gprs) gprs = gprs_json(m);
        bool need_state = out || recording || (fault.on && run.golden.have);
        if (need_state) {
            saver.save(*top, raw);
            bench = bench_bytes(b, cheap_hash(m, b));
        }
        if (recording) {
            if (base.empty()) base = raw;  // a run that ended before cycle 0 is not a golden
            encode(raw, &base, enc);
            rec.file.build = hfim_ckpt::build_id();
            rec.file.key = run_key(run.ram, run.init_addr, run.exit_addr, run.crash_addr, run.observe);
            rec.file.end = end_bytes(end, bench, enc, observed);
            hfim_ckpt::write_output(run.checkpoints_out, rec.file.bytes());
        }
        if (out) {
            out->have = true;
            out->end = end;
            out->bench = bench;
            out->model = raw;
        }
        if (fault.on && run.golden.have) {
            const GoldenEnd& g = run.golden;
            bool same_end = g.end.status == end.status && g.end.crash_reason == end.crash_reason &&
                            g.end.exit_code == end.exit_code && g.end.cycle == end.cycle;
            if (same_end && bench == g.bench) {
                if (run.checkpoints) {
                    encode(raw, &run.base, enc);
                    equal = enc == g.model;
                } else {
                    equal = raw == g.model;
                }
            } else {
                equal = 0;
            }
        } else if (fault.on) {
            equal = 0;
        }
    }
    if (fault.on && !fault.applied) equal = 1;
    if (run.arrival_addr >= 0) {
        golden += ", \"arrivals\": [" + arrivals + "]";
        if (truncated) golden += ", \"arrivals_truncated\": true";
    }
    if (run.checkpoints && fault.on)
        checkpoint = "{\"restored\": " + (restored < 0 ? std::string("null") : std::to_string(restored)) +
                     ", \"compared\": " + std::to_string(compared) + ", \"full\": " + std::to_string(full) +
                     ", \"cut\": " + (cut < 0 ? std::string("null") : std::to_string(cut)) + "}";
    return record(run, rend, rb, fault, observed, extra, gprs, golden, checkpoint, equal);
}

// The golden's end a fault run is compared with: the checkpoint file's when
// the golden it holds ended before this run's --max-cycles, else the
// fault-free run with these options, run here once, on its own model.
static void golden_end(Run& run) {
    if (golden_known(run)) {
        run.golden.have = true;
        run.golden.end = run.ck_end;
        run.golden.model = run.ck_end_model;
        run.golden.bench = run.ck_end_bench;
        return;
    }
    Run g = run;
    g.gprs = g.trace_retire = g.dcache_check = false;
    g.arrival_addr = -1;
    g.checkpoints_out.clear();
    Fault none;
    Sim m;
    simulate(g, none, m, &run.golden);
    if (run.checkpoints) {
        // Compared as encoded against the checkpoints' base.
        std::vector<uint8_t> enc;
        encode(run.golden.model, &run.base, enc);
        run.golden.model.swap(enc);
    }
}

static int batch(const Run& run) {
    std::string line;
    int c;
    while (true) {
        line.clear();
        while ((c = fgetc(stdin)) != EOF && c != '\n') line += (char)c;
        if (c == EOF && line.empty()) break;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::string o;
        try {
            Fault fault = parse_fault(line);
            Sim m;
            o = simulate(run, fault, m);
        } catch (const BadFault& e) {
            o = "{\"protocol\": " + std::to_string(PROTOCOL) + ", \"error\": " + json_str(e.what()) +
                ", \"line\": " + json_str(line) + "}";
        } catch (const hfim_ckpt::BadCheckpoints& e) {
            // A checkpoint this fault starts from is damaged (load_checkpoints
            // reads every testbench state, not every model): this line's error,
            // and the next line is read (another checkpoint may be sound).
            o = "{\"protocol\": " + std::to_string(PROTOCOL) + ", \"error\": " +
                json_str(std::string("damaged checkpoints: ") + e.what()) + ", \"line\": " + json_str(line) + "}";
        }
        printf("%s\n", o.c_str());
        fflush(stdout);
        if (c == EOF) break;
    }
    return 0;
}

// A whole field as an unsigned number (0x hex or decimal), or false.
static bool parse_u64(const std::string& v, uint64_t& out) {
    if (v.empty() || v[0] == '-' || v[0] == '+' || v[0] == ' ') return false;
    char* end = nullptr;
    errno = 0;
    out = strtoull(v.c_str(), &end, 0);
    return errno == 0 && end != v.c_str() && *end == '\0';
}

static long long parse_addr(const std::string& opt, const std::string& v) {
    char* end = nullptr;
    errno = 0;
    unsigned long long a = strtoull(v.c_str(), &end, 0);
    if (v.empty() || end == v.c_str() || *end || errno || a >= (1ull << 40)) usage_error(opt + " takes an address, got " + v);
    return (long long)a;
}

int main(int argc, char** argv) {
    std::string program, checkpoints;
    Run run;
    Fault fault;
    long long unflip = 0;
    bool list = false, batch_mode = false;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        auto next = [&]() -> std::string {
            if (i + 1 >= argc) usage_error("missing value for " + a);
            return argv[++i];
        };
        if (a == "--program") program = next();
        else if (a == "--max-cycles") run.max_cycles = atoll(next().c_str());
        else if (a == "--init-addr") run.init_addr = parse_addr(a, next());
        else if (a == "--exit-addr") run.exit_addr = parse_addr(a, next());
        else if (a == "--crash-addr") run.crash_addr = parse_addr(a, next());
        else if (a == "--arrival-addr") run.arrival_addr = parse_addr(a, next());
        else if (a == "--observe") {
            std::string v = next();
            size_t c = v.find(':');
            if (c == std::string::npos) usage_error("--observe is ADDR:SIZE");
            Observe o{0, 0};
            if (!parse_u64(v.substr(0, c), o.addr) || !parse_u64(v.substr(c + 1), o.size))
                usage_error("--observe is ADDR:SIZE, two numbers, got " + v);
            if (o.size == 0 || o.addr < DRAM_BASE || o.size > DRAM_BYTES || o.addr - DRAM_BASE > DRAM_BYTES - o.size)
                usage_error("--observe " + v + " is not inside the DRAM");
            run.observe.push_back(o);
        } else if (a == "--fault") {
            try {
                fault = parse_fault(next());
            } catch (const BadFault& e) {
                usage_error(e.what());
            }
        } else if (a == "--batch") batch_mode = true;
        else if (a == "--dcache-check") run.dcache_check = true;
        else if (a == "--checkpoints-out") run.checkpoints_out = next();
        else if (a == "--checkpoint-count") {
            long long n = atoll(next().c_str());
            if (n < 2) usage_error("--checkpoint-count must be 2 or more");
            run.checkpoint_count = (size_t)n;
        } else if (a == "--checkpoints") checkpoints = next();
        else if (a == "--early-stop") {
            run.early_stop = atoll(next().c_str());
            if (run.early_stop < 0) usage_error("--early-stop must be 0 or more");
        } else if (a == "--gprs") run.gprs = true;
        else if (a == "--trace-retire") run.trace_retire = true;
        else if (a == "--list-targets") list = true;
        else if (a == "--unflip-after") {
            unflip = atoll(next().c_str());
            if (unflip < 1) usage_error("--unflip-after must be 1 or more");
        }
        else if (a == "--read-trace" || a == "--sp-min" || a == "--ram-trace" || a == "--cache-trace" ||
                 a == "--mhcr-trace")
            usage_error(a + " is not on rocket4 (PROTOCOL.md, rocket4)");
        else usage_error("unknown argument " + a);
    }
    if (list) return list_targets();
    if (unflip && (!fault.on || batch_mode || !checkpoints.empty()))
        usage_error("--unflip-after goes with --fault, from reset");
    fault.unflip = unflip;
    if (run.max_cycles < 1) usage_error("--max-cycles must be 1 or more");
    if (!run.checkpoints_out.empty() && (batch_mode || fault.on || !checkpoints.empty()))
        usage_error("--checkpoints-out is for a run without a fault (the golden)");
    if (run.early_stop && checkpoints.empty()) usage_error("--early-stop compares with --checkpoints");
    if ((run.arrival_addr >= 0 || run.dcache_check) && (batch_mode || fault.on || !checkpoints.empty()))
        usage_error("--arrival-addr and --dcache-check measure a run without a fault from reset (the golden)");
    if (run.gprs && !checkpoints.empty())
        usage_error("--gprs reads the registers at the end: no --checkpoints (a cut run never gets there)");
    if (program.empty()) usage_error("--program is required");
    run.ram.assign(DRAM_BYTES, 0);
    load_elf(read_program(program), run.ram);
    if (!checkpoints.empty()) checkpoints_from(run, checkpoints);
    if (batch_mode) {
        if (fault.on) usage_error("--batch reads its faults from stdin: no --fault");
        golden_end(run);
        return batch(run);
    }
    if (fault.on) golden_end(run);
    Sim m;
    std::string o;
    try {
        o = simulate(run, fault, m);
    } catch (const hfim_ckpt::BadCheckpoints& e) {
        usage_error(e.what());
    }
    printf("%s\n", o.c_str());
    return 0;
}
