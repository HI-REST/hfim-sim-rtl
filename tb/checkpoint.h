// SPDX-FileCopyrightText: 2026 HI-REST and the HFIM contributors
// SPDX-License-Identifier: MIT
//
// Checkpoints of a verilated model and its testbench, in memory and in the
// file HFIM keeps beside a golden (PROTOCOL.md, Checkpoints). Nothing here
// knows the design: a checkpoint is the model's state as Verilator's
// --savable serializes it, plus the testbench's own state as the testbench
// encodes it (`bench`), plus a hash of both that the testbench computes.
//
// The file is little-endian:
//
//   "HFIMCKP1"  u64 build  u64 key  u64 every  u32 count
//   count x { i64 cycle  u64 hash  blob model  blob bench }
//   blob end
//
// a blob being u32 size and its bytes. `build` is the hash of the testbench
// binary (a model of another build lays its state out differently), `key`
// the testbench's hash of the program and the options the run depends on,
// `every` the checkpoints' interval in cycles (checkpoint i is at cycle
// i x every), `end` the testbench's record of how the run ended.

#ifndef HFIM_TB_CHECKPOINT_H_
#define HFIM_TB_CHECKPOINT_H_

#include "verilated_save.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

namespace hfim_ckpt {

static const char MAGIC[9] = "HFIMCKP1";

// A checkpoint file the testbench cannot use: a usage error.
struct BadCheckpoints : std::runtime_error {
    using std::runtime_error::runtime_error;
};

// -- hashing ---------------------------------------------------------------

// 64-bit FNV-1a over bytes, then mixed, so a word-wise caller can chain it.
static inline uint64_t hash_bytes(const void* data, size_t n, uint64_t h = 0xcbf29ce484222325ull) {
    const uint8_t* p = static_cast<const uint8_t*>(data);
    // Eight bytes a step: the RAM is hashed at every compared checkpoint.
    while (n >= 8) {
        uint64_t w;
        memcpy(&w, p, 8);
        h = (h ^ w) * 0x100000001b3ull;
        h ^= h >> 29;
        p += 8;
        n -= 8;
    }
    while (n--) h = (h ^ *p++) * 0x100000001b3ull;
    return h;
}

// The testbench binary's hash: a checkpoint is only restored by the build
// that took it.
static inline uint64_t build_id() {
    std::ifstream f("/proc/self/exe", std::ios::binary);
    std::vector<char> b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (b.empty()) throw BadCheckpoints("cannot read /proc/self/exe to identify this build");
    return hash_bytes(b.data(), b.size());
}

// -- the model's state in memory -------------------------------------------

// Verilator's serializer writing into a vector instead of a file. One
// object serves every save of a run (its buffer is allocated once).
class MemSave final : public VerilatedSerialize {
    std::vector<uint8_t>* m_out = nullptr;

public:
    template <class Model>
    void save(Model& top, std::vector<uint8_t>& out) {
        out.clear();
        m_out = &out;
        m_cp = m_bufp;
        m_isOpen = true;
        header();
        *this << top;
        close();
    }
    void flush() override {
        if (m_out) m_out->insert(m_out->end(), m_bufp, m_cp);
        m_cp = m_bufp;
    }
    void close() override {
        if (!m_isOpen) return;
        trailer();
        flush();
        m_isOpen = false;
        m_out = nullptr;
    }
};

// Verilator's deserializer reading from a vector.
class MemRestore final : public VerilatedDeserialize {
    const std::vector<uint8_t>& m_in;
    size_t m_pos = 0;

public:
    explicit MemRestore(const std::vector<uint8_t>& in) : m_in(in) {
        m_endp = m_bufp;
        m_isOpen = true;
        header();
    }
    ~MemRestore() override { close(); }
    void fill() override {
        uint8_t* rp = m_bufp;
        for (uint8_t* sp = m_cp; sp < m_endp; *rp++ = *sp++) {}
        m_endp = m_bufp + (m_endp - m_cp);
        m_cp = m_bufp;
        size_t room = (size_t)(m_bufp + bufferSize() - m_endp);
        size_t n = std::min(room, m_in.size() - m_pos);
        memcpy(m_endp, m_in.data() + m_pos, n);
        m_pos += n;
        m_endp += n;
        while (m_endp < m_bufp + bufferSize()) *m_endp++ = '\0';
    }
    void close() override {
        if (!m_isOpen) return;
        trailer();
        m_isOpen = false;
    }
};

template <class Model>
static inline void restore_model(Model& top, const std::vector<uint8_t>& in) {
    MemRestore is(in);
    is >> top;
}

// -- a byte encoder for the testbench's own state --------------------------

struct Writer {
    std::vector<uint8_t> b;
    template <class T>
    void put(const T& v) {
        const uint8_t* p = reinterpret_cast<const uint8_t*>(&v);
        b.insert(b.end(), p, p + sizeof v);
    }
    void blob(const std::vector<uint8_t>& v) {
        put((uint32_t)v.size());
        b.insert(b.end(), v.begin(), v.end());
    }
    void str(const std::string& s) { blob(std::vector<uint8_t>(s.begin(), s.end())); }
};

struct Reader {
    const std::vector<uint8_t>& b;
    size_t pos = 0;
    explicit Reader(const std::vector<uint8_t>& v) : b(v) {}
    void need(size_t n) const {
        if (pos + n > b.size()) throw BadCheckpoints("checkpoint file truncated");
    }
    template <class T>
    T get() {
        T v;
        need(sizeof v);
        memcpy(&v, b.data() + pos, sizeof v);
        pos += sizeof v;
        return v;
    }
    std::vector<uint8_t> blob() {
        uint32_t n = get<uint32_t>();
        need(n);
        std::vector<uint8_t> v(b.begin() + pos, b.begin() + pos + n);
        pos += n;
        return v;
    }
    std::string str() {
        std::vector<uint8_t> v = blob();
        return std::string(v.begin(), v.end());
    }
};

// -- the checkpoints of one run --------------------------------------------

struct Checkpoint {
    int64_t cycle = 0;
    uint64_t hash = 0;
    std::vector<uint8_t> model, bench;
};

struct File {
    uint64_t build = 0, key = 0, every = 1;
    std::vector<Checkpoint> cps;  // cps[i].cycle == i * every
    std::vector<uint8_t> end;

    // The last checkpoint at or before `cycle`, or null.
    const Checkpoint* at_or_before(int64_t cycle) const {
        if (cps.empty() || cycle < 0) return nullptr;
        uint64_t i = (uint64_t)cycle / every;
        if (i >= cps.size()) i = cps.size() - 1;
        return &cps[i];
    }
    // The checkpoint at exactly `cycle`, or null.
    const Checkpoint* at(int64_t cycle) const {
        if (cycle < 0 || (uint64_t)cycle % every) return nullptr;
        uint64_t i = (uint64_t)cycle / every;
        return i < cps.size() ? &cps[i] : nullptr;
    }

    std::vector<uint8_t> bytes() const {
        Writer w;
        w.b.insert(w.b.end(), MAGIC, MAGIC + 8);
        w.put(build);
        w.put(key);
        w.put(every);
        w.put((uint32_t)cps.size());
        for (const Checkpoint& c : cps) {
            w.put(c.cycle);
            w.put(c.hash);
            w.blob(c.model);
            w.blob(c.bench);
        }
        w.blob(end);
        return w.b;
    }

    static File parse(const std::vector<uint8_t>& data) {
        if (data.size() < 8 || memcmp(data.data(), MAGIC, 8) != 0)
            throw BadCheckpoints("not a checkpoint file (no HFIMCKP1 header)");
        Reader r(data);
        r.pos = 8;
        File f;
        f.build = r.get<uint64_t>();
        f.key = r.get<uint64_t>();
        f.every = r.get<uint64_t>();
        if (f.every == 0) throw BadCheckpoints("checkpoint interval 0");
        uint32_t n = r.get<uint32_t>();
        f.cps.resize(n);
        for (uint32_t i = 0; i < n; i++) {
            Checkpoint& c = f.cps[i];
            c.cycle = r.get<int64_t>();
            c.hash = r.get<uint64_t>();
            c.model = r.blob();
            c.bench = r.blob();
            if ((uint64_t)c.cycle != i * f.every) throw BadCheckpoints("checkpoint out of place");
        }
        f.end = r.blob();
        if (r.pos != data.size()) throw BadCheckpoints("bytes after the end of the checkpoint file");
        return f;
    }
};

// While a run records: a checkpoint every `every` cycles, the interval
// doubled (every other checkpoint dropped) whenever there would be more than
// `most`, so a run of any length keeps between most/2 and most of them.
struct Recorder {
    File file;
    size_t most = 64;
    bool due(int64_t cycle) const { return cycle >= 0 && (uint64_t)cycle % file.every == 0; }
    void add(Checkpoint c) {
        file.cps.push_back(std::move(c));
        while (file.cps.size() > most) {
            std::vector<Checkpoint> kept;
            for (size_t i = 0; i < file.cps.size(); i += 2) kept.push_back(std::move(file.cps[i]));
            file.cps.swap(kept);
            file.every *= 2;
        }
    }
};

// -- transport ---------------------------------------------------------------

// A file, or with "-" a line on stdin with the size in bytes and then the
// bytes (as --program -).
static inline std::vector<uint8_t> read_input(const std::string& path) {
    if (path == "-") {
        char line[32];
        char* end = nullptr;
        if (!fgets(line, sizeof line, stdin)) throw BadCheckpoints("--checkpoints -: no size line on stdin");
        long long n = strtoll(line, &end, 10);
        if (end == line || (*end != '\n' && *end != '\0') || n <= 0 || n > (1ll << 31))
            throw BadCheckpoints("--checkpoints -: a line with the size in bytes must come first");
        std::vector<uint8_t> v((size_t)n);
        if (fread(v.data(), 1, v.size(), stdin) != v.size())
            throw BadCheckpoints("--checkpoints -: stdin ended before " + std::to_string(n) + " bytes");
        return v;
    }
    std::ifstream f(path, std::ios::binary);
    if (!f) throw BadCheckpoints("cannot open checkpoint file " + path);
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

// A file, or with "-" on stdout: a line "hfim-checkpoints <size>", the
// bytes and a newline, before the result line.
static inline void write_output(const std::string& path, const std::vector<uint8_t>& data) {
    if (path == "-") {
        printf("hfim-checkpoints %zu\n", data.size());
        fwrite(data.data(), 1, data.size(), stdout);
        printf("\n");
        return;
    }
    std::string tmp = path + ".tmp";
    FILE* f = fopen(tmp.c_str(), "wb");
    if (!f || fwrite(data.data(), 1, data.size(), f) != data.size() || fclose(f) != 0)
        throw BadCheckpoints("cannot write checkpoint file " + path);
    if (rename(tmp.c_str(), path.c_str()) != 0) throw BadCheckpoints("cannot write checkpoint file " + path);
}

}  // namespace hfim_ckpt

#endif  // HFIM_TB_CHECKPOINT_H_
