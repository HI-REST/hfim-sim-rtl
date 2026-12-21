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
// Checkpoints (0.4.0): a golden run with --checkpoints-out records the whole
// state (the model's, through Verilator's --savable, and the testbench's: the
// RAM, fim_init, the MMIO result) every K cycles. A fault run given them with
// --checkpoints starts from the last one at or before its cycle instead of
// from reset, and with --early-stop M a bit flip compares its state with the
// golden's at the next M checkpoints: at the first equal one the rest of the
// run is the golden's, so it stops there and reports the golden's end.
//
//   hfim-rtl-picorv32 --program <elf|hex|-> [--max-cycles N] [--init-addr A]
//                     [--observe ADDR:SIZE]... [--fault TARGET:BIT:CYCLE:MODEL]
//                     [--read-trace] [--checkpoints-out <file|-> [--checkpoint-count N]]
//                     [--checkpoints <file|-> [--early-stop M]]
//   hfim-rtl-picorv32 --batch --program <elf|hex|-> [--max-cycles N] [--init-addr A]
//                     [--observe ADDR:SIZE]... [--read-trace]
//                     [--checkpoints <file|-> [--early-stop M]]
//   hfim-rtl-picorv32 --list-targets <names file>
//
// --program - reads the program from stdin: a line with its size in bytes,
// then the bytes (in batch mode, before the fault lines); --checkpoints -
// reads the checkpoint file the same way, after the program.
//
// MODEL is bitflip (XOR once after the rising edge of CYCLE), stuck0 or stuck1
// (the bit forced after every rising edge from CYCLE to the end of the run).
// Cycle 0 is the first rising edge with resetn high.
//
// A memory fault (0.6.0), --fault memory:ADDR:SIZE:BITS:CYCLE:MODEL, changes
// bits of the testbench's RAM: SIZE bytes at ADDR, read, changed and written
// back after the rising edge of CYCLE; a stuck-at is forced again after
// every later store into those bytes. --sp-min and --ram-trace add the
// golden's lowest sp and the RAM words it read to a fault-free record.

#include "Vpicorv32.h"
#include "verilated.h"
#include "verilated_vpi.h"

#include "checkpoint.h"

#include <elf.h>

#include <cerrno>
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

static std::string hex32(uint32_t v) {
    char b[16];
    snprintf(b, sizeof b, "0x%x", v);
    return b;
}

static std::string hex64s(uint64_t v) {
    char b[24];
    snprintf(b, sizeof b, "0x%llx", (unsigned long long)v);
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
        throw BadFault("memory fault address " + hex64s(f.addr) + " is not aligned to its size " + parts[2]);
    if (f.addr < ram_base || f.addr + size > ram_base + ram_bytes || f.addr + size < f.addr)
        throw BadFault("memory fault " + hex64s(f.addr) + ":" + parts[2] + " is outside the RAM " + hex64s(ram_base) +
                       "-" + hex64s(ram_base + ram_bytes - 1));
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
                // A word of the register file, a flop bank (0.5.0 said "memory_word").
                printf("%s\n {\"name\": \"%s%s\", \"width\": %d, \"kind\": \"flop\"}",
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

// -- the testbench's own state and checkpoints -----------------------------

// Everything outside the model the rest of a run reads: the RAM and what the
// testbench has seen of fim_init and the MMIO result. With the model's
// state it is the whole state of a run at a cycle (the exit device and the
// end marker end the run, so a run that goes on has written neither).
struct Bench {
    std::vector<uint32_t> ram;
    long long fim_init_cycle = -1;
    bool have_result = false;
    uint32_t mmio_result = 0;
};

// How a run ended.
struct End {
    std::string status = "timeout", crash_reason;
    long long exit_code = -1, cycle = 0;
};

// A Bench as a checkpoint holds it: the RAM as the words that differ from
// the RAM at reset (`base`).
static std::vector<uint8_t> bench_bytes(const Bench& b, const std::vector<uint32_t>& base) {
    hfim_ckpt::Writer w;
    w.put((int64_t)b.fim_init_cycle);
    w.put((uint8_t)b.have_result);
    w.put(b.mmio_result);
    std::vector<uint32_t> diff;
    for (size_t i = 0; i < b.ram.size(); i++)
        if (b.ram[i] != base[i]) {
            diff.push_back((uint32_t)i);
            diff.push_back(b.ram[i]);
        }
    w.put((uint32_t)(diff.size() / 2));
    for (uint32_t v : diff) w.put(v);
    return w.b;
}

static Bench bench_from(const std::vector<uint8_t>& bytes, const std::vector<uint32_t>& base) {
    hfim_ckpt::Reader r(bytes);
    Bench b;
    b.fim_init_cycle = r.get<int64_t>();
    b.have_result = r.get<uint8_t>() != 0;
    b.mmio_result = r.get<uint32_t>();
    b.ram = base;
    uint32_t n = r.get<uint32_t>();
    for (uint32_t k = 0; k < n; k++) {
        uint32_t i = r.get<uint32_t>(), v = r.get<uint32_t>();
        if (i >= b.ram.size()) throw hfim_ckpt::BadCheckpoints("checkpoint RAM word out of range");
        b.ram[i] = v;
    }
    return b;
}

// The hash of a run's whole state: the model's serialized state, the
// testbench's fields and the whole RAM.
static uint64_t state_hash(const std::vector<uint8_t>& model, const Bench& b) {
    uint64_t h = hash_bytes(model.data(), model.size());
    int64_t f[3] = {b.fim_init_cycle, b.have_result, b.mmio_result};
    h = hash_bytes(f, sizeof f, h);
    return hash_bytes(b.ram.data(), b.ram.size() * 4, h);
}

// How a run ended, the testbench's state and (0.5.0) the model's then.
static std::vector<uint8_t> end_bytes(const End& e, const Bench& b, const std::vector<uint32_t>& base,
                                      const std::vector<uint8_t>& model) {
    hfim_ckpt::Writer w;
    w.str(e.status);
    w.str(e.crash_reason);
    w.put((int64_t)e.exit_code);
    w.put((int64_t)e.cycle);
    w.blob(bench_bytes(b, base));
    w.blob(model);
    return w.b;
}

// The fault-free run's end, for a fault run's state_equal_at_end: how it
// ended, the model's state and the testbench's then.
struct GoldenEnd {
    bool have = false;
    End end;
    std::vector<uint8_t> model;
    Bench bench;
};

// What the run depends on besides the build: the RAM at reset (the program)
// and the options that change a record. --max-cycles is not one: a
// checkpoint is used only before the cycle a run stops at.
static uint64_t run_key(const std::vector<uint32_t>& ram, long long init_addr,
                        const std::vector<Observe>& observe) {
    uint64_t h = hash_bytes(ram.data(), ram.size() * 4);
    h = hash_bytes(&init_addr, sizeof init_addr, h);
    for (const Observe& o : observe) {
        h = hash_bytes(&o.addr, sizeof o.addr, h);
        h = hash_bytes(&o.size, sizeof o.size, h);
    }
    return h;
}

// What every run of one process shares: the program and the fixed options.
struct Run {
    std::vector<uint32_t> ram;  // the RAM at reset, the program loaded
    long long max_cycles = 1000000;
    long long init_addr = -1;
    std::vector<Observe> observe;
    bool read_trace = false;  // --read-trace: report the targets the run never reads
    // 0.6.0, a run without a fault: --sp-min, the lowest x2 from fim_init
    // to the end; --ram-trace, the first and last read of each RAM word.
    bool sp_min = false, ram_trace = false;
    // --checkpoints-out: the run (a golden, no fault) records its checkpoints there.
    std::string checkpoints_out;
    size_t checkpoint_count = 64;
    // --checkpoints: a fault run starts from the golden's last checkpoint at
    // or before its cycle; with --early-stop M a bit flip compares its state
    // with the golden's at the next M checkpoints, and ends as the golden
    // did at the first that is equal.
    bool checkpoints = false;
    hfim_ckpt::File ck;
    long long early_stop = 0;
    End ck_end;  // how the golden ended, and its state then
    Bench ck_end_bench;
    std::vector<uint8_t> ck_end_model;  // 0.5.0
    // What a fault run's end is compared with (state_equal_at_end).
    GoldenEnd golden;
};

// Read the checkpoint file and check it is this build's and this run's.
static void load_checkpoints(Run& run, const std::string& path) {
    run.ck = hfim_ckpt::File::parse(hfim_ckpt::read_input(path));
    if (run.ck.build != hfim_ckpt::build_id())
        throw hfim_ckpt::BadCheckpoints("the checkpoints were taken by another build of the testbench");
    if (run.ck.key != run_key(run.ram, run.init_addr, run.observe))
        throw hfim_ckpt::BadCheckpoints(
            "the checkpoints are of another program or other --init-addr/--observe options");
    hfim_ckpt::Reader r(run.ck.end);
    run.ck_end.status = r.str();
    run.ck_end.crash_reason = r.str();
    run.ck_end.exit_code = r.get<int64_t>();
    run.ck_end.cycle = r.get<int64_t>();
    run.ck_end_bench = bench_from(r.blob(), run.ram);
    run.ck_end_model = r.blob();
    if (r.pos != run.ck.end.size()) throw hfim_ckpt::BadCheckpoints("bytes after the golden's end");
    for (const hfim_ckpt::Checkpoint& c : run.ck.cps) bench_from(c.bench, run.ram);  // every one readable
    run.checkpoints = true;
}

static void checkpoints_from(Run& run, const std::string& path) {
    try {
        load_checkpoints(run, path);
    } catch (const hfim_ckpt::BadCheckpoints& e) {
        usage_error(e.what());
    }
}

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
    if (!fault.on || fault.mem) return;
    if (!resolve(fault.el)) throw BadFault("no state element " + fault.el.name);
    if (fault.bit < 0 || fault.bit >= fault.el.width)
        throw BadFault("bit " + std::to_string(fault.bit) + " outside " + fault.el.name + " (width " +
                       std::to_string(fault.el.width) + ")");
}

// Whether the run's state at a checkpoint's cycle is the golden's there.
// The model's state (a few hundred bytes) is compared first, byte for byte,
// and the RAM only when it is equal; an equal state must then also have
// the golden's hash, so the checkpoint is the one it claims to be. Nothing
// is taken as equal on a hash alone.
static bool same_state(const hfim_ckpt::Checkpoint& g, Vpicorv32& top, const Bench& b, const Run& run,
                       hfim_ckpt::MemSave& saver, std::vector<uint8_t>& model) {
    saver.save(top, model);
    if (model != g.model) return false;
    Bench gb = bench_from(g.bench, run.ram);
    return gb.fim_init_cycle == b.fim_init_cycle && gb.have_result == b.have_result &&
           gb.mmio_result == b.mmio_result && gb.ram == b.ram && state_hash(model, b) == g.hash;
}

// The JSON record of a run that ended as `end`, its RAM and fields `b`.
static std::string record(const Run& run, const End& end, const Bench& b, const Fault& fault,
                          const ReadTrace& trace, const std::string& checkpoint, int equal,
                          const std::string& golden) {
    std::string o = "{\"protocol\": " + std::to_string(PROTOCOL) + ", \"status\": " + json_str(end.status);
    o += ", \"crash_reason\": " + (end.crash_reason.empty() ? std::string("null") : json_str(end.crash_reason));
    o += ", \"exit_code\": " + (end.exit_code < 0 ? std::string("null") : std::to_string(end.exit_code));
    o += ", \"cycles\": " + std::to_string(end.cycle);
    o += ", \"max_cycles\": " + std::to_string(run.max_cycles);
    o += ", \"fim_init_cycle\": " +
         (b.fim_init_cycle < 0 ? std::string("null") : std::to_string(b.fim_init_cycle));
    o += ", \"mmio_result\": " + (b.have_result ? json_str(hex32(b.mmio_result)) : std::string("null"));
    o += ", \"observed\": {";
    const uint8_t* bytes = reinterpret_cast<const uint8_t*>(b.ram.data());
    for (size_t i = 0; i < run.observe.size(); i++) {
        std::string h;
        for (uint32_t k = 0; k < run.observe[i].size; k++) {
            char hb[4];
            snprintf(hb, sizeof hb, "%02x", bytes[run.observe[i].addr + k]);
            h += hb;
        }
        o += (i ? ", " : "") + json_str(hex32(run.observe[i].addr)) + ": " + json_str(h);
    }
    o += "}, \"fault\": ";
    if (!fault.on) {
        o += "null";
    } else {
        if (fault.mem) {
            // 0.6.0: a fault in the RAM (PROTOCOL.md, Memory faults).
            std::string bits;
            for (int v : fault.bits) bits += (bits.empty() ? "" : ", ") + std::to_string(v);
            o += "{\"target\": \"memory\", \"address\": " + json_str(hex64s(fault.addr)) +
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
                 ", \"reapplied\": " + std::to_string(fault.reapplied);
        // 0.5.0, last: whether the run's whole state at its end is the
        // golden's at the golden's end (PROTOCOL.md, State at the end).
        o += std::string(", \"state_equal_at_end\": ") + (equal ? "true" : "false") + "}";
    }
    if (trace.on) o += ", \"read_trace\": " + trace_json(trace);
    o += golden;
    if (!checkpoint.empty()) o += ", \"checkpoint\": " + checkpoint;
    o += "}";
    return o;
}

// One run on `m`, with the fault resolved on it; its JSON record. From
// reset, or with --checkpoints from the golden's last checkpoint at or
// before the fault's cycle (until then the run is the golden). With `out`
// (a run without a fault) also its end, as a fault run compares it.
static std::string simulate(const Run& run, Fault& fault, Sim& m, GoldenEnd* out = nullptr) {
    Vpicorv32* top = m.top.get();
    const long long max_cycles = run.max_cycles, init_addr = run.init_addr;
    Bench b;
    b.ram = run.ram;
    End end;
    ReadTrace trace;
    trace.on = run.read_trace;
    if (trace.on) {
        trace_start(trace);
        trace_sample(trace);
    }
    const bool recording = !run.checkpoints_out.empty();
    hfim_ckpt::Recorder rec;
    rec.most = run.checkpoint_count;
    // --sp-min: x2 through the register file; --ram-trace: the first and
    // last cycle each RAM word was read (-1: never).
    Element sp;
    long long sp_low = -1;
    if (run.sp_min) {
        sp.name = "cpuregs[2]";
        if (!resolve(sp)) usage_error("--sp-min: no state element cpuregs[2]");
    }
    std::vector<long long> first_read, last_read;
    if (run.ram_trace) first_read.assign(RAM_BYTES / 4, -1), last_read.assign(RAM_BYTES / 4, -1);

    long long cycle = -RESET_CYCLES;
    // --checkpoints: where the run started, the checkpoints compared, and
    // the one equal to the golden's (the run ended there as the golden did).
    long long restored = -1, compared = 0, cut = -1, compare_left = 0;
    std::vector<uint8_t> model;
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

    while (cycle < max_cycles) {
        if (recording && rec.due(cycle)) {
            hfim_ckpt::Checkpoint c;
            c.cycle = cycle;
            saver.save(*top, c.model);
            c.hash = state_hash(c.model, b);
            c.bench = bench_bytes(b, run.ram);
            rec.add(std::move(c));
        } else if (compare_left > 0 && fault.applied && cycle > fault.cycle &&
                   (uint64_t)cycle % run.ck.every == 0) {
            const hfim_ckpt::Checkpoint* g = run.ck.at(cycle);
            if (!g) {
                compare_left = 0;  // the golden had ended by now: this run has not
            } else {
                compare_left--;
                compared++;
                if (same_state(*g, *top, b, run, saver, model)) {
                    cut = cycle;
                    break;
                }
            }
        }

        top->resetn = cycle >= 0;
        top->clk = 0;
        top->eval();

        // Sample the bus before the edge, answer one cycle later (picorv32 testbench_ez).
        bool next_ready = false, done = false;
        uint32_t next_rdata = 0;
        if (top->resetn && top->mem_valid && !top->mem_ready) {
            uint32_t addr = top->mem_addr, wstrb = top->mem_wstrb, wdata = top->mem_wdata;
            next_ready = true;
            if (top->mem_instr && (long long)addr == init_addr && b.fim_init_cycle < 0) b.fim_init_cycle = cycle;
            if (addr < RAM_BYTES) {
                uint32_t& w = b.ram[addr >> 2];
                if (wstrb) {
                    for (int k = 0; k < 4; k++)
                        if (wstrb & (1 << k)) w = (w & ~(0xffu << (8 * k))) | (wdata & (0xffu << (8 * k)));
                    // A stuck-at memory fault is forced again after a store
                    // into any byte of its access, before anything reads it.
                    if (fault.mem && fault.applied && fault.model != BITFLIP) {
                        bool hit = false;
                        for (int k = 0; k < 4; k++) {
                            uint64_t a = (addr & ~3u) + k;
                            hit = hit || ((wstrb & (1 << k)) && a >= fault.addr && a < fault.addr + fault.size);
                        }
                        if (hit) apply_memory(fault, reinterpret_cast<uint8_t*>(b.ram.data()) + fault.addr, false);
                    }
                } else {
                    next_rdata = w;
                    if (run.ram_trace) {
                        if (first_read[addr >> 2] < 0) first_read[addr >> 2] = cycle;
                        last_read[addr >> 2] = cycle;
                    }
                }
            } else if (addr == SIFIVE_TEST && wstrb) {
                done = true;
                if ((wdata & 0xffff) == 0x5555) {
                    end.status = "completed";
                    end.exit_code = 0;
                } else if ((wdata & 0xffff) == 0x3333) {
                    end.status = "completed";
                    end.exit_code = wdata >> 16;
                } else {
                    end.status = "crash";
                    end.crash_reason = "sifive_test write " + hex32(wdata);
                }
            } else if (addr == MMIO_RESULT && wstrb) {
                b.mmio_result = wdata;
                b.have_result = true;
            } else if (addr == MMIO_DONE && wstrb && wdata == DONE_MAGIC) {
                done = true;
                if (b.have_result) {
                    end.status = "completed";
                    end.exit_code = 0;
                } else {
                    end.status = "crash";
                    end.crash_reason = "end marker without result";
                }
            } else if (!(addr == MMIO_DONE && wstrb)) {
                done = true;
                end.status = "crash";
                end.crash_reason = std::string("bus error ") + (wstrb ? "store" : top->mem_instr ? "fetch" : "load") +
                                   " at " + hex32(addr);
            }
        }
        if (done) break;

        top->clk = 1;
        top->eval();
        top->mem_ready = next_ready;
        top->mem_rdata = next_rdata;
        top->eval();

        if (fault.mem) {
            // After the edge and the RAM writes of this cycle, before any
            // later read; a stuck-at is held by the stores above.
            if (cycle == fault.cycle) apply_memory(fault, reinterpret_cast<uint8_t*>(b.ram.data()) + fault.addr, true);
        } else if (fault.on && cycle >= fault.cycle && (fault.model != BITFLIP || cycle == fault.cycle)) {
            apply(fault, top);
        }
        if (trace.on) trace_sample(trace);
        if (run.sp_min && cycle >= 0 && (init_addr < 0 || b.fim_init_cycle >= 0)) {
            long long v = read_words(sp)[0];
            if (sp_low < 0 || v < sp_low) sp_low = v;
        }

        if (top->resetn && top->trap) {
            end.status = "crash";
            end.crash_reason = "trap";
            break;
        }
        cycle++;
    }
    end.cycle = cycle;
    // state_equal_at_end (a fault run): its state at its end is the
    // golden's at the golden's end, model and testbench.
    int equal = -1;
    if (cut >= 0) {
        // From here on the run is the golden: it ends as the golden did,
        // in the golden's state.
        end = run.ck_end;
        b = run.ck_end_bench;
        equal = 1;
    } else if (fault.on || out || recording) {
        saver.save(*top, model);
        if (fault.on) {
            const GoldenEnd& g = run.golden;
            if (!g.have) throw std::logic_error("a fault run without the golden's end");
            equal = end.status == g.end.status && end.crash_reason == g.end.crash_reason &&
                    end.exit_code == g.end.exit_code && end.cycle == g.end.cycle && model == g.model &&
                    b.fim_init_cycle == g.bench.fim_init_cycle && b.have_result == g.bench.have_result &&
                    b.mmio_result == g.bench.mmio_result && b.ram == g.bench.ram;
        }
        if (out) {
            out->have = true;
            out->end = end;
            out->model = model;
            out->bench = b;
        }
    }

    if (recording) {
        rec.file.build = hfim_ckpt::build_id();
        rec.file.key = run_key(run.ram, run.init_addr, run.observe);
        rec.file.end = end_bytes(end, b, run.ram, model);
        hfim_ckpt::write_output(run.checkpoints_out, rec.file.bytes());
    }
    std::string ck;
    if (run.checkpoints && fault.on) {
        auto num = [](long long v) { return v < 0 ? std::string("null") : std::to_string(v); };
        ck = "{\"restored\": " + num(restored) + ", \"compared\": " + std::to_string(compared) +
             ", \"cut\": " + num(cut) + "}";
    }
    std::string golden;
    if (run.sp_min) {
        golden += ", \"sp_min\": " + (sp_low < 0 ? std::string("null") : json_str(hex32((uint32_t)sp_low)));
        vpi_release_handle(sp.h);
    }
    if (run.ram_trace) {
        // The --observe bytes are read at the end.
        for (const Observe& ob : run.observe)
            for (uint32_t w = ob.addr >> 2; w <= (ob.addr + ob.size - 1) >> 2; w++) {
                if (first_read[w] < 0) first_read[w] = end.cycle;
                last_read[w] = end.cycle;
            }
        golden += ", \"ram_trace\": {\"word\": 4, \"reads\": [";
        bool first = true;
        for (size_t w = 0; w < first_read.size(); w++)
            if (first_read[w] >= 0) {
                golden += (first ? "[" : ", [") + std::to_string(w * 4) + ", " + std::to_string(first_read[w]) + ", " +
                          std::to_string(last_read[w]) + "]";
                first = false;
            }
        golden += "]}";
    }
    std::string o = record(run, end, b, fault, trace, ck, equal, golden);
    if (trace.on)
        for (Element& e : trace.el) vpi_release_handle(e.h);
    return o;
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
    g.read_trace = g.sp_min = g.ram_trace = false;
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
            Fault fault = parse_fault(line, 0, RAM_BYTES);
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
            Observe o{(uint32_t)strtoul(v.substr(0, c).c_str(), nullptr, 0),
                      (uint32_t)strtoul(v.substr(c + 1).c_str(), nullptr, 0)};
            if (o.size == 0 || (uint64_t)o.addr + o.size > RAM_BYTES)
                usage_error("--observe " + v + " is not inside the RAM");
            run.observe.push_back(o);
        } else if (a == "--fault") {
            try {
                fault = parse_fault(next(), 0, RAM_BYTES);
            } catch (const BadFault& e) {
                usage_error(e.what());
            }
        } else if (a == "--batch") batch_mode = true;
        else if (a == "--read-trace") run.read_trace = true;
        else if (a == "--sp-min") run.sp_min = true;
        else if (a == "--ram-trace") run.ram_trace = true;
        else if (a == "--checkpoints-out") run.checkpoints_out = next();
        else if (a == "--checkpoint-count") {
            long long n = atoll(next().c_str());
            if (n < 2) usage_error("--checkpoint-count must be 2 or more");
            run.checkpoint_count = (size_t)n;
        } else if (a == "--checkpoints") checkpoints = next();
        else if (a == "--early-stop") {
            run.early_stop = atoll(next().c_str());
            if (run.early_stop < 0) usage_error("--early-stop must be 0 or more");
        } else if (a == "--list-targets") {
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

    if (batch_mode) {
        if (list || fault.on) usage_error("--batch reads its faults from stdin: no --fault or --list-targets");
        if (program.empty()) usage_error("--program is required");
        run.ram.assign(RAM_BYTES / 4, 0);
        load_program(read_program(program), run.ram);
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

    run.ram.assign(RAM_BYTES / 4, 0);
    load_program(read_program(program), run.ram);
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
