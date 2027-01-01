// See trace.hpp. Works on the text that LASRecomp's translator makes: one statement to a line, registers r0.. as whole numbers, and instructions that need
// more than one line in a block `{ ... }` of their own.
#include "trace.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <set>

namespace nx {
namespace {
bool word(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
bool has(const std::string &s, const char *what) { return s.find(what) != std::string::npos; }
bool begins(const std::string &s, const char *with) { return s.rfind(with, 0) == 0; }

// A name of `letter` and digits that begins at `i`; its number and its end
bool named(const std::string &s, size_t i, char letter, uint32_t &n, size_t &end) {
    if (s[i] != letter || (i && (word(s[i - 1]) || s[i - 1] == '.'))) return false;
    for (end = i + 1, n = 0; end < s.size() && s[end] >= '0' && s[end] <= '9' && end < i + 5; end++) n = n * 10 + uint32_t(s[end] - '0');
    return end > i + 1 && (end == s.size() || !word(s[end]));
}
std::vector<uint32_t> registers(const std::string &s) {
    std::vector<uint32_t> all;
    uint32_t n;
    size_t end;
    for (size_t i = 0; i < s.size(); i++)
        if (named(s, i, 'r', n, end)) { if (std::find(all.begin(), all.end(), n) == all.end()) all.push_back(n); }
    return all;
}
struct Constant { std::string text; uint32_t buffer; int64_t at; };
std::vector<Constant> constants(const std::string &s) {  // cb3[4][1], cbr(cb3, ...)
    std::vector<Constant> all;
    for (size_t i = 0; i + 4 < s.size(); i++) {
        if (i && word(s[i - 1])) continue;
        Constant c{{}, 0, -1};
        unsigned buffer, row, column;
        int length = 0;
        if (std::sscanf(s.c_str() + i, "cb%u[%u][%u]%n", &buffer, &row, &column, &length) == 3 && length) c = {s.substr(i, size_t(length)), buffer, int64_t(row) * 16 + column * 4};
        else if (std::sscanf(s.c_str() + i, "cbr(cb%u,", &buffer) == 1) {
            size_t end = i + 3;
            int open = 0;
            do open += s[end] == '(' ? 1 : s[end] == ')' ? -1 : 0, end++; while (open && end < s.size());
            if (open) continue;
            c = {s.substr(i, end - i), buffer, -1};
        } else continue;
        if (std::none_of(all.begin(), all.end(), [&](const Constant &x) { return x.text == c.text; })) all.push_back(c);
    }
    return all;
}

// What an operation does, in a few words
std::string kind_of_operation(const std::string &s) {
    if (has(s, "texture") || has(s, "texelFetch") || has(s, "qlod2(")) return has(s, "textureSize") || has(s, "tsize") || has(s, "QueryLevels") ? "a texture's place or size" : "a texture's texel";
    if (has(s, "imageLoad") || has(s, "imageAtomic")) return "an image's texel";
    if (has(s, "XWord(")) return "memory by address";
    if (has(s, "smem[") || has(s, "lmem[")) return "memory of the shader's own";
    std::string all;
    const auto add = [&](const char *name) { all += (all.empty() ? "" : ", ") + std::string(name); };
    if (has(s, "fma(")) add("a*b+c");
    if (has(s, "x_fmaz(")) add("a*b+c, 0 wins");
    if (has(s, "x_mulz(")) add("a*b, 0 wins");
    if (has(s, "(1.0f / ")) add("1/a");
    if (has(s, "inversesqrt(")) add("1/root");
    else if (has(s, "sqrt(")) add("root");
    if (has(s, "log2(")) add("log2");
    if (has(s, "exp2(")) add("exp2");
    if (has(s, "sin(") || has(s, "cos(")) add("sine");
    if (has(s, "fmin(") || has(s, "fmax(")) add("least/greatest");
    if (has(s, " * ")) add("a*b");
    if (has(s, " + ")) add("a+b");
    if (has(s, "dFd") || has(s, "fswzadd")) add("a difference between places");
    if (has(s, " ? ") && !has(s, "fmin(")) add("a choice");
    if (has(s, "bitfield") || has(s, "bfe_") || has(s, "bfi(") || has(s, " & ") || has(s, " | ") || has(s, "<<") || has(s, ">>")) add("bits");
    if (has(s, "saturate(")) add("cut to 0..1");
    if (has(s, "hpack(") || has(s, "hx(") || has(s, "unpack_h2(")) add("in halves");
    uint32_t n;
    size_t end;
    for (size_t i = 0; i < s.size(); i++) if (named(s, i, 'v', n, end)) { add(("the vertex shader's value " + std::to_string(n)).c_str()); break; }
    if (has(s, "gl_FragCoord")) add("the place");
    return all.empty() ? "as it is" : all;
}
bool is_half(const std::string &s, uint32_t r) { const std::string n = "r" + std::to_string(r); return has(s, ("hx(" + n).c_str()) || has(s, ("unpack_h2(" + n).c_str()) || has(s, ("h2f(" + n).c_str()); }

enum Sort { kFine, kZero, kEndless, kNone };  // (kNone: not a number)
Sort sort_of(uint32_t v, bool halves) {
    if (halves) {
        Sort worst = (v & 0x7FFF7FFF) ? kFine : kZero;
        for (const uint32_t h : {v & 0x7FFF, v >> 16 & 0x7FFF}) if (h >= 0x7C00) worst = std::max(worst, h > 0x7C00 ? kNone : kEndless);
        return worst;
    }
    const uint32_t m = v & 0x7FFFFFFF;
    return !m ? kZero : m > 0x7F800000 ? kNone : m == 0x7F800000 ? kEndless : kFine;
}
std::string half(uint32_t h) {
    const int e = int(h >> 10 & 31), m = int(h & 1023);
    if (e == 31) return m ? "nan" : h >> 15 ? "-inf" : "inf";
    char b[32];
    std::snprintf(b, sizeof b, "%.4g", (h >> 15 ? -1 : 1) * (e ? std::ldexp(1024 + m, e - 25) : std::ldexp(m, -24)));
    return b;
}
std::string number(uint32_t v, bool halves) {
    if (halves) return half(v & 0xFFFF) + "|" + half(v >> 16);
    const float f = std::bit_cast<float>(v);
    char b[48];
    if (sort_of(v, false) == kFine && (std::fabs(f) < 1e-20f || std::fabs(f) > 1e20f)) std::snprintf(b, sizeof b, "#%x", v);
    else if (sort_of(v, false) == kNone) std::snprintf(b, sizeof b, "nan");
    else std::snprintf(b, sizeof b, "%.5g", double(f));
    return b;
}

struct Reader {
    const TracePlan &p;
    const uint32_t *run;  // pairs: step, value
    uint32_t count;
    const std::function<std::string(uint32_t)> &texture;
    std::vector<std::string> &out;
    std::set<uint32_t> seen{};
    unsigned lines = 0;

    const TraceStep &step(uint32_t i) const { return p.steps[run[2 * i]]; }
    uint32_t value(uint32_t i) const { return run[2 * i + 1]; }
    struct Input { int64_t index; std::string name; uint32_t value; Sort sort; bool constant; };
    std::vector<Input> inputs(uint32_t i) const {
        const TraceStep &s = step(i);
        uint32_t begin = i;  // where what it reads was read
        if (s.in_block) while (begin && step(begin).kind != TraceStep::kBlock) begin--;
        const uint32_t block = begin;
        while (begin && step(begin - 1).kind == TraceStep::kConstant) begin--;  // (constants are written down just before)
        std::vector<Input> all;
        for (const uint32_t r : registers(s.from)) {
            uint32_t j = s.in_block ? block : begin, v = 0;
            int64_t found = -1;
            while (j--) if (step(j).kind == TraceStep::kRegister && step(j).to == r) { found = j, v = value(j); break; }
            const bool h = is_half(s.from, r);
            all.push_back({found, "r" + std::to_string(r), v, sort_of(v, h), false});
            all.back().name += " " + number(v, h);
        }
        for (uint32_t j = begin; j < i; j++) {
            const TraceStep &c = step(j);
            if (c.kind != TraceStep::kConstant || !has(s.from, c.from.c_str())) continue;
            char at[32];
            std::snprintf(at, sizeof at, c.at < 0 ? "c%u[...] " : "c%u[%#llx] ", c.to, (unsigned long long)c.at);
            const bool h = has(s.from, ("hx(" + c.from).c_str()) || has(s.from, ("unpack_h2(" + c.from).c_str());
            all.push_back({-1, at + (c.to == 2 ? "texture " + texture(value(j)) : number(value(j), h)), value(j), sort_of(value(j), h), true});
        }
        return all;
    }
    void say(unsigned depth, const std::string &what) { if (lines++ < 48) out.push_back(std::string(2 + 2 * std::min(depth, 20u), ' ') + what); }

    void follow(uint32_t i, unsigned depth) {
        if (!seen.insert(i).second || lines >= 48) return;
        const TraceStep &s = step(i);
        const std::string kind = kind_of_operation(s.from);
        const bool product = has(kind, "a*b"), written = has(s.from, "hpack("), reads = has(kind, "texel") || has(kind, "memory");
        const Sort mine = sort_of(value(i), written);
        const std::vector<Input> in = inputs(i);
        std::string list;
        for (const Input &x : in) list += (list.empty() ? " of " : ", ") + x.name;
        std::vector<const Input *> next;
        const auto take = [&](Sort w, bool one) { for (const Input &x : in) if (x.sort == w && !(one && !next.empty())) next.push_back(&x); };
        bool first = false;
        if (reads) {  // (the numbers it is found by have nothing to do with what is there)
        } else if (mine >= kEndless) {
            take(kNone, false);
            if (next.empty()) take(kEndless, false), first = mine == kNone || next.empty();
            if (first) take(kZero, false);
        } else if (mine == kZero) {
            take(kZero, product && !has(kind, "+c"));
            first = next.empty();
        }
        say(depth, "r" + std::to_string(s.to) + " = " + number(value(i), written) + ": " + kind + list + (first ? "   <- begins here" : reads ? "   <- comes from there" : ""));
        for (const Input *x : next) {
            if (x->index >= 0) follow(uint32_t(x->index), depth + 1);
            else if (!x->constant) say(depth + 1, x->name + ": never set");
        }
    }
};
}  // namespace

TracePlan traced(const std::string &glsl, bool computes, uint64_t memory) {
    TracePlan p;
    const size_t version = glsl.find('\n'), main = glsl.find("\nvoid main() {\n");
    if (version == std::string::npos || main == std::string::npos) return p;
    char head[1400];
    std::snprintf(head, sizeof head,
                  "layout(buffer_reference, std430, buffer_reference_align = 4) buffer TrWords { uint w[]; };\n"
                  "layout(buffer_reference, std430, buffer_reference_align = 4) buffer TrCount { uint n; };\n"
                  "uint64_t tr_memory = %lluul;\nuint tr_at = 0u, tr_n = 0u;\n"
                  "void tr_(uint id, uint v) {\n  if (tr_at == 0u || tr_n >= %uu) return;\n"
                  "  TrWords t = TrWords(tr_memory + uint64_t(tr_at) * 4ul);\n  t.w[1u + 2u * tr_n] = id; t.w[2u + 2u * tr_n] = v; tr_n++; t.w[0] = tr_n;\n}\n"
                  "void tr_begin() {\n%s  uint n = atomicAdd(TrCount(tr_memory).n, 1u);\n"
                  "  uint k = n == 0u ? 0u : n == %uu ? 1u : n == %uu ? 2u : 99u;\n  if (k < %uu) tr_at = %uu + k * %uu;\n}\n",
                  (unsigned long long)memory, kTraceSteps, computes ? "" : "  if (gl_HelperInvocation) return;\n", computes ? 37 : 3000, computes ? 1000 : 60000, kTraceRuns, kTraceHead, 1 + 2 * kTraceSteps);
    p.text = glsl.substr(0, version + 1) + "#extension GL_EXT_buffer_reference : require\n" + glsl.substr(version + 1, main - version) + head + "void main() {\n  tr_begin();\n";

    std::string before, block, stored;  // the line before; what the block so far is made of, and what it is about to store
    int open = 0;                       // braces in the block, 0: in none
    std::vector<std::pair<uint32_t, std::string>> late;  // registers set within a line; written down before the next one, which may be its "else"
    const auto step = [&](TraceStep s, const std::string &v) {
        p.text += "    tr_(" + std::to_string(p.steps.size()) + "u, " + v + ");\n";
        p.steps.push_back(std::move(s));
    };
    for (size_t i = main + 15; i < glsl.size();) {
        const size_t end = std::min(glsl.find('\n', i), glsl.size() - 1);
        const std::string line = glsl.substr(i, end - i);
        i = end + 1;
        const size_t indent = std::min(line.find_first_not_of(' '), line.size());
        const std::string s = line.substr(indent);
        // (a statement may come in between unless the line belongs to the one before it)
        const bool room = !(before.size() >= 4 && before.substr(before.size() - 4) == "else") && !(begins(before, "if ") && before.back() == ')') && !begins(s, "else") && !begins(s, "}") && !begins(s, "case") && !begins(s, "default");
        const int braces = int(std::count(s.begin(), s.end(), '{') - std::count(s.begin(), s.end(), '}'));
        const auto read = [&] { for (const Constant &c : constants(s)) step({TraceStep::kConstant, c.buffer, c.at, open > 0, c.text}, "as_u(" + c.text + ")"); };
        if (!begins(s, "else")) {
            if (room || begins(s, "}")) for (const auto &[r, from] : late) step({TraceStep::kRegister, r, -1, false, from}, "r" + std::to_string(r));
            late.clear();
        }
        const bool opens = !open && begins(s, "{ ") && room;
        uint32_t n;
        size_t after;
        if (opens) {
            read();
            step({TraceStep::kBlock, 0, -1, false, {}}, "0u");
            block = s, stored.clear();
        }
        const bool sets = room && named(s, 0, 'r', n, after) && s.compare(after, 3, " = ") == 0 && s.back() == ';';
        const bool result = room && s[0] == 'c' && s.size() > 9 && s[2] == '[' && s.compare(4, 4, "] = ") == 0 && s.back() == ';' && !computes;
        if (sets) {
            if (!open) read();
            else if (!opens) read();
            p.text += line + "\n";
            step({TraceStep::kRegister, n, -1, open > 0, (open ? block + "\n" : "") + s.substr(after + 3)}, s.substr(0, after));
        } else if (result && !registers(s).empty()) {
            step({TraceStep::kResult, 0, -1, false, s.substr(8)}, "0u");
            p.text += line + "\n";
        } else {
            if (open && !opens && room) {
                read();
                if (const size_t to = s.find(".w = "); begins(s, "XWord(") && to != std::string::npos) step({TraceStep::kResult, 1, -1, true, s.substr(to + 5)}, "0u");
                else if ((begins(s, "imageStore(") || (begins(s, "if (") && has(s, ") imageStore("))) && !stored.empty()) step({TraceStep::kResult, 2, -1, true, stored}, "0u");
            }
            if (open && begins(s, "q[")) stored += s.substr(s.find('=') + 1) + "\n";
            p.text += line + "\n";
            if (open && !opens) block += "\n" + s;
        }
        if (!sets && !result)
            for (size_t k = 1; k + 3 < s.size(); k++)
                if (named(s, k, 'r', n, after) && s.compare(after, 3, " = ") == 0) late.push_back({n, (open ? block + "\n" : "") + s.substr(after + 3, s.find(';', after) - after - 3)});
        if (opens) open = braces;
        else if (open) open += braces;
        open = std::max(open, 0);
        if (!s.empty()) before = s;
    }
    return p;
}

bool gives_no_number(const TracePlan &p, const uint32_t *words) {
    const uint32_t *run = words + kTraceHead;
    const uint32_t count = std::min(run[0], kTraceSteps);
    std::vector<std::string> none;
    const std::function<std::string(uint32_t)> nothing;
    Reader r{p, run + 1, count, nothing, none};
    for (uint32_t i = 0; i < count; i++) {
        if (run[1 + 2 * i] >= p.steps.size()) return false;
        if (r.step(i).kind != TraceStep::kResult) continue;
        for (const auto &x : r.inputs(i)) if (!x.constant && x.sort >= kEndless) return true;
    }
    return false;
}

std::vector<std::string> explain(const TracePlan &p, const uint32_t *words, const std::function<std::string(uint32_t)> &texture) {
    std::vector<std::string> out;
    out.push_back("ran " + std::to_string(words[0]) + " times");
    for (uint32_t k = 0; k < kTraceRuns; k++) {
        const uint32_t *run = words + kTraceHead + k * (1 + 2 * kTraceSteps);
        const uint32_t count = std::min(run[0], kTraceSteps);
        if (!count) continue;
        if (std::any_of(run + 1, run + 1 + 2 * count, [&, i = 0](uint32_t v) mutable { return i++ % 2 == 0 && v >= p.steps.size(); })) { out.push_back("run " + std::to_string(k + 1) + ": unreadable"); continue; }
        Reader r{p, run + 1, count, texture, out};
        out.push_back("run " + std::to_string(k + 1) + ", " + std::to_string(count) + " steps" + (count == kTraceSteps ? " (the rest is lacking)" : ""));
        std::vector<std::pair<Sort, int64_t>> bad;
        std::string results;
        unsigned many = 0;
        for (uint32_t i = 0; i < count; i++) {
            if (r.step(i).kind != TraceStep::kResult) continue;
            for (const auto &x : r.inputs(i)) {
                if (many++ < 16) results += " " + x.name;
                if (x.sort != kFine && x.index >= 0) bad.push_back({x.sort, x.index});
            }
        }
        out.push_back("  gives" + (results.empty() ? " nothing" : results));
        std::stable_sort(bad.begin(), bad.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
        for (size_t i = 0; i < bad.size() && i < 4; i++) r.follow(uint32_t(bad[i].second), 0);
    }
    return out;
}
}  // namespace nx
