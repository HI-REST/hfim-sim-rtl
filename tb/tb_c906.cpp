// SPDX-FileCopyrightText: 2026 HI-REST and the HFIM contributors
// SPDX-License-Identifier: MIT
//
// hfim-rtl-c906: HFIM's Verilator testbench for the openC906 core, protocol 1.
//
// One run from reset of a bare-metal RV64 program, with at most one fault on a
// state element of the core, reached by VPI. The last line on stdout is one
// JSON object (PROTOCOL.md), the same contract as hfim-rtl-picorv32: the same
// options, batch mode, read trace and checkpoints.
//
// The testbench is the AXI4 slave of the core's 128-bit master port
// (designs/c906/c906_top.sv), with the QEMU virt map the hfim-sdk programs
// are built for:
//
//   0x00100000  sifive_test: 0x5555 pass, (code<<16)|0x3333 fail (fim_exit)
//   0x10000000  UART (16550 subset): THR bytes go to "uart", LSR reads 0x60
//   0x80000000  RAM, 64 MiB (the template's link.ld: ORIGIN 0x80000000, LENGTH 64M)
//
// Any other address is answered with DECERR; the core takes an access fault
// for it. The reset vector (RVBA) is the ELF entry. A run ends as `crash` at
// the first exception the core takes (a bare-metal program has no handler),
// `completed` at the exit device's write, `timeout` at --max-cycles.
//
//   hfim-rtl-c906 --program <elf|-> [--max-cycles N] [--init-addr A]
//                 [--observe ADDR:SIZE]... [--fault TARGET:BIT:CYCLE:MODEL]
//                 [--read-trace] [--checkpoints-out <file|-> [--checkpoint-count N]]
//                 [--checkpoints <file|-> [--early-stop M]] [--gprs] [--trace-retire]
//                 [--sp-min] [--ram-trace] [--cache-trace] [--mhcr-trace]
//   hfim-rtl-c906 --batch --program <elf|-> [--max-cycles N] [--init-addr A]
//                 [--observe ADDR:SIZE]... [--read-trace]
//                 [--checkpoints <file|-> [--early-stop M]]
//   hfim-rtl-c906 --list-targets <names file>
//
// Cycle 0 is the first rising edge with rst_b high (after 16 reset cycles).
//
// A memory fault (0.6.0), --fault memory:ADDR:SIZE:BITS:CYCLE:MODEL, changes
// bits of the testbench's RAM: SIZE bytes at ADDR, read, changed and written
// back after the rising edge of CYCLE and its write beat; a stuck-at is
// forced again after every later write beat into those bytes. --sp-min and
// --ram-trace add the golden's lowest sp and the RAM words it read to a
// fault-free record.
//
// 0.7.0: the design's memories are targets too, one per memory; a fault in
// a word is mem[INDEX]:BIT:CYCLE:MODEL. --cache-trace adds to a fault-free
// record each L1 cache line's valid bit and tag over the run (Caches).
//
// 0.8.0: the devices are strong order and not cacheable (the sysmap patch),
// `observed` is read through the D-cache when MHCR.DE is set, the D-cache's
// line layout, dirty bits and check are in --cache-trace, a D-cache data
// word's fault has its cache_line, and --mhcr-trace adds MHCR over the run
// (PROTOCOL.md, D-cache and MHCR).

#include "Vc906_top.h"
#include "verilated.h"
#include "verilated_vpi.h"

#include "checkpoint.h"

#include <elf.h>

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

static const int PROTOCOL = 1;
static const uint64_t RAM_BASE = 0x80000000ull;
static const uint64_t RAM_BYTES = 64ull << 20;
static const uint64_t PAGE = 4096;
static const uint64_t SIFIVE_TEST = 0x00100000ull;  // hfim-sdk fim_exit()
static const uint64_t UART_BASE = 0x10000000ull;
static const int RESET_CYCLES = 16;
static const size_t AXI_DEPTH = 4;
static const char* SCOPE = "TOP.c906_top.";
static const char* GPR_FMT =
    "x_cpu_top.x_aq_top_0.x_aq_core.x_aq_idu_top.x_aq_idu_id_gpr.x_aq_idu_id_gpr_gated_reg_%d.reg_dout";
// The two register files, each 32 gated 64-bit flop banks read only through
// three read-port muxes selected by a 5-bit index (public, read only, through
// the build's .vlt): the integer one (aq_idu_id_gpr, x1..x31, written by
// wb0 and wb1) and the floating-point one (aq_vidu_vid_gpr_fp, f0..f31).
// Register r of file k is entry 32k + r of a golden's last reads.
static const char* GPR_PORT = "x_cpu_top.x_aq_top_0.x_aq_core.x_aq_idu_top.x_aq_idu_id_gpr.";
static const char* FPR_PORT = "x_cpu_top.x_aq_top_0.x_aq_core.x_aq_vidu_top.x_aq_vidu_vid_gpr_fp.";
static const char* FPR_FMT =
    "x_cpu_top.x_aq_top_0.x_aq_core.x_aq_vidu_top.x_aq_vidu_vid_gpr_fp.x_aq_vidu_vid_gpr_reg_fp_%d.reg_dout";
static const char* GPR_SRC[3] = {"dp_gpr_src0_reg", "dp_gpr_src1_reg", "dp_gpr_src2_reg"};
static const char* FPR_SRC[3] = {"dp_gpr_fp_src0_reg", "dp_gpr_fp_src1_reg", "dp_gpr_fp_src2_reg"};
static const char* GPR_WB[2] = {"dp_gpr_wb0_vld", "dp_gpr_wb1_vld"};
static const char* FPR_WB[2] = {"vpu_vidu_fp_wb_vld", "vpu_vidu_fp_wb_reg"};
static const int REGS = 64;
using hfim_ckpt::hash_bytes;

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
            // The UART bytes a faulty program writes, or a fault line as read.
            char b[8];
            snprintf(b, sizeof b, "\\u%04x", c);
            o += b;
        } else {
            o += (char)c;
        }
    }
    return o + "\"";
}

// -- state element access --------------------------------------------------

struct Element {
    std::string name;  // relative to c906_top, e.g. "x_cpu_top....reg_dout"
    vpiHandle h = nullptr;
    int width = 0;
};

static vpiHandle lookup(const std::string& name) {
    std::string base = name;
    long idx = -1;
    size_t lb = name.rfind('[');
    if (lb != std::string::npos && name.back() == ']' && name.find('.', lb) == std::string::npos) {
        char* end = nullptr;
        long v = strtol(name.c_str() + lb + 1, &end, 10);
        if (end != name.c_str() + lb + 1 && *end == ']' && v >= 0) {
            base = name.substr(0, lb);
            idx = v;
        }
    }
    std::string full = SCOPE + base;
    vpiHandle h = vpi_handle_by_name((PLI_BYTE8*)full.c_str(), nullptr);
    if (h && idx >= 0) {
        if (vpi_get(vpiType, h) != vpiMemory) {
            vpi_release_handle(h);
            h = nullptr;  // a generate scope such as HART_ARB[0] ends the name: no word
        } else {
            vpiHandle w = vpi_handle_by_index(h, (PLI_INT32)idx);
            vpi_release_handle(h);
            return w;
        }
    }
    if (!h && idx >= 0) {  // the index was part of the path after all
        full = SCOPE + name;
        h = vpi_handle_by_name((PLI_BYTE8*)full.c_str(), nullptr);
    }
    if (!h) return nullptr;
    // A whole memory is not one element: name a word.
    if (vpi_get(vpiType, h) == vpiMemory) {
        vpi_release_handle(h);
        return nullptr;
    }
    return h;
}

static bool resolve(Element& e) {
    e.h = lookup(e.name);
    if (!e.h) return false;
    e.width = vpi_get(vpiSize, e.h);
    return e.width > 0;
}

static std::vector<uint32_t> read_words(const Element& e) {
    s_vpi_value v;
    v.format = vpiVectorVal;
    vpi_get_value(e.h, &v);
    int n = (e.width + 31) / 32;
    std::vector<uint32_t> w(n);
    for (int i = 0; i < n; i++) w[i] = (uint32_t)v.value.vector[i].aval;
    if (e.width % 32) w[n - 1] &= (1u << (e.width % 32)) - 1;
    return w;
}

static void write_words(const Element& e, const std::vector<uint32_t>& w) {
    std::vector<s_vpi_vecval> vec(w.size());
    for (size_t i = 0; i < w.size(); i++) {
        vec[i].aval = w[i];
        vec[i].bval = 0;
    }
    s_vpi_value v;
    v.format = vpiVectorVal;
    v.value.vector = vec.data();
    vpi_put_value(e.h, &v, nullptr, vpiNoDelay);
}

static std::string words_hex(const std::vector<uint32_t>& w) {
    std::string s = "0x";
    bool lead = true;
    for (int i = (int)w.size() - 1; i >= 0; i--) {
        char b[16];
        snprintf(b, sizeof b, lead ? "%x" : "%08x", w[i]);
        if (lead && w[i] == 0 && i > 0) continue;
        s += b;
        lead = false;
    }
    return s;
}

// -- fault -----------------------------------------------------------------

enum Model { BITFLIP, STUCK0, STUCK1 };

struct Fault {
    bool on = false;
    // A memory fault (0.6.0): SIZE bytes of the RAM at `addr`, the bits
    // `bits` of that little-endian access (`mask`).
    bool mem = false;
    uint64_t addr = 0, mask = 0;
    int size = 0;
    std::vector<int> bits;
    Element el;
    int bit = 0;
    long long cycle = 0;
    Model model = BITFLIP;
    const char* model_name = "bitflip";
    bool applied = false;
    std::vector<uint32_t> before, after;
    long long reapplied = 0;  // stuck-at: later edges where the bit had to be forced again
    long long instret = -1;   // instructions retired when it was first written
    // 0.7.0, a word of the I-cache's data array (0.8.0: or the
    // D-cache's): its line when first written (record "cache_line").
    std::string cache_line;
};

// A whole field as an unsigned number (0x hex or decimal), or false.
static bool parse_u64(const std::string& v, uint64_t& out) {
    if (v.empty() || v[0] == '-' || v[0] == '+' || v[0] == ' ') return false;
    char* end = nullptr;
    errno = 0;
    out = strtoull(v.c_str(), &end, 0);
    return errno == 0 && end != v.c_str() && *end == '\0';
}

// memory:ADDR:SIZE:BITS (the fields before CYCLE:MODEL), checked against
// the RAM [ram_base, ram_base + ram_bytes).
static void parse_memory(Fault& f, const std::vector<std::string>& parts, uint64_t ram_base, uint64_t ram_bytes) {
    uint64_t size = 0;
    if (!parse_u64(parts[1], f.addr)) throw BadFault("memory fault address must be a number, got " + parts[1]);
    if (!parse_u64(parts[2], size) || (size != 1 && size != 2 && size != 4 && size != 8))
        throw BadFault("memory fault size must be 1, 2, 4 or 8, got " + parts[2]);
    f.size = (int)size;
    if (f.addr % size)
        throw BadFault("memory fault address " + hex64(f.addr) + " is not aligned to its size " + parts[2]);
    if (f.addr < ram_base || f.addr + size > ram_base + ram_bytes || f.addr + size < f.addr)
        throw BadFault("memory fault " + hex64(f.addr) + ":" + parts[2] + " is outside the RAM " + hex64(ram_base) +
                       "-" + hex64(ram_base + ram_bytes - 1));
    std::stringstream bs(parts[3]);
    std::string b;
    while (std::getline(bs, b, ',')) {
        uint64_t v = 0;
        if (!parse_u64(b, v) || v >= 8 * size)
            throw BadFault("memory fault bit " + b + " outside the access (0-" + std::to_string(8 * size - 1) + ")");
        if (f.mask & (1ull << v)) throw BadFault("memory fault bit " + b + " named twice");
        f.mask |= 1ull << v;
        f.bits.push_back((int)v);
    }
    if (f.bits.empty() || parts[3].back() == ',') throw BadFault("memory fault bits must be a list such as 3 or 3,17");
}

static Fault parse_fault(const std::string& spec, uint64_t ram_base, uint64_t ram_bytes) {
    // TARGET:BIT:CYCLE:MODEL, the target may itself hold no ':'; or
    // memory:ADDR:SIZE:BITS:CYCLE:MODEL (0.6.0).
    Fault f;
    std::vector<std::string> parts;
    std::stringstream ss(spec);
    std::string p;
    while (std::getline(ss, p, ':')) parts.push_back(p);
    if (!parts.empty() && parts[0] == "memory") {
        if (parts.size() != 6) throw BadFault("a memory fault is memory:ADDR:SIZE:BITS:CYCLE:MODEL, got " + spec);
        f.mem = true;
        parse_memory(f, parts, ram_base, ram_bytes);
        parts.erase(parts.begin() + 1, parts.begin() + 3);  // memory:BITS:CYCLE:MODEL
    } else if (parts.size() != 4) {
        throw BadFault("--fault is TARGET:BIT:CYCLE:MODEL or memory:ADDR:SIZE:BITS:CYCLE:MODEL, got " + spec);
    }
    f.on = true;
    if (!f.mem) {
        f.el.name = parts[0];
        f.bit = atoi(parts[1].c_str());
    }
    f.cycle = atoll(parts[2].c_str());
    if (parts[3] == "bitflip") f.model = BITFLIP;
    else if (parts[3] == "stuck0") f.model = STUCK0;
    else if (parts[3] == "stuck1") f.model = STUCK1;
    else throw BadFault("fault model must be bitflip, stuck0 or stuck1, got " + parts[3]);
    f.model_name = parts[3] == "bitflip" ? "bitflip" : parts[3] == "stuck0" ? "stuck0" : "stuck1";
    if (f.cycle < 0) throw BadFault("fault cycle must be >= 0");
    return f;
}

// The access of a memory fault, little-endian, as the words words_hex prints.
static std::vector<uint32_t> access_words(uint64_t v, int size) {
    std::vector<uint32_t> w(size > 4 ? 2 : 1);
    w[0] = (uint32_t)v;
    if (size > 4) w[1] = (uint32_t)(v >> 32);
    return w;
}

// Apply a memory fault to the RAM bytes `ram` (the access's first byte at
// ram[0]): at its cycle (`first`), or again after a store into its bytes
// (a stuck-at; counted when a bit had to be forced).
static void apply_memory(Fault& f, uint8_t* ram, bool first) {
    uint64_t v = 0;
    for (int i = 0; i < f.size; i++) v |= (uint64_t)ram[i] << (8 * i);
    uint64_t n = f.model == BITFLIP ? v ^ f.mask : f.model == STUCK0 ? v & ~f.mask : v | f.mask;
    if (first) f.before = access_words(v, f.size);
    else if (n == v) return;
    else f.reapplied++;
    for (int i = 0; i < f.size; i++) ram[i] = (uint8_t)(n >> (8 * i));
    if (first) {
        uint64_t r = 0;
        for (int i = 0; i < f.size; i++) r |= (uint64_t)ram[i] << (8 * i);
        f.after = access_words(r, f.size);
        f.applied = true;
    }
}

static void apply(Fault& f, Vc906_top* top, long long instret) {
    std::vector<uint32_t> w = read_words(f.el);
    uint32_t m = 1u << (f.bit % 32);
    uint32_t& word = w[f.bit / 32];
    bool first = !f.applied;
    if (first) f.before = w;
    bool set = (word & m) != 0;
    if (f.model == BITFLIP) word ^= m;
    else if (f.model == STUCK0) word &= ~m;
    else word |= m;
    if (first || set != ((word & m) != 0)) {
        if (!first) f.reapplied++;
        write_words(f.el, w);
        top->eval();
    }
    if (first) {
        f.after = read_words(f.el);
        f.applied = true;
        f.instret = instret;
    }
}

// -- caches (0.7.0) ----------------------------------------------------------

// The two L1 caches, as the testbench reads their line state for
// --cache-trace and for the record of a fault in a cache data word: for each
// line (set, way, numbered set * ways + way) its valid bit and its tag, from
// the tag arrays (designs/c906/memories.txt: family cache_tag).
//
// I-cache (aq_ifu_icache, 32 KiB): 256 sets of 2 ways of 64-byte lines. The
// tag array aq_f_spsram_256x59 holds, per set, way 0 in ram2.mem and way 1
// in ram1.mem: bit 28 the valid bit, bits 27:0 the tag (address bits 39:12),
// and the replacement bit in ram0.mem. The data array (family cache_l1i) is
// four aq_f_spsram_2048x32 of four byte-wide RAMs each, x_aq_spsram_2048x32_<i>
// .x_aq_f_spsram_2048x32.ram<k>.mem: word set*8 + q*2 + b holds byte k of the
// 32-bit word j of the line's 16-byte quarter q, with (aq_ifu_icache_data_array:
// way 1 writes word j into data j, way 0 into data (j+2)%4; each way's index
// ends in b = 1 in data 2 and 3 and b = 0 in data 0 and 1 for way 1, the other
// way round for way 0). The record of the golden checks this layout: every
// line valid at the end holds the 64 bytes its last fill read from the bus
// (0.8.0; the AXI read IDs 0 and 1, the I-cache's refills and prefetches,
// aq_ifu_icache.v:1362).
//
// D-cache (aq_dcache_top, 32 KiB): 64 sets of 8 ways; ways 0-3 in
// x_aq_dcache_tag_array_bank0, 4-7 in bank1, each two aq_f_spsram_64x58
// (x_aq_spsram_64x58_bank0: ways 0 and 1 of the four, bank1: 2 and 3) of 58
// one-bit RAMs, RAM_DIN_VEC[n].ram_instance.mem: per way 29 bits, the tag in
// bits 0-27 and the valid bit 28 (way 1 of the pair from bit 29). 0.8.0, the
// data (family cache_l1d): four banks x_aq_dcache_data_array_bank<k> of 64
// one-bit RAMs (bit n of an 8-byte word) of 1024 words. A line fill
// (aq_lsu_lfb.v:1088-1108, aq_lsu_arb.v:661-664) writes way f = w % 4 of tag
// bank t = w / 4, 16-byte quarter q, its 8-byte half d into bank
// 2 * (f / 2) + (d ^ f % 2) at word t << 9 | set << 3 | q << 1 | d. The dirty
// bits: x_aq_dcache_dirty_array, eight one-bit RAMs of 128 words, bit f of
// word t << 6 | set (aq_lsu_lfb.v:1084-1087; bits 4-7 the set's replacement
// pointer). The golden checks the layout: a clean line holds the RAM at its
// address, a dirty one the core's stores (the store buffer's entries as
// they leave it, aq_lsu_stb_entry.v:455).
//
// Every tag RAM latches the set it accesses in addr_holding, and writes
// only that set: after each rising edge the trace reads the lines of the
// set each tag RAM's addr_holding names, and records every change.
static const char* ICACHE = "x_cpu_top.x_aq_top_0.x_aq_core.x_aq_ifu_top.x_aq_ifu_icache.";
static const char* DCACHE = "x_cpu_top.x_aq_top_0.x_aq_core.x_aq_lsu_top.x_aq_dcache_top.";
// The store buffer's four entries (0.8.0, the core's stores): the pop strobe
// (public through the build's .vlt), the state, address, data, byte strobes.
static const char* STB = "x_cpu_top.x_aq_top_0.x_aq_core.x_aq_lsu_top.x_aq_lsu_stb.x_aq_lsu_stb_entry_";
static const char* STB_VARS[5] = {"stb_entry_pop_vld_x", "stb_cur_state", "stb_entry_pa", "stb_entry_data",
                                  "stb_entry_bytes_vld"};
static const int STB_DEPTH = 4;
static const uint32_t STB_WRDL = 7;  // a cache operation's last state (aq_lsu_stb_entry.v:332)

// One memory of the design, its words resolved on first use (by index
// from the memory's handle: a D-cache line is 512 words).
struct Mem {
    std::string name;
    std::vector<Element> word;
    vpiHandle base = nullptr;
    Mem(const std::string& n, int depth) : name(n), word(depth) {}
    Element& at(int i) {
        Element& e = word[i];
        if (!e.h) {
            e.name = name + "[" + std::to_string(i) + "]";
            if (!base) {
                std::string full = SCOPE + name;
                base = vpi_handle_by_name((PLI_BYTE8*)full.c_str(), nullptr);
                if (!base || vpi_get(vpiType, base) != vpiMemory)
                    usage_error("no memory " + name + " (a build without the memories)");
            }
            e.h = vpi_handle_by_index(base, (PLI_INT32)i);
            e.width = e.h ? vpi_get(vpiSize, e.h) : 0;
            if (e.width <= 0) usage_error("no memory word " + e.name);
        }
        return e;
    }
    uint32_t bits(int i) { return read_words(at(i))[0]; }
    void release() {
        for (Element& e : word)
            if (e.h) vpi_release_handle(e.h), e.h = nullptr;
        if (base) vpi_release_handle(base), base = nullptr;
    }
};

// The 16-byte blocks the I-cache's fills read (AXI ID 0 or 1), the last read
// of each: what a line was filled with (0.8.0, the l1i check).
using Fetched = std::unordered_map<uint64_t, std::vector<uint8_t>>;

struct Way {
    int ram;                              // the tag RAM (Cache::addr) that holds it
    int valid_mem, valid_bit;             // the word (Cache::mems, at the set) and bit of the valid bit
    std::vector<std::pair<int, int>> tag;  // the tag's bits, low first: (memory, bit)
};

struct Cache {
    std::string key;  // l1i, l1d
    int sets = 0, ways = 0, line_bytes = 64, tag_low = 12;
    std::vector<Element> addr;  // each tag RAM's addr_holding
    std::vector<Mem> mems;      // the tag arrays' memories
    std::vector<Way> way;
    // The data layout (empty: not given): per way, the words that hold the
    // line in the order of its bits (bit 0 of byte 0 first), each word_bits
    // wide, as (data memory, low index bits); the word is
    // set << set_shift | low.
    std::vector<Mem> data;
    int set_shift = 0, word_bits = 8;
    std::vector<std::vector<std::pair<int, int>>> cells;
    // 0.8.0, the D-cache's dirty bits: the dirty RAMs' addr_holding, the
    // RAMs and per way (memory, low), the bit set << dirty_shift | low.
    Element dirty_addr;
    std::vector<Mem> dirty_mems;
    std::vector<std::pair<int, int>> dirty_cell;
    int dirty_shift = 0;
    // The trace: each line's valid bit and tag (and dirty bit) at the last read.
    std::vector<int8_t> valid, dirty;
    std::vector<uint64_t> tag;
    std::vector<std::string> initial, events, dirty_events;
    // The I-cache (0.8.0): its fills' reads. An address is in one line
    // only, and only the I-cache's fills read it with ID 0 (a refill,
    // written when cacheable and without error, :1009) or 1 (a prefetch of
    // the next line, MHINT.IPLD, decided on a miss before its request and
    // then written beat by beat, :1163); the LSU's IDs are 4 to 15. So the
    // last such reads of a valid line's blocks are what its last fill wrote.
    const Fetched* fetched = nullptr;

    // Whether a way's tag is in the word of its valid bit (one read).
    bool cheap(int w) const {
        for (const auto& tb : way[w].tag)
            if (tb.first != way[w].valid_mem) return false;
        return true;
    }
    // The valid bit of line (set, w), and in `t` its tag when it is valid
    // and `tag_too` (else 0).
    bool read(int set, int w, uint64_t& t, bool tag_too) {
        const Way& wy = way[w];
        std::vector<uint32_t> v = read_words(mems[wy.valid_mem].at(set));
        bool valid = (v[wy.valid_bit / 32] >> (wy.valid_bit % 32)) & 1;
        t = 0;
        if (valid && tag_too)
            for (size_t i = 0; i < wy.tag.size(); i++) {
                const auto& tb = wy.tag[i];
                std::vector<uint32_t> x = tb.first == wy.valid_mem ? v : read_words(mems[tb.first].at(set));
                t |= (uint64_t)((x[tb.second / 32] >> (tb.second % 32)) & 1) << i;
            }
        return valid;
    }
    std::string line_json(int line, bool v, uint64_t t) const {
        return "[" + std::to_string(line) + ", " + (v ? "1" : "0") + ", " + json_str(hex64(t)) + "]";
    }
    bool line_dirty(int set, int w) {
        const auto& c = dirty_cell[w];
        return dirty_mems[c.first].bits((set << dirty_shift) | c.second) & 1;
    }
    // The line's bytes as its data words hold them.
    std::vector<uint8_t> line_data(int set, int w) {
        std::vector<uint8_t> o(line_bytes, 0);
        uint32_t mask = word_bits >= 32 ? ~0u : (1u << word_bits) - 1;
        int bit = 0;
        for (const auto& c : cells[w]) {
            uint32_t v = data[c.first].bits((set << set_shift) | c.second) & mask;
            for (int k = 0; k < word_bits; k++, bit++)
                if ((v >> k) & 1) o[bit / 8] |= (uint8_t)(1u << (bit % 8));
        }
        return o;
    }
    // Byte b of the line (a D-cache read: only its 8 one-bit words).
    uint8_t line_byte(int set, int w, int b) {
        uint8_t o = 0;
        int per = 8 / word_bits;
        for (int k = 0; k < per; k++) {
            const auto& c = cells[w][b * per + k];
            uint32_t v = data[c.first].bits((set << set_shift) | c.second) & ((1u << word_bits) - 1);
            o |= (uint8_t)(v << (k * word_bits));
        }
        return o;
    }
    // The state at reset, before the first cycle.
    void start() {
        valid.assign(sets * ways, 0);
        dirty.assign(sets * ways, 0);
        tag.assign(sets * ways, 0);
        for (int set = 0; set < sets; set++)
            for (int w = 0; w < ways; w++) {
                uint64_t t;
                int line = set * ways + w;
                valid[line] = read(set, w, t, true);
                tag[line] = t;
                if (valid[line]) initial.push_back(line_json(line, true, t));
            }
    }
    // After the rising edge of `cycle`: the sets the tag RAMs accessed.
    void poll(long long cycle) {
        for (size_t r = 0; r < addr.size(); r++) {
            int set = (int)(read_words(addr[r])[0] % (uint32_t)sets);
            for (int w = 0; w < ways; w++) {
                if (way[w].ram != (int)r) continue;
                uint64_t t;
                int line = set * ways + w;
                // A tag of its own RAMs is read only when the valid bit
                // changes (a refill writes the line invalid first).
                bool c = cheap(w);
                bool v = read(set, w, t, c);
                if (v == (bool)valid[line] && (!v || !c || t == tag[line])) continue;
                if (v && !c) read(set, w, t, true);
                valid[line] = v;
                tag[line] = t;
                events.push_back("[" + std::to_string(cycle) + ", " + line_json(line, v, t).substr(1));
            }
        }
        if (dirty_addr.h) {
            // The set the dirty RAMs accessed, in their index (tag bank and set).
            uint32_t idx = read_words(dirty_addr)[0];
            int set = (int)((idx >> dirty_shift) % (uint32_t)sets);
            int low = (int)(idx & ~((uint32_t)(sets - 1) << dirty_shift));
            for (int w = 0; w < ways; w++) {
                if (dirty_cell[w].second != low) continue;
                int line = set * ways + w;
                bool d = line_dirty(set, w);
                if (d == (bool)dirty[line]) continue;
                dirty[line] = d;
                dirty_events.push_back("[" + std::to_string(cycle) + ", " + std::to_string(line) + ", " +
                                       (d ? "1" : "0") + "]");
            }
        }
    }
    // The address of the line (set, way) with tag t.
    uint64_t address(int set, uint64_t t) const {
        return (t << tag_low) | (((uint64_t)set * line_bytes) & ((1ull << tag_low) - 1));
    }
    // A data word's line: its set, way and the cell of the line it is
    // (false: not a data word of this cache).
    bool line_of(const std::string& name, int& set, int& w, int& cell) const {
        size_t lb = name.rfind('[');
        if (lb == std::string::npos || cells.empty()) return false;
        std::string base = name.substr(0, lb);
        long idx = strtol(name.c_str() + lb + 1, nullptr, 10);
        for (size_t m = 0; m < data.size(); m++) {
            if (data[m].name != base) continue;
            int low = (int)(idx & ~((long)(sets - 1) << set_shift));
            set = (int)((idx >> set_shift) & (sets - 1));
            for (w = 0; w < ways; w++)
                for (cell = 0; cell < (int)cells[w].size(); cell++)
                    if (cells[w][cell] == std::make_pair((int)m, low)) return true;
        }
        return false;
    }
    static std::string pairs_json(const std::vector<std::pair<int, int>>& v) {
        std::string o = "[";
        for (size_t b = 0; b < v.size(); b++)
            o += (b ? ", [" : "[") + std::to_string(v[b].first) + ", " + std::to_string(v[b].second) + "]";
        return o + "]";
    }
    std::string layout_json() const {
        if (cells.empty()) return "null";
        std::string o = "{\"set_shift\": " + std::to_string(set_shift) + ", \"word_bits\": " +
                        std::to_string(word_bits) + ", \"memories\": [";
        for (size_t m = 0; m < data.size(); m++) o += (m ? ", " : "") + json_str(data[m].name);
        o += "], \"ways\": [";
        for (int w = 0; w < ways; w++) o += (w ? ", " : "") + pairs_json(cells[w]);
        return o + "]}";
    }
    std::string dirty_json() const {
        if (dirty_mems.empty()) return "null";
        std::string o = "{\"set_shift\": " + std::to_string(dirty_shift) + ", \"memories\": [";
        for (size_t m = 0; m < dirty_mems.size(); m++) o += (m ? ", " : "") + json_str(dirty_mems[m].name);
        return o + "], \"ways\": " + pairs_json(dirty_cell) + "}";
    }
    // At the end of the run: every valid line against what it should hold
    // (the layout's check), "null" without a layout. The I-cache: the bytes
    // its last fill read; the D-cache: a clean line the RAM at its address,
    // a dirty one the core's stores (`stores`, over the RAM at reset), and
    // `stored`, the stored bytes read as `observed` reads them.
    std::string check_json(const std::vector<uint8_t>& ram, const std::vector<uint8_t>& ram0,
                           const std::map<uint64_t, uint8_t>& stores, const std::string& stored) {
        if (cells.empty()) return "null";
        int n = 0, equal = 0, nd = 0;
        for (int set = 0; set < sets; set++)
            for (int w = 0; w < ways; w++) {
                uint64_t t;
                if (!read(set, w, t, true)) continue;
                n++;
                uint64_t a = address(set, t);
                std::vector<uint8_t> want;
                bool d = !dirty_mems.empty() && line_dirty(set, w);
                nd += d;
                if (fetched) {
                    for (int q = 0; q < line_bytes / 16; q++) {
                        auto it = fetched->find(a + 16 * q);
                        if (it == fetched->end()) break;
                        want.insert(want.end(), it->second.begin(), it->second.end());
                    }
                } else if (a >= RAM_BASE && a + line_bytes <= RAM_BASE + RAM_BYTES) {
                    uint64_t off = a - RAM_BASE;
                    want.assign(ram.begin() + off, ram.begin() + off + line_bytes);
                    if (d)
                        for (int b = 0; b < line_bytes; b++) {
                            auto it = stores.find(off + b);
                            want[b] = it != stores.end() ? it->second : ram0[off + b];
                        }
                }
                equal += want == line_data(set, w);
            }
        std::string o = "{\"valid\": " + std::to_string(n);
        if (!dirty_mems.empty())
            o += ", \"clean\": " + std::to_string(n - nd) + ", \"dirty\": " + std::to_string(nd);
        o += ", \"equal\": " + std::to_string(equal);
        if (!stored.empty()) o += ", \"stored\": " + stored;
        return o + "}";
    }
    std::string json(const std::vector<uint8_t>& ram, const std::vector<uint8_t>& ram0,
                     const std::map<uint64_t, uint8_t>& stores, const std::string& stored) {
        std::string o = "{\"sets\": " + std::to_string(sets) + ", \"ways\": " + std::to_string(ways) +
                        ", \"line_bytes\": " + std::to_string(line_bytes) + ", \"tag_low_bit\": " +
                        std::to_string(tag_low) + ", \"initial\": [";
        for (size_t i = 0; i < initial.size(); i++) o += (i ? ", " : "") + initial[i];
        o += "], \"events\": [";
        for (size_t i = 0; i < events.size(); i++) o += (i ? ", " : "") + events[i];
        o += "], \"layout\": " + layout_json() + ", \"dirty\": " + dirty_json() + ", \"dirty_events\": [";
        for (size_t i = 0; i < dirty_events.size(); i++) o += (i ? ", " : "") + dirty_events[i];
        o += "], \"check\": " + check_json(ram, ram0, stores, stored) + "}";
        return o;
    }
    void release() {
        for (Element& e : addr)
            if (e.h) vpi_release_handle(e.h), e.h = nullptr;
        if (dirty_addr.h) vpi_release_handle(dirty_addr.h), dirty_addr.h = nullptr;
        for (Mem& m : mems) m.release();
        for (Mem& m : data) m.release();
        for (Mem& m : dirty_mems) m.release();
    }
};

static Cache icache() {
    Cache c;
    c.key = "l1i";
    c.sets = 256;
    c.ways = 2;
    std::string tag = std::string(ICACHE) + "x_aq_ifu_icache_tag_array.x_aq_spsram_256x59.x_aq_f_spsram_256x59.";
    c.addr.push_back(Element{tag + "addr_holding"});
    if (!resolve(c.addr[0])) usage_error("no state element " + c.addr[0].name);
    c.mems.emplace_back(tag + "ram2.mem", 256);  // way 0
    c.mems.emplace_back(tag + "ram1.mem", 256);  // way 1
    for (int w = 0; w < 2; w++) {
        Way wy{0, w, 28, {}};
        for (int b = 0; b < 28; b++) wy.tag.push_back({w, b});
        c.way.push_back(wy);
    }
    for (int i = 0; i < 4; i++)
        for (int k = 0; k < 4; k++)
            c.data.emplace_back(std::string(ICACHE) + "x_aq_ifu_icache_data_array.x_aq_spsram_2048x32_" +
                                    std::to_string(i) + ".x_aq_f_spsram_2048x32.ram" + std::to_string(k) + ".mem",
                                2048);
    c.set_shift = 3;
    c.cells.assign(2, {});
    for (int w = 0; w < 2; w++)
        for (int q = 0; q < 4; q++)
            for (int j = 0; j < 4; j++)
                for (int k = 0; k < 4; k++) {
                    int i = w == 1 ? j : (j + 2) % 4;
                    int b = w == 1 ? (i >= 2) : (i < 2);
                    c.cells[w].push_back({i * 4 + k, q * 2 + b});
                }
    return c;
}

static Cache dcache() {
    Cache c;
    c.key = "l1d";
    c.sets = 64;
    c.ways = 8;
    for (int tb = 0; tb < 2; tb++)
        for (int sb = 0; sb < 2; sb++) {
            std::string ram = std::string(DCACHE) + "x_aq_dcache_tag_array_bank" + std::to_string(tb) +
                              ".x_aq_spsram_64x58_bank" + std::to_string(sb) + ".x_aq_f_spsram_64x58.";
            c.addr.push_back(Element{ram + "addr_holding"});
            if (!resolve(c.addr.back())) usage_error("no state element " + c.addr.back().name);
            for (int n = 0; n < 58; n++)
                c.mems.emplace_back(ram + "RAM_DIN_VEC[" + std::to_string(n) + "].ram_instance.mem", 64);
        }
    for (int w = 0; w < 8; w++) {
        int r = w / 2, h = w % 2, base = r * 58 + h * 29;
        Way wy{r, base + 28, 0, {}};
        for (int b = 0; b < 28; b++) wy.tag.push_back({base + b, 0});
        c.way.push_back(wy);
    }
    // The data (0.8.0): memory k * 64 + n is bank k's bit n.
    for (int k = 0; k < 4; k++)
        for (int n = 0; n < 64; n++)
            c.data.emplace_back(std::string(DCACHE) + "x_aq_dcache_data_array_bank" + std::to_string(k) +
                                    ".x_aq_spsram_1024x64.x_aq_f_spsram_1024x64.RAM_DIN_VEC[" + std::to_string(n) +
                                    "].ram_instance.mem",
                                1024);
    c.set_shift = 3;
    c.word_bits = 1;
    c.cells.assign(8, {});
    for (int w = 0; w < 8; w++) {
        int t = w / 4, f = w % 4;
        for (int byte = 0; byte < 64; byte++) {
            int q = byte >> 4, d = (byte >> 3) & 1, i = byte & 7;
            int bank = 2 * (f / 2) + (d ^ (f % 2));
            for (int j = 0; j < 8; j++) c.cells[w].push_back({bank * 64 + 8 * i + j, t << 9 | q << 1 | d});
        }
    }
    std::string dirty = std::string(DCACHE) + "x_aq_dcache_dirty_array.x_aq_spsram_128x8.x_aq_f_spsram_128x8.";
    c.dirty_addr = Element{dirty + "addr_holding"};
    if (!resolve(c.dirty_addr)) usage_error("no state element " + c.dirty_addr.name);
    for (int f = 0; f < 4; f++)
        c.dirty_mems.emplace_back(dirty + "RAM_DIN_VEC[" + std::to_string(f) + "].ram_instance.mem", 128);
    for (int w = 0; w < 8; w++) c.dirty_cell.push_back({w % 4, (w / 4) << 6});
    return c;
}

// -- the D-cache view and the MHCR (0.8.0) -----------------------------------

struct Observe {
    uint64_t addr, size;
};


static const char* CP0 = "x_cpu_top.x_aq_top_0.x_aq_core.x_aq_cp0_top.x_aq_cp0_regs.x_aq_cp0_ext_csr.";
// MHCR's flip-flops and their bits (aq_cp0_ext_csr.v:724): ie 0, de 1, wa 2,
// rse 4, bpe 5, btbe 6; WB (bit 3) and WBR (bit 8) are the constant 1
// (:694, :670), IBPE (bit 7) the constant 0 (:672).
static const char* MHCR_FLOP[6] = {"ie", "de", "wa", "rse", "bpe", "btbe"};
static const int MHCR_BIT[6] = {0, 1, 2, 4, 5, 6};
static const uint64_t MHCR_CONST = (1u << 3) | (1u << 8);

struct Mhcr {
    std::vector<Element> flop;
    void resolve_all() {
        for (const char* n : MHCR_FLOP) {
            flop.push_back(Element{std::string(CP0) + n});
            if (!resolve(flop.back())) usage_error("no state element " + flop.back().name);
        }
    }
    uint64_t value() {
        uint64_t v = MHCR_CONST;
        for (int i = 0; i < 6; i++) v |= (uint64_t)(read_words(flop[i])[0] & 1) << MHCR_BIT[i];
        return v;
    }
    void release() {
        for (Element& e : flop)
            if (e.h) vpi_release_handle(e.h), e.h = nullptr;
    }
};

// Whether MHCR.DE is set now (the D-cache on).
static bool dcache_on() {
    Element de{std::string(CP0) + "de"};
    if (!resolve(de)) usage_error("no state element " + de.name);
    bool on = read_words(de)[0] & 1;
    vpi_release_handle(de.h);
    return on;
}

// The bytes [addr, addr + size) of the RAM as a load of the core reads
// them now. With the D-cache on (`dc` not null) the load looks up the four
// ways of the group its address bit 12 picks (aq_lsu_dc.v:1213, M-mode: the
// virtual index is the physical address) and ORs the data of every way
// that hits there (:1936-1939); with no hit there but one in the other
// group (an alias, :1220-1224, which only a fault in a tag makes in M-mode)
// the line is moved: the refill takes the alias line's data from the
// victim buffer (aq_lsu_vb.v, VB_ALIAS_REQ/WFC), the OR of the other
// group's hits. Otherwise the byte comes from the RAM. `ways` keeps each
// line's lookup (line address -> bit mask of the ways read) across calls.
static std::vector<uint8_t> view(Cache* dc, const std::vector<uint8_t>& ram, uint64_t addr, uint64_t size,
                                 std::map<uint64_t, int>& ways) {
    std::vector<uint8_t> o(ram.begin() + (addr - RAM_BASE), ram.begin() + (addr - RAM_BASE + size));
    if (!dc) return o;
    for (uint64_t k = 0; k < size; k++) {
        uint64_t a = addr + k, la = a & ~(uint64_t)(dc->line_bytes - 1);
        int set = (int)((a / dc->line_bytes) % (uint64_t)dc->sets);
        auto it = ways.find(la);
        if (it == ways.end()) {
            int hit = 0;
            for (int w = 0; w < dc->ways; w++) {
                uint64_t t;
                if (dc->read(set, w, t, true) && t == (a >> dc->tag_low)) hit |= 1 << w;
            }
            int own = (int)((a >> 12) & 1);
            int mine = hit & (0xf << (4 * own)), alias = hit & (0xf << (4 * (1 - own)));
            it = ways.emplace(la, mine ? mine : alias).first;
        }
        if (it->second) {
            uint8_t v = 0;
            for (int w = 0; w < dc->ways; w++)
                if (it->second & (1 << w)) v |= dc->line_byte(set, w, (int)(a - la));
            o[k] = v;
        }
    }
    return o;
}

// The record's `observed`: the --observe bytes as a load reads them at
// the end (0.8.0: through the D-cache when MHCR.DE is set).
struct Pending;
static std::string observed_json(const std::vector<Observe>& observe, const std::vector<uint8_t>& ram,
                                 const Pending& pend);
static std::string observed_json_impl(const std::vector<Observe>& observe, const std::vector<uint8_t>& ram,
                                      const std::map<uint64_t, uint8_t>& over) {
    std::unique_ptr<Cache> dc;
    if (!observe.empty() && dcache_on()) dc = std::make_unique<Cache>(dcache());
    std::map<uint64_t, int> ways;
    std::string o = "{";
    for (size_t i = 0; i < observe.size(); i++) {
        std::string h;
        std::vector<uint8_t> bytes = view(dc.get(), ram, observe[i].addr, observe[i].size, ways);
        for (uint64_t k = 0; k < observe[i].size; k++) {
            auto it = over.find(observe[i].addr - RAM_BASE + k);
            if (it != over.end()) bytes[k] = it->second;
        }
        for (uint8_t v : bytes) {
            char hb[4];
            snprintf(hb, sizeof hb, "%02x", v);
            h += hb;
        }
        o += (i ? ", " : "") + json_str(hex64(observe[i].addr)) + ": " + json_str(h);
    }
    if (dc) dc->release();
    return o + "}";
}

// -- program ---------------------------------------------------------------

// The program's bytes: a file, or with "-" a line on stdin with the size in
// bytes and then the bytes.
static std::vector<char> read_program(const std::string& path) {
    if (path == "-") {
        char line[32];
        char* end = nullptr;
        if (!fgets(line, sizeof line, stdin)) usage_error("--program -: no size line on stdin");
        long long n = strtoll(line, &end, 10);
        if (end == line || (*end != '\n' && *end != '\0') || n <= 0 || n > 64 * 1024 * 1024)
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

// Every PT_LOAD segment into the RAM; the entry point.
static uint64_t load_elf(const std::vector<char>& img, std::vector<uint8_t>& ram) {
    if (img.size() < sizeof(Elf64_Ehdr) || memcmp(img.data(), ELFMAG, SELFMAG) != 0)
        usage_error("the program is not an ELF");
    Elf64_Ehdr eh;
    memcpy(&eh, img.data(), sizeof eh);
    if (eh.e_ident[EI_CLASS] != ELFCLASS64 || eh.e_machine != EM_RISCV)
        usage_error("program is not a 64-bit RISC-V ELF");
    for (int i = 0; i < eh.e_phnum; i++) {
        Elf64_Phdr ph;
        size_t off = eh.e_phoff + (size_t)i * eh.e_phentsize;
        if (off + sizeof ph > img.size()) usage_error("ELF program header out of file");
        memcpy(&ph, img.data() + off, sizeof ph);
        if (ph.p_type != PT_LOAD || ph.p_memsz == 0) continue;
        if (ph.p_paddr < RAM_BASE || ph.p_paddr + ph.p_memsz > RAM_BASE + RAM_BYTES)
            usage_error("ELF segment at " + hex64(ph.p_paddr) + " lies outside the RAM " + hex64(RAM_BASE) + "-" +
                        hex64(RAM_BASE + RAM_BYTES - 1));
        if ((uint64_t)ph.p_offset + ph.p_filesz > img.size()) usage_error("ELF segment out of file");
        memcpy(ram.data() + (ph.p_paddr - RAM_BASE), img.data() + ph.p_offset, ph.p_filesz);
    }
    if (eh.e_entry < RAM_BASE || eh.e_entry >= RAM_BASE + RAM_BYTES)
        usage_error("ELF entry " + hex64(eh.e_entry) + " is not in the RAM");
    return eh.e_entry;
}

// -- read trace ------------------------------------------------------------

// --read-trace: the protocol's read trace. The testbench sees every read of
// the two register files' registers (x1..x31, f0..f31): each register's
// flops leave its file only through the file's three read-port muxes, which
// its index selects (aq_idu_id_gpr, aq_vidu_vid_gpr_fp), and the indices on
// those ports are sampled at every cycle, reset included. `elements` are
// those 63 targets, and `never_read` the ones whose index stood on no read
// port at any cycle of the run (`read` false). No other element is judged.
static std::string reg_name(int r) {
    char nb[256];
    snprintf(nb, sizeof nb, r < 32 ? GPR_FMT : FPR_FMT, r % 32);
    return nb;
}

static std::string trace_json(const std::vector<bool>& read) {
    std::string el, never;
    for (int r = 1; r < REGS; r++) {
        std::string n = json_str(reg_name(r));
        el += (el.empty() ? "" : ", ") + n;
        if (!read[r]) never += (never.empty() ? "" : ", ") + n;
    }
    return "{\"elements\": [" + el + "], \"never_read\": [" + never + "]}";
}

// -- targets ---------------------------------------------------------------

static int list_targets(const std::string& names_file) {
    std::ifstream f(names_file);
    if (!f) usage_error("cannot open " + names_file);
    std::string name;
    printf("[");
    bool first = true;
    while (std::getline(f, name)) {
        if (name.empty() || name[0] == '#') continue;
        std::string full = SCOPE + name;
        vpiHandle h = vpi_handle_by_name((PLI_BYTE8*)full.c_str(), nullptr);
        if (!h) {
            fprintf(stderr, "warning: %s has no VPI handle, skipped\n", name.c_str());
            continue;
        }
        if (vpi_get(vpiType, h) == vpiMemory) {
            // 0.7.0: a memory is one target, its words named mem[0] to
            // mem[depth-1] in a fault (the declared index of each).
            vpiHandle it = vpi_iterate(vpiMemoryWord, h);
            int depth = 0, width = 0;
            long lo = -1, hi = -1;
            while (vpiHandle w = it ? vpi_scan(it) : nullptr) {
                std::string full_word = vpi_get_str(vpiFullName, w);
                size_t lb = full_word.rfind('[');
                if (lb == std::string::npos) usage_error("memory word without index: " + full_word);
                long idx = strtol(full_word.c_str() + lb + 1, nullptr, 10);
                if (depth == 0) width = vpi_get(vpiSize, w);
                else if (vpi_get(vpiSize, w) != width) usage_error("memory words of two widths: " + name);
                lo = depth == 0 || idx < lo ? idx : lo;
                hi = depth == 0 || idx > hi ? idx : hi;
                depth++;
                vpi_release_handle(w);
            }
            if (depth == 0 || lo != 0 || hi != depth - 1) usage_error("memory not indexed 0 to depth-1: " + name);
            printf("%s\n {\"name\": \"%s\", \"width\": %d, \"kind\": \"memory\", \"depth\": %d}",
                   first ? "" : ",", name.c_str(), width, depth);
            first = false;
        } else {
            printf("%s\n {\"name\": \"%s\", \"width\": %d, \"kind\": \"flop\"}", first ? "" : ",",
                   name.c_str(), vpi_get(vpiSize, h));
            first = false;
        }
    }
    printf("\n]\n");
    return 0;
}

// -- the testbench's own state ---------------------------------------------

struct Burst {
    uint64_t addr = 0;
    uint32_t id = 0, len = 0, size = 0, burst = 0, beat = 0;
    uint32_t err = 0;  // a write burst: some beat was outside the map (BRESP DECERR)
};

static uint64_t beat_addr(const Burst& b) {
    uint64_t bytes = 1ull << b.size;
    uint64_t aligned = b.addr & ~(bytes - 1);
    if (b.burst == 0) return b.addr;  // FIXED
    if (b.burst == 2) {               // WRAP
        uint64_t total = bytes * (b.len + 1);
        uint64_t lo = b.addr & ~(total - 1);
        return lo + ((aligned - lo + b.beat * bytes) % total);
    }
    return b.beat == 0 ? b.addr : aligned + b.beat * bytes;  // INCR
}

// Everything outside the model the rest of a run reads: the RAM, the AXI
// slave's queues, the UART and what the testbench has counted. With the
// model's state it is the whole state of a run at a cycle (the exit
// device's write ends the run, so a run that goes on has made none).
struct Bench {
    std::vector<uint8_t> ram;
    std::vector<uint8_t> dirty;  // per 4 KiB page: written since reset
    long long fim_init_cycle = -1, fim_init_instret = -1, instret = 0;
    long long reads = 0, writes = 0, bus_errors = 0;
    uint64_t first_bus_error = 0;
    std::string uart;
    std::deque<Burst> rq, wq, bq;
};

// How a run ended.
struct End {
    std::string status = "timeout", crash_reason;
    long long exit_code = -1, cycle = 0;
};

static bool in_ram(uint64_t a) { return a >= RAM_BASE && a + 16 <= RAM_BASE + RAM_BYTES; }

// The 16-byte line holding addr, as the read data lanes; false outside the map.
static bool read_line(const Bench& b, uint64_t addr, uint32_t* out) {
    uint64_t a = addr & ~15ull;
    memset(out, 0, 16);
    if (in_ram(a)) memcpy(out, b.ram.data() + (a - RAM_BASE), 16);
    else if (a == (UART_BASE & ~15ull)) reinterpret_cast<uint8_t*>(out)[5] = 0x60;  // LSR: THR empty
    else if (a != SIFIVE_TEST) return false;
    return true;
}

static void bus_error(Bench& b, uint64_t addr) {
    if (!b.bus_errors++) b.first_bus_error = addr;
}

// One write beat. True when it is the exit device's write (the run ends).
static bool write_line(Bench& b, Burst& cur, const uint32_t* data, uint32_t strb, End& end) {
    uint64_t a = beat_addr(cur) & ~15ull;
    const uint8_t* d = reinterpret_cast<const uint8_t*>(data);
    if (in_ram(a)) {
        uint64_t off = a - RAM_BASE;
        for (int i = 0; i < 16; i++)
            if (strb & (1u << i)) b.ram[off + i] = d[i];
        if (strb) b.dirty[off / PAGE] = 1;
    } else if (a == SIFIVE_TEST) {
        uint32_t v;
        memcpy(&v, d, 4);
        if (strb & 0xf) {
            if ((v & 0xffff) == 0x5555) {
                end.status = "completed";
                end.exit_code = 0;
            } else if ((v & 0xffff) == 0x3333) {
                end.status = "completed";
                end.exit_code = v >> 16;
            } else {
                end.status = "crash";
                end.crash_reason = "sifive_test write " + hex64(v);
            }
            return true;
        }
    } else if (a == (UART_BASE & ~15ull)) {
        if (strb & 1) b.uart += (char)d[0];
    } else {
        bus_error(b, beat_addr(cur));
        cur.err = 1;
    }
    return false;
}

// -- checkpoints of the testbench's state ----------------------------------

static void put_bursts(hfim_ckpt::Writer& w, const std::deque<Burst>& q) {
    w.put((uint32_t)q.size());
    for (const Burst& x : q) w.put(x);
}

static std::deque<Burst> get_bursts(hfim_ckpt::Reader& r) {
    std::deque<Burst> q;
    uint32_t n = r.get<uint32_t>();
    if (n > 64) throw hfim_ckpt::BadCheckpoints("checkpoint AXI queue too long");
    for (uint32_t i = 0; i < n; i++) q.push_back(r.get<Burst>());
    return q;
}

// A Bench as a checkpoint holds it: the fields, the AXI queues, then the RAM
// as the 8-byte words that differ from the RAM at reset (`base`), in address
// order. The encoding is canonical: two runs whose whole state is equal
// encode it to the same bytes, whichever pages each one wrote.
static std::vector<uint8_t> bench_bytes(const Bench& b, const std::vector<uint8_t>& base) {
    hfim_ckpt::Writer w;
    w.put((int64_t)b.fim_init_cycle);
    w.put((int64_t)b.fim_init_instret);
    w.put((int64_t)b.instret);
    w.put((int64_t)b.reads);
    w.put((int64_t)b.writes);
    w.put((int64_t)b.bus_errors);
    w.put(b.first_bus_error);
    w.str(b.uart);
    put_bursts(w, b.rq);
    put_bursts(w, b.wq);
    put_bursts(w, b.bq);
    std::vector<uint8_t> diff;
    uint32_t n = 0;
    for (size_t p = 0; p < b.dirty.size(); p++) {
        if (!b.dirty[p]) continue;
        for (size_t o = p * PAGE; o < (p + 1) * PAGE; o += 8) {
            if (memcmp(b.ram.data() + o, base.data() + o, 8) == 0) continue;
            uint32_t word = (uint32_t)(o / 8);
            diff.insert(diff.end(), reinterpret_cast<uint8_t*>(&word), reinterpret_cast<uint8_t*>(&word) + 4);
            diff.insert(diff.end(), b.ram.data() + o, b.ram.data() + o + 8);
            n++;
        }
    }
    w.put(n);
    w.b.insert(w.b.end(), diff.begin(), diff.end());
    return w.b;
}

// The Bench a checkpoint holds; with `ram` false the RAM is checked but not
// built (64 MiB a checkpoint).
static Bench bench_from(const std::vector<uint8_t>& bytes, const std::vector<uint8_t>& base, bool ram = true) {
    hfim_ckpt::Reader r(bytes);
    Bench b;
    b.fim_init_cycle = r.get<int64_t>();
    b.fim_init_instret = r.get<int64_t>();
    b.instret = r.get<int64_t>();
    b.reads = r.get<int64_t>();
    b.writes = r.get<int64_t>();
    b.bus_errors = r.get<int64_t>();
    b.first_bus_error = r.get<uint64_t>();
    b.uart = r.str();
    b.rq = get_bursts(r);
    b.wq = get_bursts(r);
    b.bq = get_bursts(r);
    if (ram) {
        b.ram = base;
        b.dirty.assign(RAM_BYTES / PAGE, 0);
    }
    uint32_t n = r.get<uint32_t>();
    for (uint32_t k = 0; k < n; k++) {
        uint32_t word = r.get<uint32_t>();
        r.need(8);
        if ((uint64_t)word * 8 + 8 > RAM_BYTES) throw hfim_ckpt::BadCheckpoints("checkpoint RAM word out of range");
        if (ram) {
            memcpy(b.ram.data() + (uint64_t)word * 8, r.b.data() + r.pos, 8);
            b.dirty[(uint64_t)word * 8 / PAGE] = 1;
        }
        r.pos += 8;
    }
    if (r.pos != bytes.size()) throw hfim_ckpt::BadCheckpoints("bytes after a checkpoint's testbench state");
    return b;
}

// The hash of a run's whole state: the model's serialized state and the
// testbench's, encoded as above (the RAM as its difference from the program).
static uint64_t state_hash(const std::vector<uint8_t>& model, const std::vector<uint8_t>& bench) {
    return hash_bytes(bench.data(), bench.size(), hash_bytes(model.data(), model.size()));
}

// The end of a run, and (a golden) the last cycle each register's index
// stood on a read port of its register file (-1: never), the model's state
// at the end (0.5.0) and the last cycle each register was written (-1:
// never; 0.5.0).
static std::vector<uint8_t> end_bytes(const End& e, const std::vector<uint8_t>& bench,
                                      const std::vector<int64_t>& last_read, const std::vector<uint8_t>& model,
                                      const std::vector<int64_t>& last_write, const std::string& observed) {
    hfim_ckpt::Writer w;
    w.str(e.status);
    w.str(e.crash_reason);
    w.put((int64_t)e.exit_code);
    w.put((int64_t)e.cycle);
    w.blob(bench);
    for (int64_t v : last_read) w.put(v);
    w.blob(model);
    for (int64_t v : last_write) w.put(v);
    w.str(observed);  // 0.8.0: the record's `observed` (and `observed_pending`), for a cut run
    return w.b;
}

// The fault-free run's end, for a fault run's state_equal_at_end: how it
// ended, the model's state and the testbench's (bench_bytes) then.
struct GoldenEnd {
    bool have = false;
    End end;
    std::vector<uint8_t> model, bench;
};

// What the run depends on besides the build: the RAM at reset (the program),
// the reset vector and the options that change a record. --max-cycles is not
// one: a checkpoint is used only before the cycle a run stops at.
static uint64_t run_key(const std::vector<uint8_t>& ram, uint64_t entry, long long init_addr,
                        const std::vector<Observe>& observe) {
    uint64_t h = hash_bytes(ram.data(), ram.size());
    h = hash_bytes(&entry, sizeof entry, h);
    h = hash_bytes(&init_addr, sizeof init_addr, h);
    for (const Observe& o : observe) {
        h = hash_bytes(&o.addr, sizeof o.addr, h);
        h = hash_bytes(&o.size, sizeof o.size, h);
    }
    return h;
}

// What every run of one process shares: the program and the fixed options.
struct Run {
    std::vector<uint8_t> ram;  // the RAM at reset, the program loaded
    uint64_t entry = RAM_BASE;
    long long max_cycles = 1000000;
    long long init_addr = -1;
    std::vector<Observe> observe;
    bool read_trace = false;
    bool gprs = false, trace_retire = false;
    // 0.6.0, a run without a fault: --sp-min, the lowest x2 from fim_init
    // to the end; --ram-trace, the first and last read of each RAM word.
    bool sp_min = false, ram_trace = false;
    // 0.7.0, a run without a fault: --cache-trace, each L1 line's valid
    // bit and tag over the run (Caches).
    bool cache_trace = false;
    // 0.8.0, a run without a fault: --mhcr-trace, MHCR over the run.
    bool mhcr_trace = false;
    // --diff-names FILE (a diagnosis, not used by HFIM): at each compared
    // checkpoint whose state differs, print on stderr which of the named
    // elements differ from the golden's, and which testbench fields.
    std::string diff_names;
    std::string checkpoints_out;
    size_t checkpoint_count = 64;
    bool checkpoints = false;
    hfim_ckpt::File ck;
    long long early_stop = 0;
    End ck_end;  // how the golden ended, and its testbench state then
    std::vector<uint8_t> ck_end_bench;
    // The golden's last read cycle of each integer register (its index on
    // a read port of the register file), from the checkpoint file.
    std::vector<int64_t> last_read = std::vector<int64_t>(REGS, -1);
    // The golden's model state at its end and the last cycle it wrote each
    // register, from the checkpoint file (0.5.0).
    std::vector<uint8_t> ck_end_model;
    std::vector<int64_t> last_write = std::vector<int64_t>(REGS, -1);
    // The golden's `observed` at its end (0.8.0), what a cut run reports.
    std::string ck_end_observed;
    // What a fault run's end is compared with (state_equal_at_end).
    GoldenEnd golden;
};

static void load_checkpoints(Run& run, const std::string& path) {
    run.ck = hfim_ckpt::File::parse(hfim_ckpt::read_input(path));
    if (run.ck.build != hfim_ckpt::build_id())
        throw hfim_ckpt::BadCheckpoints("the checkpoints were taken by another build of the testbench");
    if (run.ck.key != run_key(run.ram, run.entry, run.init_addr, run.observe))
        throw hfim_ckpt::BadCheckpoints(
            "the checkpoints are of another program or other --init-addr/--observe options");
    hfim_ckpt::Reader r(run.ck.end);
    run.ck_end.status = r.str();
    run.ck_end.crash_reason = r.str();
    run.ck_end.exit_code = r.get<int64_t>();
    run.ck_end.cycle = r.get<int64_t>();
    run.ck_end_bench = r.blob();
    for (int i = 0; i < REGS; i++) run.last_read[i] = r.get<int64_t>();
    run.ck_end_model = r.blob();
    for (int i = 0; i < REGS; i++) run.last_write[i] = r.get<int64_t>();
    run.ck_end_observed = r.str();
    if (r.pos != run.ck.end.size()) throw hfim_ckpt::BadCheckpoints("bytes after the golden's end");
    bench_from(run.ck_end_bench, run.ram, false);
    for (const hfim_ckpt::Checkpoint& c : run.ck.cps) bench_from(c.bench, run.ram, false);  // every one readable
    run.checkpoints = true;
}

static void checkpoints_from(Run& run, const std::string& path) {
    try {
        load_checkpoints(run, path);
    } catch (const hfim_ckpt::BadCheckpoints& e) {
        usage_error(e.what());
    }
}

// A new model at reset: no state is carried from one run to the next. The
// core does not reset its register file nor its cache arrays, so the batch
// mode builds the context and the model again for every fault.
struct Sim {
    std::unique_ptr<VerilatedContext> ctx;
    std::unique_ptr<Vc906_top> top;
    Sim() : ctx(std::make_unique<VerilatedContext>()) {
        // The model is single-threaded: without this the context starts a
        // pool of one thread per host core, for every model.
        ctx->threads(1);
        top = std::make_unique<Vc906_top>(ctx.get());
        top->clk = 0;
        top->rst_b = 0;
        top->rvba = RAM_BASE;
        top->arready = 1;
        top->awready = 1;
        top->wready = 0;
        top->rvalid = 0;
        top->bvalid = 0;
        top->rlast = 0;
        top->rresp = 0;
        top->rid = 0;
        top->bid = 0;
        top->bresp = 0;
        for (int i = 0; i < 4; i++) top->rdata[i] = 0;
        top->eval();
    }
    ~Sim() {
        top.reset();
        ctx.reset();
    }
};

static void resolve_fault(Fault& fault) {
    if (!fault.on || fault.mem) return;
    if (!resolve(fault.el)) throw BadFault("no state element " + fault.el.name);
    if (fault.bit < 0 || fault.bit >= fault.el.width)
        throw BadFault("bit " + std::to_string(fault.bit) + " outside " + fault.el.name + " (width " +
                       std::to_string(fault.el.width) + ")");
}

static const char* cause_name(unsigned v) {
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
                          const std::string& gprs, const std::string& checkpoint, const std::vector<bool>& read,
                          int equal, const std::string& golden, const std::string& observed) {
    auto num = [](long long v) { return v < 0 ? std::string("null") : std::to_string(v); };
    std::string o = "{\"protocol\": " + std::to_string(PROTOCOL) + ", \"status\": " + json_str(end.status);
    o += ", \"crash_reason\": " + (end.crash_reason.empty() ? std::string("null") : json_str(end.crash_reason));
    o += ", \"exit_code\": " + num(end.exit_code);
    o += ", \"cycles\": " + std::to_string(end.cycle);
    o += ", \"max_cycles\": " + std::to_string(run.max_cycles);
    o += ", \"fim_init_cycle\": " + num(b.fim_init_cycle);
    o += ", \"mmio_result\": null";
    o += ", \"instret\": " + std::to_string(b.instret);
    o += ", \"fim_init_instret\": " + num(b.fim_init_instret);
    o += ", \"axi_beats\": {\"r\": " + std::to_string(b.reads) + ", \"w\": " + std::to_string(b.writes) + "}";
    o += ", \"bus_errors\": " + std::to_string(b.bus_errors);
    if (b.bus_errors) o += ", \"first_bus_error\": " + json_str(hex64(b.first_bus_error));
    o += ", \"uart\": " + json_str(b.uart);
    o += ", \"observed\": " + observed;
    if (!gprs.empty()) o += ", \"gprs\": " + gprs;
    o += ", \"fault\": ";
    if (!fault.on) {
        o += "null";
    } else {
        if (fault.mem) {
            // 0.6.0: a fault in the RAM (PROTOCOL.md, Memory faults).
            std::string bits;
            for (int v : fault.bits) bits += (bits.empty() ? "" : ", ") + std::to_string(v);
            o += "{\"target\": \"memory\", \"address\": " + json_str(hex64(fault.addr)) +
                 ", \"size\": " + std::to_string(fault.size) + ", \"bits\": [" + bits + "]" +
                 ", \"cycle\": " + std::to_string(fault.cycle) + ", \"model\": " + json_str(fault.model_name) +
                 ", \"width\": " + std::to_string(8 * fault.size);
        } else {
            o += "{\"target\": " + json_str(fault.el.name) + ", \"bit\": " + std::to_string(fault.bit) +
                 ", \"cycle\": " + std::to_string(fault.cycle) + ", \"model\": " + json_str(fault.model_name) +
                 ", \"width\": " + std::to_string(fault.el.width);
        }
        o += std::string(", \"applied\": ") + (fault.applied ? "true" : "false");
        if (fault.applied)
            o += ", \"before\": " + json_str(words_hex(fault.before)) + ", \"after\": " + json_str(words_hex(fault.after)) +
                 ", \"reapplied\": " + std::to_string(fault.reapplied) + ", \"instret\": " + std::to_string(fault.instret);
        if (fault.applied && !fault.cache_line.empty()) o += ", \"cache_line\": " + fault.cache_line;
        // 0.5.0, last: whether the run's whole state at its end is the
        // golden's at the golden's end (PROTOCOL.md, State at the end).
        o += std::string(", \"state_equal_at_end\": ") + (equal ? "true" : "false") + "}";
    }
    if (run.read_trace) o += ", \"read_trace\": " + trace_json(read);
    o += golden;
    if (!checkpoint.empty()) o += ", \"checkpoint\": " + checkpoint;
    o += "}";
    return o;
}

static std::string gprs_json(std::vector<Element>& gpr) {
    std::string o = "{";
    for (int r = 1; r < 32; r++)
        o += (r > 1 ? ", " : "") + json_str("x" + std::to_string(r)) + ": " + json_str(words_hex(read_words(gpr[r])));
    return o + "}";
}

// --diff-names: why a compared state is not the golden's.
static void diag_diff(Vc906_top* top, const std::vector<uint8_t>& cur, const hfim_ckpt::Checkpoint& g,
                      std::vector<Element>& els, long long cycle, const Bench& b, const Run& run) {
    std::vector<std::vector<uint32_t>> mine;
    for (Element& e : els) mine.push_back(read_words(e));
    hfim_ckpt::restore_model(*top, g.model);
    std::string names;
    int n = 0;
    for (size_t i = 0; i < els.size(); i++)
        if (read_words(els[i]) != mine[i]) {
            if (n++ < 12) names += " " + els[i].name;
        }
    hfim_ckpt::restore_model(*top, cur);
    size_t bytes = 0;
    for (size_t i = 0; i < cur.size() && i < g.model.size(); i++) bytes += cur[i] != g.model[i];
    Bench gb = bench_from(g.bench, run.ram);
    std::string bf;
    if (gb.instret != b.instret) bf += " instret";
    if (gb.reads != b.reads || gb.writes != b.writes) bf += " axi_beats";
    if (gb.fim_init_cycle != b.fim_init_cycle) bf += " fim_init";
    if (gb.uart != b.uart || gb.bus_errors != b.bus_errors) bf += " uart/bus_errors";
    if (gb.rq.size() != b.rq.size() || gb.wq.size() != b.wq.size() || gb.bq.size() != b.bq.size()) bf += " axi_queues";
    if (gb.ram != b.ram) bf += " ram";
    fprintf(stderr, "diff %lld model_bytes %zu elements %d%s | bench%s\n", cycle, bytes, n, names.c_str(), bf.c_str());
}

// What the slave drives until the next edge, from its queues.
static void drive(Vc906_top* top, Bench& b) {
    top->arready = b.rq.size() < AXI_DEPTH;
    top->awready = b.wq.size() < AXI_DEPTH;
    top->wready = !b.wq.empty();
    top->rvalid = !b.rq.empty();
    if (!b.rq.empty()) {
        const Burst& cur = b.rq.front();
        uint32_t line[4];
        bool ok = read_line(b, beat_addr(cur), line);
        if (!ok && cur.beat == 0) bus_error(b, beat_addr(cur));
        for (int i = 0; i < 4; i++) top->rdata[i] = line[i];
        top->rid = cur.id;
        top->rlast = cur.beat == cur.len;
        top->rresp = ok ? 0 : 3;
    } else {
        for (int i = 0; i < 4; i++) top->rdata[i] = 0;
        top->rid = 0;
        top->rlast = 0;
        top->rresp = 0;
    }
    top->bvalid = !b.bq.empty();
    top->bid = b.bq.empty() ? 0 : b.bq.front().id;
    top->bresp = (!b.bq.empty() && b.bq.front().err) ? 3 : 0;
}

// 0.8.0, the writes pending at the end of a run with the D-cache on: the
// exit store is strongly ordered but does not wait for older stores to RAM,
// so one that misses (its line's fill waiting for a dirty victim's
// write-back) can still be in the store buffer, and that victim in the
// victim buffer, when the exit store reaches the bus and ends the run.
// What a load would read is then the end's caches and RAM with those
// writes on top, in order: the victim buffer's line once it holds all of
// it and has not written it (VB_BUS_REQ, VB_BUS_WFC; its data is older than
// any pending store), then the store buffer entries older than the exit
// store (its entry's age bits, aq_lsu_stb.v:649; every busy entry when the
// run ended otherwise: a timeout or a trap), oldest first, each its 8-byte
// word's strobed bytes. Which entries are older is followed over the run
// (`older`, StbOrder): the entries busy when the exit store entered the
// buffer, each dropped as it goes idle (an idle entry's clock is gated, so
// its age bits go stale). A run that ended at the exit store without the
// testbench seeing it enter (only a run restored from a checkpoint taken in
// between) applies no entry and counts the busy ones as unordered. Nothing the core does after the end counts: the model is not
// clocked on. An entry whose data is not ready yet (it waits for a
// forwarded result, stb_entry_src2_depd) is not applied and is counted as
// unready.
static const char* VB = "x_cpu_top.x_aq_top_0.x_aq_core.x_aq_lsu_top.x_aq_lsu_vb.";
static const uint32_t VB_BUS_REQ = 1, VB_BUS_WFC = 2;  // aq_lsu_vb.v:268-269
static const uint32_t STB_RDL = 6;                     // aq_lsu_stb_entry.v:331

// Which store buffer entries are older than the exit store, followed after
// every rising edge: the entries' states, and the address of one that
// turns busy.
struct StbOrder {
    std::vector<Element> state, pa, age;
    uint32_t prev = 0, older = 0;
    bool have_exit = false;
    void start() {
        for (int e = 0; e < STB_DEPTH; e++)
            for (auto* v : {&state, &pa, &age}) {
                const char* n = v == &state ? "stb_cur_state" : v == &pa ? "stb_entry_pa" : "stb_entry_age";
                v->push_back(Element{std::string(STB) + std::to_string(e) + "." + n});
                if (!resolve(v->back())) usage_error("no state element " + v->back().name);
            }
        // A restored state: an exit store already in the buffer (its age
        // bits are live while it is busy).
        prev = busy();
        for (int e = 0; e < STB_DEPTH; e++)
            if (((prev >> e) & 1) && is_exit(e)) have_exit = true, older = read_words(age[e])[0] & prev & ~(1u << e);
    }
    uint32_t busy() {
        uint32_t m = 0;
        for (int e = 0; e < STB_DEPTH; e++) m |= (read_words(state[e])[0] != 0 ? 1u : 0u) << e;
        return m;
    }
    bool is_exit(int e) {
        std::vector<uint32_t> w = read_words(pa[e]);
        return ((((uint64_t)w[1] << 32) | w[0]) & ~15ull) == SIFIVE_TEST;
    }
    void poll() {
        uint32_t now = busy(), fresh = now & ~prev;
        for (int e = 0; e < STB_DEPTH; e++)
            if (((fresh >> e) & 1) && !have_exit && is_exit(e)) have_exit = true, older = now & ~(1u << e);
        older &= now;
        prev = now;
    }
    void release() {
        for (auto* v : {&state, &pa, &age})
            for (Element& x : *v)
                if (x.h) vpi_release_handle(x.h), x.h = nullptr;
    }
};

struct Pending {
    std::map<uint64_t, uint8_t> bytes;  // RAM offset -> value, the later write's
    int stores = 0, unready = 0, unordered = 0;
    bool victim = false;
    bool any() const { return stores || unready || unordered || victim; }
    std::string json() const {
        return "{\"stores\": " + std::to_string(stores) + ", \"victim\": " + (victim ? "true" : "false") +
               ", \"unready\": " + std::to_string(unready) + ", \"unordered\": " + std::to_string(unordered) + "}";
    }
};

static uint64_t read_u64(const std::string& name) {
    Element e{name};
    if (!resolve(e)) usage_error("no state element " + name);
    std::vector<uint32_t> w = read_words(e);
    vpi_release_handle(e.h);
    return ((w.size() > 1 ? (uint64_t)w[1] : 0) << 32) | w[0];
}

static std::string observed_json(const std::vector<Observe>& observe, const std::vector<uint8_t>& ram,
                                 const Pending& pend) {
    return observed_json_impl(observe, ram, pend.bytes);
}

static Pending pending_writes(uint32_t older, bool unknown) {
    Pending p;
    if (!dcache_on()) return p;
    uint32_t vs = (uint32_t)read_u64(std::string(VB) + "vb_cur_state");
    if (vs == VB_BUS_REQ || vs == VB_BUS_WFC) {
        uint64_t a = read_u64(std::string(VB) + "vb_addr") << 6;
        if (a >= RAM_BASE && a + 64 <= RAM_BASE + RAM_BYTES) {
            p.victim = true;
            for (int q = 0; q < 4; q++) {
                Element e{std::string(VB) + "vb_data" + std::to_string(q)};
                if (!resolve(e)) usage_error("no state element " + e.name);
                std::vector<uint32_t> w = read_words(e);
                vpi_release_handle(e.h);
                for (int i = 0; i < 16; i++) p.bytes[a - RAM_BASE + 16 * q + i] = (uint8_t)(w[i / 4] >> (8 * (i % 4)));
            }
        }
    }
    struct Entry {
        uint32_t state, bytes, age;
        uint64_t pa, data;
        bool depd;
    };
    std::vector<Entry> en;
    for (int e = 0; e < STB_DEPTH; e++) {
        std::string n = std::string(STB) + std::to_string(e) + ".";
        en.push_back(Entry{(uint32_t)read_u64(n + "stb_cur_state"), (uint32_t)read_u64(n + "stb_entry_bytes_vld"),
                           (uint32_t)read_u64(n + "stb_entry_age"), read_u64(n + "stb_entry_pa"),
                           read_u64(n + "stb_entry_data"), (read_u64(n + "stb_entry_src2_depd") & 1) != 0});
    }
    std::vector<int> older_entries;
    for (int e = 0; e < STB_DEPTH; e++) {
        const Entry& x = en[e];
        if (x.state == 0 || x.state == STB_RDL || x.state == STB_WRDL) continue;
        uint64_t a = x.pa & ~7ull;
        if (a < RAM_BASE || a + 8 > RAM_BASE + RAM_BYTES) continue;
        if (unknown) p.unordered++;
        else if ((older >> e) & 1) older_entries.push_back(e);
    }
    std::vector<int>& older_v = older_entries;
    // Oldest first: an entry's age bits are the entries older than it.
    std::sort(older_v.begin(), older_v.end(), [&](int i, int j) {
        return __builtin_popcount(en[i].age) < __builtin_popcount(en[j].age);
    });
    for (int e : older_v) {
        const Entry& x = en[e];
        if (x.depd) {
            p.unready++;
            continue;
        }
        p.stores++;
        uint64_t a = (x.pa & ~7ull) - RAM_BASE;
        for (int i = 0; i < 8; i++)
            if (x.bytes & (1u << i)) p.bytes[a + i] = (uint8_t)(x.data >> (8 * i));
    }
    return p;
}

// One run on `m`, with the fault resolved on it; its JSON record. From
// reset, or with --checkpoints from the golden's last checkpoint at or
// before the fault's cycle (until then the run is the golden). With `out`
// (a run without a fault) also its end, as a fault run compares it.
static std::string simulate(const Run& run, Fault& fault, Sim& m, GoldenEnd* out = nullptr) {
    Vc906_top* top = m.top.get();
    const long long max_cycles = run.max_cycles, init_addr = run.init_addr;
    Bench b;
    b.ram = run.ram;
    b.dirty.assign(RAM_BYTES / PAGE, 0);
    End end;
    top->rvba = run.entry;
    top->eval();
    const bool recording = !run.checkpoints_out.empty();
    hfim_ckpt::Recorder rec;
    rec.most = run.checkpoint_count;

    long long cycle = -RESET_CYCLES;
    long long restored = -1, compared = 0, cut = -1, compare_left = 0;
    std::vector<uint8_t> model, bench;
    hfim_ckpt::MemSave saver;
    // The register files' ports, sampled every cycle by a golden that
    // records (its last read and last write of each register), by
    // --read-trace (whether a register is ever read) and by --trace-retire.
    std::vector<int64_t> last_read(REGS, -1), last_write(REGS, -1);
    std::vector<bool> read(REGS, false);
    std::vector<int> written;  // the registers this cycle's rising edge writes
    std::vector<Element> ports;  // int src 0-2, fp src 0-2, wb0, wb1, fp wb_vld, fp wb_reg
    const bool sample = recording || run.trace_retire || run.read_trace;
    if (sample) {
        for (const char* n : GPR_SRC) ports.push_back(Element{std::string(GPR_PORT) + n});
        for (const char* n : FPR_SRC) ports.push_back(Element{std::string(FPR_PORT) + n});
        for (const char* n : GPR_WB) ports.push_back(Element{std::string(GPR_PORT) + n});
        for (const char* n : FPR_WB) ports.push_back(Element{std::string(FPR_PORT) + n});
        for (Element& e : ports)
            if (!resolve(e)) usage_error("no register-file port " + e.name + " (a build without its .vlt rule)");
    }
    // A bit flip compared with the golden: the integer registers, to set
    // the ones the golden never reads again to the golden's value.
    std::vector<Element> gpr;
    std::string unread;
    std::vector<int> unread_regs;
    if (run.checkpoints && fault.on && fault.model == BITFLIP && run.early_stop > 0) {
        gpr.resize(REGS);
        for (int r = 1; r < REGS; r++) {
            char nb[256];
            snprintf(nb, sizeof nb, r < 32 ? GPR_FMT : FPR_FMT, r % 32);
            gpr[r].name = nb;
            if (!resolve(gpr[r])) usage_error(std::string("no state element ") + nb);
        }
    }
    if (run.checkpoints && fault.on) {
        const hfim_ckpt::Checkpoint* c = run.ck.at_or_before(fault.cycle);
        if (c && c->cycle < max_cycles) {
            hfim_ckpt::restore_model(*top, c->model);
            b = bench_from(c->bench, run.ram);
            cycle = restored = c->cycle;
        }
        // A stuck-at goes on writing its bit: a state equal to the golden's
        // at one cycle says nothing of the next. A golden that ran past
        // this run's last cycle is not how this run ends.
        if (fault.model == BITFLIP && run.ck_end.cycle < max_cycles) compare_left = run.early_stop;
    }

    // 0.8.0: which store buffer entries are older than the exit store.
    StbOrder order;
    order.start();

    // --sp-min: x2 through the register file; --ram-trace: the first and
    // last cycle each 8-byte RAM word was read, kept per 4 KiB page as the
    // pages are read (a whole 64 MiB array would be 128 MiB of counters).
    Element sp;
    uint64_t sp_low = 0;
    bool sp_have = false;
    if (run.sp_min) {
        char nb[256];
        snprintf(nb, sizeof nb, GPR_FMT, 2);
        sp.name = nb;
        if (!resolve(sp)) usage_error(std::string("--sp-min: no state element ") + nb);
    }
    std::vector<std::vector<int64_t>> ram_reads(run.ram_trace ? RAM_BYTES / PAGE : 0);
    auto ram_read = [&](uint64_t off, long long c) {
        std::vector<int64_t>& pg = ram_reads[off / PAGE];
        if (pg.empty()) pg.assign(2 * PAGE / 8, -1);
        size_t w = 2 * (off % PAGE / 8);
        if (pg[w] < 0) pg[w] = c;
        pg[w + 1] = c;
    };

    // --cache-trace: the line state of both L1 caches from reset; a fault
    // in a word of the I-cache's data array: the line it is in.
    std::vector<Cache> caches;
    // 0.8.0, with --cache-trace: the I-cache's refill reads (the l1i check)
    // and the core's stores, each store buffer entry as it leaves the
    // buffer into the cache or onto the bus (aq_lsu_stb_entry.v:455; its
    // state, address, data and byte strobes before that edge), applied in
    // order over the RAM at reset (the l1d check of dirty lines).
    Fetched fetched;
    std::map<uint64_t, uint8_t> stores;
    std::vector<std::vector<Element>> stb;
    struct Pop {
        uint64_t pa, data;
        uint32_t bytes;
    };
    std::vector<Pop> pops;
    if (run.cache_trace) {
        caches.push_back(icache());
        caches.push_back(dcache());
        caches[0].fetched = &fetched;
        for (Cache& c : caches) c.start();
        for (int e = 0; e < STB_DEPTH; e++) {
            std::vector<Element> el;
            for (const char* n : STB_VARS) {
                el.push_back(Element{std::string(STB) + std::to_string(e) + "." + n});
                if (!resolve(el.back())) usage_error("no store buffer element " + el.back().name + " (a build without its .vlt rule)");
            }
            stb.push_back(el);
        }
    }
    Mhcr mhcr;
    uint64_t mhcr_reset = 0, mhcr_now = 0, mhcr_init = 0;
    int de_seen = 0;  // the DE values seen in the injection window: bit 0 for 0, bit 1 for 1
    std::string mhcr_changes;
    if (run.mhcr_trace) mhcr.resolve_all();
    // A fault in a word of a cache's data array: the line it is in.
    Cache fcache;
    int fset = -1, fway = -1, fcell = -1;
    bool fdata = false;
    if (fault.on && !fault.mem && fault.el.name.compare(0, strlen(ICACHE), ICACHE) == 0) {
        fcache = icache();
        fdata = true;
    } else if (fault.on && !fault.mem &&
               fault.el.name.compare(0, strlen(DCACHE) + 27, std::string(DCACHE) + "x_aq_dcache_data_array_bank") == 0) {
        fcache = dcache();
        fdata = true;
    }
    if (fdata && !fcache.line_of(fault.el.name, fset, fway, fcell)) fset = -1;

    while (cycle < max_cycles) {
        if (recording && rec.due(cycle)) {
            hfim_ckpt::Checkpoint c;
            c.cycle = cycle;
            saver.save(*top, c.model);
            c.bench = bench_bytes(b, run.ram);
            c.hash = state_hash(c.model, c.bench);
            rec.add(std::move(c));
        } else if (compare_left > 0 && fault.applied && cycle > fault.cycle &&
                   (uint64_t)cycle % run.ck.every == 0) {
            const hfim_ckpt::Checkpoint* g = run.ck.at(cycle);
            if (!g) {
                compare_left = 0;  // the golden had ended by now: this run has not
            } else {
                compare_left--;
                compared++;
                // The model's state first, byte for byte; the testbench's
                // (the RAM as its difference from the program) only when it
                // is equal, and then the hash too. Nothing is taken as
                // equal on a hash alone.
                saver.save(*top, model);
                if (model == g->model) {
                    bench = bench_bytes(b, run.ram);
                    if (bench == g->bench && state_hash(model, bench) == g->hash) {
                        cut = cycle;
                        break;
                    }
                } else if (!gpr.empty()) {
                    // A register whose index the golden never puts on a read
                    // port again (last_read < this cycle) reaches nothing:
                    // aq_idu_id_gpr's reg_dout of x<n> leaves the module only
                    // through the three read-port muxes, selected by that
                    // index, and is otherwise only rewritten. If the state
                    // differs in such registers alone, the run is the
                    // golden's from here on (the faulty run reads what the
                    // golden reads, by induction) and no record field holds
                    // them: equal once they are set to the golden's values.
                    // Both states are evaluated once (no clock edge: the
                    // flip-flops stay, the combinational values follow).
                    std::vector<int> cand;
                    for (int r = 1; r < REGS; r++)
                        if (run.last_read[r] < cycle) cand.push_back(r);
                    if (!cand.empty()) {
                        std::vector<std::vector<uint32_t>> gold;
                        std::vector<uint8_t> g2, f2;
                        hfim_ckpt::restore_model(*top, g->model);
                        for (int r : cand) gold.push_back(read_words(gpr[r]));
                        top->eval();
                        saver.save(*top, g2);
                        hfim_ckpt::restore_model(*top, model);
                        std::string differ;
                        for (size_t i = 0; i < cand.size(); i++)
                            if (read_words(gpr[cand[i]]) != gold[i]) {
                                differ += std::string(differ.empty() ? "" : ", ") + "\"" +
                                          (cand[i] < 32 ? "x" : "f") + std::to_string(cand[i] % 32) + "\"";
                                write_words(gpr[cand[i]], gold[i]);
                                unread_regs.push_back(cand[i]);
                            }
                        top->eval();
                        saver.save(*top, f2);
                        hfim_ckpt::restore_model(*top, model);  // the run goes on from its own state
                        if (!differ.empty() && f2 == g2) {
                            bench = bench_bytes(b, run.ram);
                            if (bench == g->bench && state_hash(g->model, bench) == g->hash) {
                                cut = cycle;
                                unread = differ;
                                break;
                            }
                        }
                        unread_regs.clear();
                    }
                }
                if (!run.diff_names.empty()) {
                    static std::vector<Element> els;
                    if (els.empty()) {
                        std::ifstream f(run.diff_names);
                        std::string nm;
                        while (std::getline(f, nm)) {
                            Element e;
                            e.name = nm;
                            if (!nm.empty() && resolve(e)) els.push_back(e);
                        }
                    }
                    diag_diff(top, model, *g, els, cycle, b, run);
                }
            }
        }

        top->rst_b = cycle >= 0;
        top->clk = 0;
        top->eval();
        if (sample) {
            // What the read-port muxes and the write strobes hold before
            // this rising edge (the values the edge captures).
            for (int i = 0; i < 6; i++) {
                unsigned idx = read_words(ports[i])[0] & 31;
                if (i >= 3) last_read[32 + idx] = cycle, read[32 + idx] = true;  // f0 is a register
                else if (idx) last_read[idx] = cycle, read[idx] = true;
                if (run.trace_retire && i < 3 && idx) fprintf(stderr, "rd %lld %u\n", cycle, idx);
            }
            // The writes this edge makes: an integer register takes the data
            // of exactly one of wb0 and wb1 (both keep it), a floating-point
            // one that of the FPU's port when its index is wb_reg.
            written.clear();
            uint32_t wb0 = read_words(ports[6])[0], wb1 = read_words(ports[7])[0];
            for (int r = 1; r < 32; r++)
                if (((wb0 >> r) & 1) != ((wb1 >> r) & 1)) written.push_back(r);
            if (read_words(ports[8])[0] & 1) written.push_back(32 + (int)(read_words(ports[9])[0] & 31));
            if (run.trace_retire && top->rst_b)
                for (int i = 0; i < 2; i++) {
                    uint32_t v = read_words(ports[6 + i])[0];
                    for (int r = 1; r < 32; r++)
                        if (v & (1u << r)) fprintf(stderr, "wb %lld %d %d\n", cycle, r, i);
                }
        }
        // The store buffer entries this edge pops (a store into the cache or
        // onto the bus; not a cache operation, STB_WRDL).
        pops.clear();
        for (std::vector<Element>& el : stb) {
            if (!(read_words(el[0])[0] & 1) || read_words(el[1])[0] == STB_WRDL) continue;
            std::vector<uint32_t> pa = read_words(el[2]), d = read_words(el[3]);
            pops.push_back({((uint64_t)pa[1] << 32) | pa[0], ((uint64_t)d[1] << 32) | d[0], read_words(el[4])[0]});
        }

        // The handshakes this rising edge completes: the core's outputs as
        // they stand before the edge, against what the slave drives (and,
        // for the I-cache's refills, the read data it drives).
        bool ar = top->arvalid && top->arready;
        bool aw = top->awvalid && top->awready;
        bool w = top->wvalid && top->wready;
        bool r = top->rvalid && top->rready;
        bool bh = top->bvalid && top->bready;
        Burst nar, naw;
        uint32_t wdata[4] = {0, 0, 0, 0};
        uint32_t wstrb = top->wstrb;
        if (ar) {
            nar.addr = top->araddr;
            nar.id = top->arid;
            nar.len = top->arlen;
            nar.size = top->arsize;
            nar.burst = top->arburst;
        }
        if (aw) {
            naw.addr = top->awaddr;
            naw.id = top->awid;
            naw.len = top->awlen;
            naw.size = top->awsize;
            naw.burst = top->awburst;
        }
        if (w)
            for (int i = 0; i < 4; i++) wdata[i] = top->wdata[i];
        uint32_t rdata_now[4];
        for (int i = 0; i < 4; i++) rdata_now[i] = top->rdata[i];
        bool wlast = top->wlast;
        bool retire = top->rst_b && top->retire;
        uint64_t rpc = top->retire_pc;
        bool trap = top->rst_b && top->expt_vld;
        unsigned cause = top->expt_vec;

        if (trap) {
            end.status = "crash";
            end.crash_reason = "trap: " + std::string(cause_name(cause)) + " (mcause " + std::to_string(cause) + ")";
            if (b.bus_errors) end.crash_reason += ", first bus error at " + hex64(b.first_bus_error);
            break;
        }

        top->clk = 1;
        top->eval();
        for (int r : written) last_write[r] = cycle;

        // The fault is written after this edge: an instruction the edge
        // retires precedes it (fault.instret counts it, 0.5.0).
        for (Cache& c : caches) c.poll(cycle);
        order.poll();
        for (const Pop& p : pops) {
            // The entry's 8-byte word, its byte strobes in address order.
            uint64_t a = p.pa & ~7ull;
            if (a < RAM_BASE || a + 8 > RAM_BASE + RAM_BYTES) continue;
            for (int i = 0; i < 8; i++)
                if (p.bytes & (1u << i)) stores[a - RAM_BASE + i] = (uint8_t)(p.data >> (8 * i));
        }
        if (fault.on && !fault.mem && cycle >= fault.cycle && (fault.model != BITFLIP || cycle == fault.cycle)) {
            apply(fault, top, b.instret + (retire ? 1 : 0));
            if (fset >= 0 && fault.cache_line.empty()) {
                // The line's state as the fault finds it (a data word
                // changes no tag; 0.8.0, a D-cache word: the bit of its
                // byte and the line's dirty bit).
                uint64_t t;
                bool v = fcache.read(fset, fway, t, true);
                int bit = fcell * fcache.word_bits;
                bool d = fcache.key == "l1d";
                fault.cache_line = "{\"cache\": " + json_str(fcache.key) + ", \"set\": " + std::to_string(fset) +
                                   ", \"way\": " + std::to_string(fway) + ", \"line\": " +
                                   std::to_string(fset * fcache.ways + fway) + ", \"byte\": " + std::to_string(bit / 8) +
                                   (d ? ", \"bit\": " + std::to_string(bit % 8) : std::string()) +
                                   ", \"valid\": " + (v ? "true" : "false") + ", \"tag\": " + json_str(hex64(t)) +
                                   (d ? std::string(", \"dirty\": ") + (fcache.line_dirty(fset, fway) ? "true" : "false")
                                      : std::string()) +
                                   "}";
            }
        }

        if (retire) {
            b.instret++;
            if ((long long)rpc == init_addr && b.fim_init_cycle < 0) {
                b.fim_init_cycle = cycle;
                b.fim_init_instret = b.instret;
            }
            if (run.trace_retire) fprintf(stderr, "retire %lld %lld %llx\n", cycle, b.instret, (unsigned long long)rpc);
        }
        if (run.mhcr_trace) {
            // MHCR after this edge: before cycle 0 its value at reset.
            uint64_t v = mhcr.value();
            if (cycle < 0) mhcr_reset = v;
            else if (v != mhcr_now) mhcr_changes += (mhcr_changes.empty() ? "[" : ", [") + std::to_string(cycle) + ", " +
                                                    json_str(hex64(v)) + "]";
            mhcr_now = v;
            if (b.fim_init_cycle == cycle) mhcr_init = v;
            if (cycle >= 0 && (init_addr < 0 || b.fim_init_cycle >= 0)) de_seen |= 1 << ((v >> 1) & 1);
        }

        // The slave's state after the edge.
        bool done = false;
        if (r) {
            Burst& cur = b.rq.front();
            if (run.cache_trace && cur.id <= 1) {
                uint64_t a = beat_addr(cur) & ~15ull;
                if (in_ram(a)) {
                    std::vector<uint8_t>& f = fetched[a];
                    f.resize(16);
                    for (int i = 0; i < 4; i++)
                        for (int k = 0; k < 4; k++) f[4 * i + k] = (uint8_t)(rdata_now[i] >> (8 * k));
                }
            }
            if (run.ram_trace) {
                // The beat's 16-byte line, driven after the last edge.
                uint64_t a = beat_addr(cur) & ~15ull;
                if (in_ram(a)) ram_read(a - RAM_BASE, cycle), ram_read(a - RAM_BASE + 8, cycle);
            }
            if (cur.beat++ == cur.len) b.rq.pop_front();
            b.reads++;
        }
        if (ar) b.rq.push_back(nar);
        if (w) {
            Burst& cur = b.wq.front();
            done = write_line(b, cur, wdata, wstrb, end);
            b.writes++;
            // A stuck-at memory fault is forced again after a write beat
            // into any byte of its access, before anything reads it.
            if (fault.mem && fault.applied && fault.model != BITFLIP) {
                uint64_t a = beat_addr(cur) & ~15ull;
                bool hit = false;
                for (int i = 0; i < 16; i++)
                    hit = hit || ((wstrb & (1u << i)) && a + i >= fault.addr && a + i < fault.addr + fault.size);
                if (hit) apply_memory(fault, b.ram.data() + (fault.addr - RAM_BASE), false);
            }
            if (cur.beat++ == cur.len || wlast) {
                b.bq.push_back(cur);
                b.wq.pop_front();
            }
        }
        if (aw) b.wq.push_back(naw);
        if (bh) b.bq.pop_front();
        // A memory fault: after the edge and its write beat, before the
        // slave drives the next read data. Its page joins the RAM a
        // checkpoint and state_equal_at_end compare.
        if (fault.mem && cycle == fault.cycle) {
            apply_memory(fault, b.ram.data() + (fault.addr - RAM_BASE), true);
            fault.instret = b.instret;
            b.dirty[(fault.addr - RAM_BASE) / PAGE] = 1;
        }
        if (run.sp_min && cycle >= 0 && (init_addr < 0 || b.fim_init_cycle >= 0)) {
            std::vector<uint32_t> v = read_words(sp);
            uint64_t x = ((uint64_t)v[1] << 32) | v[0];
            if (!sp_have || x < sp_low) sp_low = x, sp_have = true;
        }
        if (done) break;

        // What the slave drives until the next edge.
        drive(top, b);
        // No eval here: the next falling edge's eval settles these inputs.
        cycle++;
    }
    end.cycle = cycle;
    // state_equal_at_end (a fault run): its state at its end is the
    // golden's at the golden's end, model and testbench byte for byte.
    int equal = -1;
    if (cut >= 0) {
        // From here on the run is the golden: it ends as the golden did.
        // Its state is the golden's then, but for registers the golden
        // never reads again set to the golden's values (`unread`): the run
        // to the end keeps its own value of such a register until the
        // golden writes it (with the golden's data, as everything else is
        // the golden's), so its end is the golden's when the golden writes
        // each of them at or after the cut.
        end = run.ck_end;
        b = bench_from(run.ck_end_bench, run.ram);
        equal = 1;
        for (int r : unread_regs)
            if (run.last_write[r] < cut) equal = 0;
    } else if (fault.on || out || recording) {
        saver.save(*top, model);
        bench = bench_bytes(b, run.ram);
        if (fault.on) {
            const GoldenEnd& g = run.golden;
            if (!g.have) throw std::logic_error("a fault run without the golden's end");
            equal = end.status == g.end.status && end.crash_reason == g.end.crash_reason &&
                    end.exit_code == g.end.exit_code && end.cycle == g.end.cycle && model == g.model &&
                    bench == g.bench;
        }
        if (out) {
            out->have = true;
            out->end = end;
            out->model = model;
            out->bench = bench;
        }
    }

    // `observed`: the end's caches and RAM with the writes pending then on
    // top (pending_writes); the record says which, when there are any. A
    // cut run reports the golden's, from the checkpoint file.
    Pending pend;
    std::string observed;
    if (cut >= 0) {
        observed = run.ck_end_observed;
    } else {
        bool exited = end.status == "completed" || end.crash_reason.compare(0, 11, "sifive_test") == 0;
        uint32_t older = exited ? order.older : order.busy();
        pend = pending_writes(older, exited && !order.have_exit);
        observed = observed_json(run.observe, b.ram, pend);
        if (pend.any()) observed += ", \"observed_pending\": " + pend.json();
    }
    order.release();
    if (recording) {
        rec.file.build = hfim_ckpt::build_id();
        rec.file.key = run_key(run.ram, run.entry, run.init_addr, run.observe);
        rec.file.end = end_bytes(end, bench, last_read, model, last_write, observed);
        hfim_ckpt::write_output(run.checkpoints_out, rec.file.bytes());
    }
    std::string ck;
    if (run.checkpoints && fault.on) {
        auto num = [](long long v) { return v < 0 ? std::string("null") : std::to_string(v); };
        ck = "{\"restored\": " + num(restored) + ", \"compared\": " + std::to_string(compared) +
             ", \"cut\": " + num(cut) + (unread.empty() ? "" : ", \"unread\": [" + unread + "]") + "}";
    }
    std::string gprs;
    if (run.gprs) {
        std::vector<Element> gpr(32);
        for (int r = 1; r < 32; r++) {
            char nb[256];
            snprintf(nb, sizeof nb, GPR_FMT, r);
            gpr[r].name = nb;
            if (!resolve(gpr[r])) usage_error(std::string("--gprs: no state element ") + nb);
        }
        gprs = gprs_json(gpr);
        for (int r = 1; r < 32; r++) vpi_release_handle(gpr[r].h);
    }
    std::string golden;
    if (run.sp_min) {
        golden += ", \"sp_min\": " + (sp_have ? json_str(hex64(sp_low)) : std::string("null"));
        vpi_release_handle(sp.h);
    }
    if (run.ram_trace) {
        // The --observe bytes are read at the end.
        for (const Observe& ob : run.observe)
            for (uint64_t o = (ob.addr - RAM_BASE) & ~7ull; o < ob.addr - RAM_BASE + ob.size; o += 8)
                ram_read(o, end.cycle);
        golden += ", \"ram_trace\": {\"word\": 8, \"reads\": [";
        bool first = true;
        for (size_t p = 0; p < ram_reads.size(); p++)
            for (size_t w = 0; w < ram_reads[p].size(); w += 2)
                if (ram_reads[p][w] >= 0) {
                    golden += (first ? "[" : ", [") + std::to_string(RAM_BASE + p * PAGE + w / 2 * 8) + ", " +
                              std::to_string(ram_reads[p][w]) + ", " + std::to_string(ram_reads[p][w + 1]) + "]";
                    first = false;
                }
        golden += "]}";
    }
    if (run.cache_trace) {
        // Every byte the core stored (the pending stores too), read as
        // `observed` reads it, against the last store to it.
        for (const auto& pb : pend.bytes) stores[pb.first] = pb.second;
        std::unique_ptr<Cache> dc;
        if (dcache_on()) dc = std::make_unique<Cache>(dcache());
        std::map<uint64_t, int> ways;
        size_t same = 0;
        for (const auto& st : stores) {
            auto it = pend.bytes.find(st.first);
            uint8_t v = it != pend.bytes.end() ? it->second : view(dc.get(), b.ram, RAM_BASE + st.first, 1, ways)[0];
            same += v == st.second;
        }
        if (dc) dc->release();
        std::string stored = "{\"bytes\": " + std::to_string(stores.size()) + ", \"equal\": " + std::to_string(same) + "}";
        golden += ", \"cache_trace\": {";
        for (size_t i = 0; i < caches.size(); i++)
            golden += (i ? ", " : "") + json_str(caches[i].key) + ": " +
                      caches[i].json(b.ram, run.ram, stores, caches[i].key == "l1d" ? stored : "");
        golden += "}";
    }
    if (run.mhcr_trace) {
        auto val = [](uint64_t v) { return json_str(hex64(v)); };
        bool init_ok = init_addr < 0 || b.fim_init_cycle >= 0;
        golden += ", \"mhcr\": {\"reset\": " + val(mhcr_reset) + ", \"changes\": [" + mhcr_changes + "]" +
                  ", \"fim_init\": " + (b.fim_init_cycle >= 0 ? val(mhcr_init) : std::string("null")) +
                  ", \"end\": " + val(mhcr_now) + ", \"de_window\": " +
                  (!init_ok || !de_seen ? std::string("null")
                            : de_seen == 2 ? std::string("\"on\"") : de_seen == 1 ? std::string("\"off\"") : std::string("\"mixed\"")) +
                  "}";
        mhcr.release();
    }
    for (Cache& c : caches) c.release();
    for (std::vector<Element>& el : stb)
        for (Element& e : el) vpi_release_handle(e.h);
    fcache.release();
    for (Element& e : ports) vpi_release_handle(e.h);
    for (size_t r = 1; r < gpr.size(); r++)
        if (gpr[r].h) vpi_release_handle(gpr[r].h);
    return record(run, end, b, fault, gprs, ck, read, equal, golden, observed);
}

// The golden's end a fault run is compared with: the checkpoint file's
// when the golden it holds ended before this run's --max-cycles, else (no
// checkpoints, or a golden that ran past them) the fault-free run with
// these options, run here once, on its own model, before any fault's.
static void golden_end(Run& run) {
    if (run.checkpoints && run.ck_end.cycle < run.max_cycles) {
        run.golden.have = true;
        run.golden.end = run.ck_end;
        run.golden.model = run.ck_end_model;
        run.golden.bench = run.ck_end_bench;
        return;
    }
    Run g = run;
    g.read_trace = g.gprs = g.trace_retire = g.sp_min = g.ram_trace = g.cache_trace = g.mhcr_trace = false;
    g.diff_names.clear();
    Fault none;
    Sim m;
    simulate(g, none, m, &run.golden);
}

// Batch mode: one fault per line of stdin, each run from reset on a new
// model, each answered by one line, flushed. A line the testbench cannot
// run is answered by an error record, and the next line is read.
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
            Fault fault = parse_fault(line, RAM_BASE, RAM_BYTES);
            Sim m;
            try {
                resolve_fault(fault);
                o = simulate(run, fault, m);
            } catch (...) {
                if (fault.el.h) vpi_release_handle(fault.el.h);
                throw;
            }
            if (fault.el.h) vpi_release_handle(fault.el.h);
        } catch (const BadFault& e) {
            o = "{\"protocol\": " + std::to_string(PROTOCOL) + ", \"error\": " + json_str(e.what()) +
                ", \"line\": " + json_str(line) + "}";
        }
        printf("%s\n", o.c_str());
        fflush(stdout);
        if (c == EOF) break;
    }
    return 0;
}

static void load(Run& run, const std::string& program) {
    run.ram.assign(RAM_BYTES, 0);
    run.entry = load_elf(read_program(program), run.ram);
}

int main(int argc, char** argv) {
    std::string program, names_file;
    Run run;
    Fault fault;
    std::string checkpoints;
    bool list = false, batch_mode = false;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        auto next = [&]() -> std::string {
            if (i + 1 >= argc) usage_error("missing value for " + a);
            return argv[++i];
        };
        if (a == "--program") program = next();
        else if (a == "--max-cycles") run.max_cycles = atoll(next().c_str());
        else if (a == "--init-addr") run.init_addr = strtoll(next().c_str(), nullptr, 0);
        else if (a == "--observe") {
            std::string v = next();
            size_t c = v.find(':');
            if (c == std::string::npos) usage_error("--observe is ADDR:SIZE");
            Observe o{strtoull(v.substr(0, c).c_str(), nullptr, 0), strtoull(v.substr(c + 1).c_str(), nullptr, 0)};
            if (o.size == 0 || o.addr < RAM_BASE || o.addr + o.size > RAM_BASE + RAM_BYTES)
                usage_error("--observe " + v + " is not inside the RAM");
            run.observe.push_back(o);
        } else if (a == "--fault") {
            try {
                fault = parse_fault(next(), RAM_BASE, RAM_BYTES);
            } catch (const BadFault& e) {
                usage_error(e.what());
            }
        } else if (a == "--batch") batch_mode = true;
        else if (a == "--read-trace") run.read_trace = true;
        else if (a == "--sp-min") run.sp_min = true;
        else if (a == "--ram-trace") run.ram_trace = true;
        else if (a == "--cache-trace") run.cache_trace = true;
        else if (a == "--mhcr-trace") run.mhcr_trace = true;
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
        else if (a == "--diff-names") run.diff_names = next();
        else if (a == "--list-targets") {
            list = true;
            names_file = next();
        } else usage_error("unknown argument " + a);
    }
    if (!run.checkpoints_out.empty() && (batch_mode || fault.on || !checkpoints.empty()))
        usage_error("--checkpoints-out is for a run without a fault (the golden)");
    if (!checkpoints.empty() && run.read_trace)
        usage_error("--checkpoints starts a run from a checkpoint: no --read-trace");
    if (run.early_stop && checkpoints.empty()) usage_error("--early-stop compares with --checkpoints");
    if ((run.sp_min || run.ram_trace) && (batch_mode || fault.on || !checkpoints.empty()))
        usage_error("--sp-min and --ram-trace measure a run without a fault from reset (the golden)");
    if (run.cache_trace && (batch_mode || fault.on || !checkpoints.empty()))
        usage_error("--cache-trace measures a run without a fault from reset (the golden)");
    if (run.mhcr_trace && (batch_mode || fault.on || !checkpoints.empty()))
        usage_error("--mhcr-trace measures a run without a fault from reset (the golden)");
    if (run.gprs && !checkpoints.empty())
        usage_error("--gprs reads the registers at the end: no --checkpoints (a cut run never gets there)");

    if (batch_mode) {
        if (list || fault.on) usage_error("--batch reads its faults from stdin: no --fault or --list-targets");
        if (program.empty()) usage_error("--program is required");
        load(run, program);
        if (!checkpoints.empty()) checkpoints_from(run, checkpoints);
        golden_end(run);
        return batch(run);
    }

    if (list) {
        Sim m;
        return list_targets(names_file);
    }
    if (program.empty()) usage_error("--program is required");
    {
        // The fault is checked on a model of its own, before the program is
        // read; the golden's end (a fault run) is run before the fault's model.
        Sim v;
        try {
            resolve_fault(fault);
        } catch (const BadFault& e) {
            usage_error(e.what());
        }
        if (fault.el.h) vpi_release_handle(fault.el.h);
        fault.el.h = nullptr;
    }
    load(run, program);
    if (!checkpoints.empty()) checkpoints_from(run, checkpoints);
    if (fault.on) golden_end(run);
    Sim m;
    resolve_fault(fault);
    std::string o;
    try {
        o = simulate(run, fault, m);
    } catch (const hfim_ckpt::BadCheckpoints& e) {
        usage_error(e.what());  // cannot write --checkpoints-out
    }
    printf("%s\n", o.c_str());
    return 0;
}
