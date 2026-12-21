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
//   hfim-rtl-c906 --batch --program <elf|-> [--max-cycles N] [--init-addr A]
//                 [--observe ADDR:SIZE]... [--read-trace]
//                 [--checkpoints <file|-> [--early-stop M]]
//   hfim-rtl-c906 --list-targets <names file>
//
// Cycle 0 is the first rising edge with rst_b high (after 16 reset cycles).

#include "Vc906_top.h"
#include "verilated.h"
#include "verilated_vpi.h"

#include "checkpoint.h"

#include <elf.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <iterator>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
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
    Element el;
    int bit = 0;
    long long cycle = 0;
    Model model = BITFLIP;
    const char* model_name = "bitflip";
    bool applied = false;
    std::vector<uint32_t> before, after;
    long long reapplied = 0;  // stuck-at: later edges where the bit had to be forced again
    long long instret = -1;   // instructions retired when it was first written
};

static Fault parse_fault(const std::string& spec) {
    // TARGET:BIT:CYCLE:MODEL, the target may itself hold no ':'.
    Fault f;
    std::vector<std::string> parts;
    std::stringstream ss(spec);
    std::string p;
    while (std::getline(ss, p, ':')) parts.push_back(p);
    if (parts.size() != 4) throw BadFault("--fault is TARGET:BIT:CYCLE:MODEL, got " + spec);
    f.on = true;
    f.el.name = parts[0];
    f.bit = atoi(parts[1].c_str());
    f.cycle = atoll(parts[2].c_str());
    if (parts[3] == "bitflip") f.model = BITFLIP;
    else if (parts[3] == "stuck0") f.model = STUCK0;
    else if (parts[3] == "stuck1") f.model = STUCK1;
    else throw BadFault("fault model must be bitflip, stuck0 or stuck1, got " + parts[3]);
    f.model_name = parts[3] == "bitflip" ? "bitflip" : parts[3] == "stuck0" ? "stuck0" : "stuck1";
    if (f.cycle < 0) throw BadFault("fault cycle must be >= 0");
    return f;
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

// --read-trace: the protocol's read trace. This testbench sees no element's
// every read (the register file has three read ports, operand forwarding and
// the FPU's; the CSRs are read by csr instructions), so it judges none: an
// empty `elements`, and nothing is never read. HFIM prunes nothing as never
// read on this design.
static std::string trace_json() { return "{\"elements\": [], \"never_read\": []}"; }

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
            vpiHandle it = vpi_iterate(vpiMemoryWord, h);
            while (vpiHandle w = it ? vpi_scan(it) : nullptr) {
                std::string full_word = vpi_get_str(vpiFullName, w);
                size_t lb = full_word.rfind('[');
                if (lb == std::string::npos) usage_error("memory word without index: " + full_word);
                std::string idx = full_word.substr(lb);
                printf("%s\n {\"name\": \"%s%s\", \"width\": %d, \"kind\": \"memory_word\"}",
                       first ? "" : ",", name.c_str(), idx.c_str(), vpi_get(vpiSize, w));
                first = false;
            }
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

static std::vector<uint8_t> end_bytes(const End& e, const std::vector<uint8_t>& bench) {
    hfim_ckpt::Writer w;
    w.str(e.status);
    w.str(e.crash_reason);
    w.put((int64_t)e.exit_code);
    w.put((int64_t)e.cycle);
    w.blob(bench);
    return w.b;
}

struct Observe {
    uint64_t addr, size;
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
    std::string checkpoints_out;
    size_t checkpoint_count = 64;
    bool checkpoints = false;
    hfim_ckpt::File ck;
    long long early_stop = 0;
    End ck_end;  // how the golden ended, and its testbench state then
    std::vector<uint8_t> ck_end_bench;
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
    if (!fault.on) return;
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
                          const std::string& gprs, const std::string& checkpoint) {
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
    o += ", \"observed\": {";
    for (size_t i = 0; i < run.observe.size(); i++) {
        std::string h;
        for (uint64_t k = 0; k < run.observe[i].size; k++) {
            char hb[4];
            snprintf(hb, sizeof hb, "%02x", b.ram[run.observe[i].addr - RAM_BASE + k]);
            h += hb;
        }
        o += (i ? ", " : "") + json_str(hex64(run.observe[i].addr)) + ": " + json_str(h);
    }
    o += "}";
    if (!gprs.empty()) o += ", \"gprs\": " + gprs;
    o += ", \"fault\": ";
    if (!fault.on) {
        o += "null";
    } else {
        o += "{\"target\": " + json_str(fault.el.name) + ", \"bit\": " + std::to_string(fault.bit) +
             ", \"cycle\": " + std::to_string(fault.cycle) + ", \"model\": " + json_str(fault.model_name) +
             ", \"width\": " + std::to_string(fault.el.width) + ", \"applied\": " + (fault.applied ? "true" : "false");
        if (fault.applied)
            o += ", \"before\": " + json_str(words_hex(fault.before)) + ", \"after\": " + json_str(words_hex(fault.after)) +
                 ", \"reapplied\": " + std::to_string(fault.reapplied) + ", \"instret\": " + std::to_string(fault.instret);
        o += "}";
    }
    if (run.read_trace) o += ", \"read_trace\": " + trace_json();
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

// One run on `m`, with the fault resolved on it; its JSON record. From
// reset, or with --checkpoints from the golden's last checkpoint at or
// before the fault's cycle (until then the run is the golden).
static std::string simulate(const Run& run, Fault& fault, Sim& m) {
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

    uint32_t zero[4] = {0, 0, 0, 0};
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
                }
            }
        }

        top->rst_b = cycle >= 0;
        top->clk = 0;
        top->eval();

        // The handshakes this rising edge completes: the core's outputs as
        // they stand before the edge, against what the slave drives.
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

        if (fault.on && cycle >= fault.cycle && (fault.model != BITFLIP || cycle == fault.cycle))
            apply(fault, top, b.instret);

        if (retire) {
            b.instret++;
            if ((long long)rpc == init_addr && b.fim_init_cycle < 0) {
                b.fim_init_cycle = cycle;
                b.fim_init_instret = b.instret;
            }
            if (run.trace_retire) fprintf(stderr, "retire %lld %lld %llx\n", cycle, b.instret, (unsigned long long)rpc);
        }

        // The slave's state after the edge.
        bool done = false;
        if (r) {
            Burst& cur = b.rq.front();
            if (cur.beat++ == cur.len) b.rq.pop_front();
            b.reads++;
        }
        if (ar) b.rq.push_back(nar);
        if (w) {
            Burst& cur = b.wq.front();
            done = write_line(b, cur, wdata, wstrb, end);
            b.writes++;
            if (cur.beat++ == cur.len || wlast) {
                b.bq.push_back(cur);
                b.wq.pop_front();
            }
        }
        if (aw) b.wq.push_back(naw);
        if (bh) b.bq.pop_front();
        if (done) break;

        // What the slave drives until the next edge.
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
            for (int i = 0; i < 4; i++) top->rdata[i] = zero[i];
            top->rid = 0;
            top->rlast = 0;
            top->rresp = 0;
        }
        top->bvalid = !b.bq.empty();
        top->bid = b.bq.empty() ? 0 : b.bq.front().id;
        top->bresp = (!b.bq.empty() && b.bq.front().err) ? 3 : 0;
        // No eval here: the next falling edge's eval settles these inputs.
        cycle++;
    }
    end.cycle = cycle;
    if (cut >= 0) {
        // From here on the run is the golden: it ends as the golden did.
        end = run.ck_end;
        b = bench_from(run.ck_end_bench, run.ram);
    }

    if (recording) {
        rec.file.build = hfim_ckpt::build_id();
        rec.file.key = run_key(run.ram, run.entry, run.init_addr, run.observe);
        rec.file.end = end_bytes(end, bench_bytes(b, run.ram));
        hfim_ckpt::write_output(run.checkpoints_out, rec.file.bytes());
    }
    std::string ck;
    if (run.checkpoints && fault.on) {
        auto num = [](long long v) { return v < 0 ? std::string("null") : std::to_string(v); };
        ck = "{\"restored\": " + num(restored) + ", \"compared\": " + std::to_string(compared) +
             ", \"cut\": " + num(cut) + "}";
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
    return record(run, end, b, fault, gprs, ck);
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
            Fault fault = parse_fault(line);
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
                fault = parse_fault(next());
            } catch (const BadFault& e) {
                usage_error(e.what());
            }
        } else if (a == "--batch") batch_mode = true;
        else if (a == "--read-trace") run.read_trace = true;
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

    if (batch_mode) {
        if (list || fault.on) usage_error("--batch reads its faults from stdin: no --fault or --list-targets");
        if (program.empty()) usage_error("--program is required");
        load(run, program);
        if (!checkpoints.empty()) checkpoints_from(run, checkpoints);
        return batch(run);
    }

    Sim m;
    if (list) return list_targets(names_file);
    if (program.empty()) usage_error("--program is required");
    try {
        resolve_fault(fault);
    } catch (const BadFault& e) {
        usage_error(e.what());
    }
    load(run, program);
    if (!checkpoints.empty()) checkpoints_from(run, checkpoints);
    std::string o;
    try {
        o = simulate(run, fault, m);
    } catch (const hfim_ckpt::BadCheckpoints& e) {
        usage_error(e.what());  // cannot write --checkpoints-out
    }
    printf("%s\n", o.c_str());
    return 0;
}
