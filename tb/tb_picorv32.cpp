// SPDX-FileCopyrightText: 2026 HI-REST and the HFIM contributors
// SPDX-License-Identifier: MIT
//
// hfim-rtl-picorv32: HFIM's Verilator testbench for PicoRV32, protocol 1.
//
// One run from reset of a bare-metal RV32 program, with at most one fault on a
// state element of the core, reached by VPI. The last line on stdout is one JSON
// object (PROTOCOL.md). The testbench applies the fault mask it is given and
// reports the value it read before and after the write; HFIM decides whether
// that is the fault it asked for.
//
// With --batch one process runs fault after fault: each line of stdin is a
// fault, run from reset on a new model (a new VerilatedContext and Vpicorv32,
// the RAM reloaded), answered by one JSON line, the record the one-fault mode
// prints for it.
//
//   hfim-rtl-picorv32 --program <elf|hex|-> [--max-cycles N] [--init-addr A]
//                     [--observe ADDR:SIZE]... [--fault TARGET:BIT:CYCLE:MODEL]
//                     [--read-trace]
//   hfim-rtl-picorv32 --batch --program <elf|hex|-> [--max-cycles N] [--init-addr A]
//                     [--observe ADDR:SIZE]... [--read-trace]
//   hfim-rtl-picorv32 --list-targets <names file>
//
// --program - reads the program from stdin: a line with its size in bytes,
// then the bytes (in batch mode, before the fault lines).
//
// MODEL is bitflip (XOR once after the rising edge of CYCLE), stuck0 or stuck1
// (the bit forced after every rising edge from CYCLE to the end of the run).
// Cycle 0 is the first rising edge with resetn high.

#include "Vpicorv32.h"
#include "verilated.h"
#include "verilated_vpi.h"

#include <elf.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

static const int PROTOCOL = 1;
static const uint32_t RAM_BYTES = 128 * 1024;
static const uint32_t SIFIVE_TEST = 0x00100000;  // hfim-sdk fim_exit()
static const uint32_t MMIO_RESULT = 0x10000000;  // standalone test program
static const uint32_t MMIO_DONE = 0x10000004;
static const uint32_t DONE_MAGIC = 0x00C0FFEE;
static const int RESET_CYCLES = 10;
static const char* SCOPE = "TOP.picorv32.";

static void usage_error(const std::string& msg) {
    fprintf(stderr, "error: %s\n", msg.c_str());
    exit(2);
}

// A fault the testbench cannot run: a usage error in the one-fault mode, an
// error line in batch mode.
struct BadFault : std::runtime_error {
    using std::runtime_error::runtime_error;
};

static std::string hex32(uint32_t v) {
    char b[16];
    snprintf(b, sizeof b, "0x%x", v);
    return b;
}

static std::string json_str(const std::string& s) {
    std::string o = "\"";
    for (char c : s) {
        if ((unsigned char)c < 0x20) {
            // Only an error line can hold one (a fault line as it was read).
            char b[8];
            snprintf(b, sizeof b, "\\u%04x", (unsigned char)c);
            o += b;
            continue;
        }
        if (c == '"' || c == '\\') o += '\\';
        o += c;
    }
    return o + "\"";
}

// -- state element access --------------------------------------------------

struct Element {
    std::string name;  // relative to the core, e.g. "cpuregs[10]"
    vpiHandle h = nullptr;
    int width = 0;
};

static vpiHandle lookup(const std::string& name) {
    std::string base = name, full;
    long idx = -1;
    size_t lb = name.rfind('[');
    if (lb != std::string::npos && name.back() == ']') {
        base = name.substr(0, lb);
        char* end = nullptr;
        idx = strtol(name.c_str() + lb + 1, &end, 10);
        if (end == name.c_str() + lb + 1 || *end != ']' || idx < 0) return nullptr;
    }
    full = base.rfind("TOP.", 0) == 0 ? base : SCOPE + base;
    vpiHandle h = vpi_handle_by_name((PLI_BYTE8*)full.c_str(), nullptr);
    if (!h) return nullptr;
    if (idx >= 0) {
        vpiHandle w = vpi_handle_by_index(h, (PLI_INT32)idx);
        vpi_release_handle(h);
        return w;
    }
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

static void apply(Fault& f, Vpicorv32* top) {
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
    }
}

// -- read trace ------------------------------------------------------------

// --read-trace: the targets this run never reads, among the elements whose
// every read the testbench sees. Until a fault's element is read the run is
// the fault-free one, so a fault on an element the golden never reads is
// masked. A register-file word is read through the two read ports
// (cpuregs[decoded_rs1], cpuregs[decoded_rs2], ENABLE_REGS_DUALPORT),
// combinationally, whatever the instruction: every index those flops hold
// at any cycle counts as read. count_cycle and count_instr are read only
// into reg_out in cpu_state_ld_rs1 under instr_rdcycle[h] and instr_rdinstr[h]:
// a counter counts as read at any cycle that state and one of its flags hold
// together. No other element is judged.

static const uint32_t CPU_STATE_LD_RS1 = 0x20;  // picorv32.v cpu_state_ld_rs1

struct ReadTrace {
    bool on = false;
    std::vector<Element> el;  // decoded_rs1, decoded_rs2, cpu_state, the four rd flags
    std::vector<bool> word_read;
    bool cycle_read = false, instr_read = false;
};

static void trace_start(ReadTrace& t) {
    for (const char* n : {"decoded_rs1", "decoded_rs2", "cpu_state", "instr_rdcycle", "instr_rdcycleh",
                          "instr_rdinstr", "instr_rdinstrh"}) {
        Element e;
        e.name = n;
        if (!resolve(e)) usage_error(std::string("--read-trace: no state element ") + n);
        t.el.push_back(e);
    }
    std::string full = std::string(SCOPE) + "cpuregs";
    vpiHandle mem = vpi_handle_by_name((PLI_BYTE8*)full.c_str(), nullptr);
    if (!mem) usage_error("--read-trace: no register file cpuregs");
    t.word_read.assign(vpi_get(vpiSize, mem), false);
}

static void trace_sample(ReadTrace& t) {
    uint32_t v[7];
    for (int i = 0; i < 7; i++) v[i] = read_words(t.el[i])[0];
    for (int i = 0; i < 2; i++)
        if (v[i] < t.word_read.size()) t.word_read[v[i]] = true;
    if (v[2] == CPU_STATE_LD_RS1) {
        t.cycle_read = t.cycle_read || v[3] || v[4];
        t.instr_read = t.instr_read || v[5] || v[6];
    }
}

static std::string trace_json(const ReadTrace& t) {
    std::string o = "{\"elements\": [\"cpuregs\", \"count_cycle\", \"count_instr\"], \"never_read\": [";
    bool first = true;
    auto add = [&](const std::string& n) {
        o += (first ? "" : ", ") + json_str(n);
        first = false;
    };
    for (size_t i = 0; i < t.word_read.size(); i++)
        if (!t.word_read[i]) add("cpuregs[" + std::to_string(i) + "]");
    if (!t.cycle_read) add("count_cycle");
    if (!t.instr_read) add("count_instr");
    return o + "]}";
}

// -- program ---------------------------------------------------------------

static void load_hex(const std::vector<char>& img, std::vector<uint32_t>& ram) {
    std::istringstream f(std::string(img.begin(), img.end()));
    std::string line;
    size_t i = 0;
    while (std::getline(f, line)) {
        if (line.empty()) continue;
        if (i >= ram.size()) usage_error("hex program larger than RAM");
        ram[i++] = (uint32_t)strtoul(line.c_str(), nullptr, 16);
    }
}

static void load_elf(const std::vector<char>& img, std::vector<uint32_t>& ram) {
    if (img.size() < sizeof(Elf32_Ehdr)) usage_error("ELF too short");
    Elf32_Ehdr eh;
    memcpy(&eh, img.data(), sizeof eh);
    if (eh.e_ident[EI_CLASS] != ELFCLASS32 || eh.e_machine != EM_RISCV)
        usage_error("program is not a 32-bit RISC-V ELF");
    if (eh.e_entry != 0) usage_error("ELF entry must be 0x0 (PicoRV32 PROGADDR_RESET), got " + hex32(eh.e_entry));
    uint8_t* bytes = reinterpret_cast<uint8_t*>(ram.data());
    for (int i = 0; i < eh.e_phnum; i++) {
        Elf32_Phdr ph;
        size_t off = eh.e_phoff + (size_t)i * eh.e_phentsize;
        if (off + sizeof ph > img.size()) usage_error("ELF program header out of file");
        memcpy(&ph, img.data() + off, sizeof ph);
        if (ph.p_type != PT_LOAD || ph.p_memsz == 0) continue;
        if ((uint64_t)ph.p_paddr + ph.p_memsz > RAM_BYTES)
            usage_error("ELF segment at " + hex32(ph.p_paddr) + " lies outside the RAM 0x0-" + hex32(RAM_BYTES - 1));
        if ((uint64_t)ph.p_offset + ph.p_filesz > img.size()) usage_error("ELF segment out of file");
        memcpy(bytes + ph.p_paddr, img.data() + ph.p_offset, ph.p_filesz);
    }
}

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

static void load_program(const std::vector<char>& img, std::vector<uint32_t>& ram) {
    if (img.size() >= 4 && memcmp(img.data(), ELFMAG, SELFMAG) == 0) load_elf(img, ram);
    else load_hex(img, ram);
}

// -- main ------------------------------------------------------------------

struct Observe {
    uint32_t addr, size;
};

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

// What every run of one process shares: the program and the fixed options.
struct Run {
    std::vector<uint32_t> ram;  // the RAM at reset, the program loaded
    long long max_cycles = 1000000;
    long long init_addr = -1;
    std::vector<Observe> observe;
    bool read_trace = false;  // --read-trace: report the targets the run never reads
};

// A new model at reset: no state is carried from one run to the next.
// PicoRV32 resets neither cpuregs nor many of its flops, so the batch mode
// builds the context and the model again for every fault rather than
// asserting resetn on the one it has.
struct Sim {
    std::unique_ptr<VerilatedContext> ctx;
    std::unique_ptr<Vpicorv32> top;
    Sim() : ctx(std::make_unique<VerilatedContext>()) {
        // The model is single-threaded: without this the context starts a
        // pool of one thread per host core, for every model.
        ctx->threads(1);
        top = std::make_unique<Vpicorv32>(ctx.get());
        top->clk = 0;
        top->resetn = 0;
        top->mem_ready = 0;
        top->mem_rdata = 0;
        top->pcpi_wr = 0;
        top->pcpi_rd = 0;
        top->pcpi_wait = 0;
        top->pcpi_ready = 0;
        top->irq = 0;
        top->eval();
    }
    ~Sim() {
        top.reset();
        ctx.reset();
    }
};

// Resolve the fault's target on the model just built.
static void resolve_fault(Fault& fault) {
    if (!fault.on) return;
    if (!resolve(fault.el)) throw BadFault("no state element " + fault.el.name);
    if (fault.bit < 0 || fault.bit >= fault.el.width)
        throw BadFault("bit " + std::to_string(fault.bit) + " outside " + fault.el.name + " (width " +
                       std::to_string(fault.el.width) + ")");
}

// One run from reset on `m`, with the fault resolved on it; its JSON record.
static std::string simulate(const Run& run, Fault& fault, Sim& m) {
    Vpicorv32* top = m.top.get();
    const long long max_cycles = run.max_cycles, init_addr = run.init_addr;
    std::vector<uint32_t> ram = run.ram;
    ReadTrace trace;
    trace.on = run.read_trace;
    if (trace.on) {
        trace_start(trace);
        trace_sample(trace);
    }

    std::string status = "timeout", crash_reason;
    long long exit_code = -1, fim_init_cycle = -1;
    bool have_result = false;
    uint32_t mmio_result = 0;
    long long cycle = -RESET_CYCLES;
    while (cycle < max_cycles) {
        top->resetn = cycle >= 0;
        top->clk = 0;
        top->eval();

        // Sample the bus before the edge, answer one cycle later (picorv32 testbench_ez).
        bool next_ready = false, done = false;
        uint32_t next_rdata = 0;
        if (top->resetn && top->mem_valid && !top->mem_ready) {
            uint32_t addr = top->mem_addr, wstrb = top->mem_wstrb, wdata = top->mem_wdata;
            next_ready = true;
            if (top->mem_instr && (long long)addr == init_addr && fim_init_cycle < 0) fim_init_cycle = cycle;
            if (addr < RAM_BYTES) {
                uint32_t& w = ram[addr >> 2];
                if (wstrb) {
                    for (int b = 0; b < 4; b++)
                        if (wstrb & (1 << b)) w = (w & ~(0xffu << (8 * b))) | (wdata & (0xffu << (8 * b)));
                } else {
                    next_rdata = w;
                }
            } else if (addr == SIFIVE_TEST && wstrb) {
                done = true;
                if ((wdata & 0xffff) == 0x5555) {
                    status = "completed";
                    exit_code = 0;
                } else if ((wdata & 0xffff) == 0x3333) {
                    status = "completed";
                    exit_code = wdata >> 16;
                } else {
                    status = "crash";
                    crash_reason = "sifive_test write " + hex32(wdata);
                }
            } else if (addr == MMIO_RESULT && wstrb) {
                mmio_result = wdata;
                have_result = true;
            } else if (addr == MMIO_DONE && wstrb && wdata == DONE_MAGIC) {
                done = true;
                if (have_result) {
                    status = "completed";
                    exit_code = 0;
                } else {
                    status = "crash";
                    crash_reason = "end marker without result";
                }
            } else if (!(addr == MMIO_DONE && wstrb)) {
                done = true;
                status = "crash";
                crash_reason = std::string("bus error ") + (wstrb ? "store" : top->mem_instr ? "fetch" : "load") +
                               " at " + hex32(addr);
            }
        }
        if (done) break;

        top->clk = 1;
        top->eval();
        top->mem_ready = next_ready;
        top->mem_rdata = next_rdata;
        top->eval();

        if (fault.on && cycle >= fault.cycle && (fault.model != BITFLIP || cycle == fault.cycle))
            apply(fault, top);
        if (trace.on) trace_sample(trace);

        if (top->resetn && top->trap) {
            status = "crash";
            crash_reason = "trap";
            break;
        }
        cycle++;
    }

    // One JSON object on one line.
    std::string o = "{\"protocol\": " + std::to_string(PROTOCOL) + ", \"status\": " + json_str(status);
    o += ", \"crash_reason\": " + (crash_reason.empty() ? std::string("null") : json_str(crash_reason));
    o += ", \"exit_code\": " + (exit_code < 0 ? std::string("null") : std::to_string(exit_code));
    o += ", \"cycles\": " + std::to_string(cycle);
    o += ", \"max_cycles\": " + std::to_string(max_cycles);
    o += ", \"fim_init_cycle\": " + (fim_init_cycle < 0 ? std::string("null") : std::to_string(fim_init_cycle));
    o += ", \"mmio_result\": " + (have_result ? json_str(hex32(mmio_result)) : std::string("null"));
    o += ", \"observed\": {";
    const uint8_t* bytes = reinterpret_cast<const uint8_t*>(ram.data());
    for (size_t i = 0; i < run.observe.size(); i++) {
        std::string h;
        for (uint32_t k = 0; k < run.observe[i].size; k++) {
            char b[4];
            snprintf(b, sizeof b, "%02x", bytes[run.observe[i].addr + k]);
            h += b;
        }
        o += (i ? ", " : "") + json_str(hex32(run.observe[i].addr)) + ": " + json_str(h);
    }
    o += "}, \"fault\": ";
    if (!fault.on) {
        o += "null";
    } else {
        o += "{\"target\": " + json_str(fault.el.name) + ", \"bit\": " + std::to_string(fault.bit) +
             ", \"cycle\": " + std::to_string(fault.cycle) + ", \"model\": " + json_str(fault.model_name) +
             ", \"width\": " + std::to_string(fault.el.width) + ", \"applied\": " + (fault.applied ? "true" : "false");
        if (fault.applied)
            o += ", \"before\": " + json_str(words_hex(fault.before)) + ", \"after\": " + json_str(words_hex(fault.after)) +
                 ", \"reapplied\": " + std::to_string(fault.reapplied);
        o += "}";
    }
    if (trace.on) {
        o += ", \"read_trace\": " + trace_json(trace);
        for (Element& e : trace.el) vpi_release_handle(e.h);
    }
    o += "}";
    return o;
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

int main(int argc, char** argv) {
    std::string program, names_file;
    Run run;
    Fault fault;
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
            Observe o{(uint32_t)strtoul(v.substr(0, c).c_str(), nullptr, 0),
                      (uint32_t)strtoul(v.substr(c + 1).c_str(), nullptr, 0)};
            if (o.size == 0 || (uint64_t)o.addr + o.size > RAM_BYTES)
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
        else if (a == "--list-targets") {
            list = true;
            names_file = next();
        } else usage_error("unknown argument " + a);
    }

    if (batch_mode) {
        if (list || fault.on) usage_error("--batch reads its faults from stdin: no --fault or --list-targets");
        if (program.empty()) usage_error("--program is required");
        run.ram.assign(RAM_BYTES / 4, 0);
        load_program(read_program(program), run.ram);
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

    run.ram.assign(RAM_BYTES / 4, 0);
    load_program(read_program(program), run.ram);
    printf("%s\n", simulate(run, fault, m).c_str());
    return 0;
}
