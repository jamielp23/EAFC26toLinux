// Finds machine code that reads a place on the stack to which no instruction before it can have written: a fault of the compiler, seen in very
// big functions. Reads `objdump -d --no-show-raw-insn` output from standard input; prints a line for each such read, and with a number as its
// argument also `big <function> <jumps>` for each function with that many jumps or more.
#include <algorithm>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

namespace {
struct Insn { unsigned long at; int op, to, push, lo, n, wlo, wn; bool falls, table; };  // to: jump target index; [lo, +n) read, [wlo, +wn) written, in bytes from rsp

struct Function {
    std::string name;
    std::vector<Insn> insns;
    std::vector<unsigned long> target;
    std::vector<std::string> text;
};

int size_of(const char *op, const char *args) {
    if (std::strstr(args, "%ymm")) return 32;
    if (std::strstr(args, "%xmm")) {
        const size_t n = std::strlen(op);
        const std::string_view s(op, n);
        if (s.find("movss") != s.npos || s.find("movd") != s.npos && s.find("movdq") == s.npos && s.find("movddup") == s.npos) return 4;
        if (s.find("movsd") != s.npos || s.find("movq") != s.npos || s.find("movlp") != s.npos || s.find("movhp") != s.npos) return 8;
        return 16;
    }
    return 8;
}

long g_big = LONG_MAX;
void finish(Function &f, unsigned long &functions, unsigned long &bad) {
    auto &v = f.insns;
    const size_t n = v.size();
    if (!n) return;
    functions++;
    if (const long jumps = std::count_if(v.begin(), v.end(), [](const Insn &x) { return x.op; }); jumps >= g_big) std::printf("big %s %ld\n", f.name.c_str(), jumps);
    std::unordered_map<unsigned long, int> index;
    for (size_t i = 0; i < n; i++) index[v[i].at] = int(i);
    std::vector<int> tables, blocks;
    std::vector<char> leads(n, 0);
    leads[0] = 1;
    for (size_t i = 0; i < n; i++) {
        v[i].to = -1;
        if (f.target[i]) if (auto it = index.find(f.target[i]); it != index.end()) v[i].to = it->second, leads[it->second] = 1;
        if (v[i].op && i + 1 < n) leads[i + 1] = 1;
    }
    // Depth of the stack before each instruction, along the ways through the function; blocks that only a table of jumps leads to have its depth
    std::vector<int> depth(n, INT32_MIN), todo{0};
    depth[0] = 0;
    int table_depth = INT32_MIN;
    const auto flow = [&] {
        while (!todo.empty()) {
            int i = todo.back();
            todo.pop_back();
            for (;;) {
                const Insn &x = v[i];
                const int d = depth[i] + x.push;
                if (x.table) table_depth = d;
                if (x.to >= 0 && depth[x.to] == INT32_MIN) depth[x.to] = d, todo.push_back(x.to);
                if (!x.falls || size_t(i + 1) >= n || depth[i + 1] != INT32_MIN) break;
                depth[++i] = d;
            }
        }
    };
    flow();
    std::vector<char> by_table(n, 0);
    if (table_depth != INT32_MIN)
        for (size_t i = 1; i < n; i++)
            if (depth[i] == INT32_MIN && leads[i] && f.text[i].rfind("nop", 0) && f.text[i].rfind("cs ", 0) && f.text[i].rfind("data16", 0) && f.text[i].rfind("xchg", 0) && f.text[i].rfind("int3", 0))
                depth[i] = table_depth, by_table[i] = 1, todo.push_back(int(i)), flow();
    // What may have been written before each block: the union over all ways to it. Kept as bits, one for each 4 bytes below the entry's rsp. A
    // function can have a very big stack: so many bytes of it at a time, or the bits of all its blocks would not fit into memory.
    int deepest = 0;
    for (size_t i = 0; i < n; i++) if (depth[i] != INT32_MIN) deepest = std::max(deepest, depth[i] + std::max(0, v[i].push));
    constexpr int kPart = 8192;
    constexpr size_t words = kPart / 4 / 64;
    std::vector<char> parts(size_t(deepest / kPart) + 1, 0);  // (those that something reads)
    for (size_t i = 0; i < n; i++) if (depth[i] != INT32_MIN && v[i].n) for (int at : {depth[i] - v[i].lo - v[i].n, depth[i] - v[i].lo - 1}) if (at >= 0 && at < deepest) parts[at / kPart] = 1;
    std::vector<int> block(n, -1), first;
    for (size_t i = 0; i < n; i++) if (leads[i]) block[i] = int(first.size()), first.push_back(int(i));
    for (int from = 0; from < deepest; from += kPart) {
    if (!parts[from / kPart]) continue;
    const int until = std::min(from + kPart, deepest);
    std::vector<uint64_t> in(first.size() * words, 0);
    std::vector<char> queued(first.size(), 0), reached(first.size(), 0);
    std::vector<uint64_t> table_in(words, 0), now(words);
    std::vector<int> queue{0};
    queued[0] = reached[0] = 1;
    const auto set = [&](std::vector<uint64_t> &bits, int d, int lo, int size) {
        for (int b = d - lo - size; b < d - lo; b += 4) if (b >= from && b < until) bits[size_t((b - from) / 4) / 64] |= 1ull << ((b - from) / 4 % 64);
    };
    const auto give = [&](int b) {
        bool more = !reached[b];
        reached[b] = 1;
        for (size_t w = 0; w < words; w++) if (now[w] & ~in[b * words + w]) in[b * words + w] |= now[w], more = true;
        if (more && !queued[b]) queued[b] = 1, queue.push_back(b);
    };
    const auto walk = [&](int b, bool report) {
        std::copy_n(&in[b * words], words, now.begin());
        for (size_t i = first[b]; i < n; i++) {
            const Insn &x = v[i];
            if (depth[i] == INT32_MIN) return;
            if (report && x.n && x.lo >= 0) {
                bool any = false, inside = false;
                for (int at = depth[i] - x.lo - x.n; at < depth[i] - x.lo; at += 4) if (at >= from && at < until) inside = true, any |= now[size_t((at - from) / 4) / 64] >> ((at - from) / 4 % 64) & 1;
                if (inside && !any && depth[i] > 0) std::printf("%s %lx: %s\n", f.name.c_str(), x.at, f.text[i].c_str()), bad++;
            }
            if (x.push > 0) set(now, depth[i] + x.push, 0, x.push == 8 ? 8 : 0);
            if (x.wn) set(now, depth[i], x.wlo, x.wn);
            if (!report) {
                if (x.to >= 0) give(block[x.to]);
                if (x.table) {
                    bool more = false;
                    for (size_t w = 0; w < words; w++) if (now[w] & ~table_in[w]) table_in[w] |= now[w], more = true;
                    if (more) for (size_t k = 0; k < first.size(); k++) if (by_table[first[k]]) { const auto keep = now; now = table_in; give(int(k)); now = keep; }
                }
            }
            if (!x.falls) return;
            if (i + 1 < n && leads[i + 1]) { if (!report) give(block[i + 1]); return; }
        }
    };
    while (!queue.empty()) {
        const int b = queue.back();
        queue.pop_back();
        queued[b] = 0;
        walk(b, false);
    }
    for (size_t b = 0; b < first.size(); b++) if (reached[b]) walk(int(b), true);
    }
}
}  // namespace

int main(int argc, char **argv) {
    if (argc > 1) g_big = std::atol(argv[1]);
    char *line = nullptr;
    size_t room = 0;
    Function f;
    unsigned long functions = 0, bad = 0, count = 0;
    while (getline(&line, &room, stdin) > 0) {
        if (char *open = std::strstr(line, " <"); open && line[0] != ' ' && std::strstr(open, ">:")) {
            finish(f, functions, bad);
            f = {};
            f.name.assign(open + 2, std::strstr(open, ">:"));
            continue;
        }
        char *colon = std::strchr(line, ':');
        if (line[0] != ' ' || !colon || colon[1] != '\t') continue;
        count++;
        Insn x{std::strtoul(line, nullptr, 16), 0, -1, 0, 0, 0, 0, 0, true, false};
        char *op = colon + 2;
        if (char *e = std::strpbrk(op, "\n#")) *e = 0;
        std::string text = op;
        while (!text.empty() && text.back() == ' ') text.pop_back();
        char *args = std::strchr(op, ' ');
        if (args) { *args++ = 0; while (*args == ' ') args++; } else args = op + std::strlen(op);
        const std::string_view o(op), a(args);
        unsigned long target = 0;
        if (o[0] == 'j') {
            x.op = 1;
            if (args[0] == '*') x.table = true, x.falls = false;
            else target = std::strtoul(args, nullptr, 16), x.falls = o.substr(0, 3) != "jmp";
        } else if (o.substr(0, 3) == "ret" || o == "ud2") x.op = 1, x.falls = false;
        else if (o == "push") x.push = 8;
        else if (o == "pop") x.push = -8;
        else if ((o == "sub" || o == "add") && args[0] == '$' && a.size() > 5 && a.substr(a.rfind(',') + 1).substr(0, 4) == "%rsp") x.push = int(std::strtoull(args + 1, nullptr, 0)) * (o == "sub" ? 1 : -1);
        if (const char *m = std::strstr(args, "(%rsp"); m && o != "call") {
            const char *b = m;
            while (b > args && b[-1] != ',' && b[-1] != ' ' && b[-1] != '*') b--;
            const int at = b == m ? 0 : int(std::strtol(b, nullptr, 0));
            const char *close = std::strchr(m, ')');
            const bool last = close[1] == 0 || close[1] == ' ', indexed = m[5] == ',';
            if (o == "lea" || indexed) x.wlo = at, x.wn = 256;  // (its address is taken, or it is an array)
            else if (last && o != "vldmxcsr" && o.substr(0, 3) != "cmp" && o.substr(0, 4) != "test" && o.substr(0, 2) != "bt") {
                const bool moves = o == "vstmxcsr" || o == "stmxcsr" || o.find("mov") != o.npos || o.substr(0, 3) == "set" || o.find("extract") != o.npos;
                x.wlo = at, x.wn = std::max(4, size_of(op, args));
                if (!moves) x.lo = at, x.n = 4;
            } else x.lo = at, x.n = o.substr(0, 4) == "movz" || o.substr(0, 4) == "movs" ? 1 : size_of(op, args) >= 8 && o.find("broadcast") == o.npos ? 4 : 4;
        }
        f.insns.push_back(x), f.target.push_back(target), f.text.push_back(std::move(text));
    }
    finish(f, functions, bad);
    std::fprintf(stderr, "%lu functions, %lu instructions, %lu reads of what was never written\n", functions, count, bad);
}
