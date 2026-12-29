// Host side of run_game.py: loads the modules with the project's loader, links them, then runs recompiled functions from the
// starting states in a file and compares every register and every byte of memory that the emulated original wrote.
// Usage: compare <jobs file, or -> <module file>...        "-": load and link only
#include <setjmp.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <iterator>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#include "module_loader.hpp"
#include "rt_modules.h"

namespace {
// Kept in step with run_game.py.
constexpr uint64_t kScratch = 0x6FD0000000, kScratchSize = 0x4000, kStack = 0x6FE0000000, kStackSize = 0x40000;
struct Regs { uint64_t x[31], sp; __uint128_t v[32]; };
struct State { Regs regs; uint8_t scratch[kScratchSize]; };
struct Job { uint64_t entry; uint32_t state, writes; Regs regs; };  // then `writes` times: address, size, bytes

enum { kEqual = 0, kDiffers = 1, kNoFunction = 3, kTrap = 4 };

GuestFn find(uint64_t a) {
    for (uint64_t i = 0; i < rt_module_count; i++) {
        const RtModule &m = rt_modules[i];
        if (a - m.base >= m.size) continue;
        const uint64_t *e = m.fn_addrs + m.fn_count, *p = std::lower_bound(m.fn_addrs, e, a);
        return p != e && *p == a ? m.fn_ptrs[p - m.fn_addrs] : nullptr;
    }
    return nullptr;
}

[[noreturn]] void finish(int code) {
    std::fflush(stdout);
    _exit(code);
}
#define LL(x) (unsigned long long)(x)
[[noreturn]] void trap(const char *what, uint64_t pc) {
    std::printf("%s at %llx", what, LL(pc));
    finish(kTrap);
}

struct Reader {
    std::vector<uint8_t> b;
    size_t at = 0;
    const uint8_t *take(size_t n) {
        if (b.size() - at < n) throw nx::LoadError("jobs file is cut short");
        return b.data() + (at += n) - n;
    }
    template <class T> T get() { T v; std::memcpy(&v, take(sizeof v), sizeof v); return v; }
};
std::vector<uint8_t> contents(const char *path) {
    std::ifstream f(path, std::ios::binary);
    return {(std::istreambuf_iterator<char>(f)), {}};
}

// In a process of its own, so that no function sees what another one changed.
[[noreturn]] void run(const Job &j, const State &s, Reader &r) {
    alignas(16) static Cpu c;
    static uint8_t want[kScratchSize];
    alarm(20);
    std::memcpy(c.x, s.regs.x, sizeof s.regs.x);
    std::memcpy(c.v, s.regs.v, sizeof s.regs.v);
    c.sp = s.regs.sp, c.pc = j.entry;
    std::memcpy(reinterpret_cast<void *>(kScratch), s.scratch, kScratchSize);
    std::memcpy(want, s.scratch, kScratchSize);
    rt_dispatch(&c);
    for (int i = 0; i < 31; i++)
        if (c.x[i] != j.regs.x[i]) { std::printf("x%d is %llx, not %llx", i, LL(c.x[i]), LL(j.regs.x[i])); finish(kDiffers); }
    if (c.sp != j.regs.sp) { std::printf("sp is %llx, not %llx", LL(c.sp), LL(j.regs.sp)); finish(kDiffers); }
    for (int i = 0; i < 32; i++)
        if (c.v[i] != j.regs.v[i]) {
            std::printf("v%d is %016llx%016llx, not %016llx%016llx", i, LL(c.v[i] >> 64), LL(c.v[i]), LL(j.regs.v[i] >> 64), LL(j.regs.v[i]));
            finish(kDiffers);
        }
    for (uint32_t i = 0; i < j.writes; i++) {
        const uint64_t a = r.get<uint64_t>(), n = r.get<uint64_t>();
        const uint8_t *v = r.take(n);
        if (a - kScratch < kScratchSize && n <= kScratch + kScratchSize - a) std::memcpy(want + (a - kScratch), v, n);
        else if (std::memcmp(reinterpret_cast<void *>(a), v, n)) { std::printf("memory at %llx differs", LL(a)); finish(kDiffers); }
    }
    for (uint64_t i = 0; i < kScratchSize; i++)
        if (reinterpret_cast<uint8_t *>(kScratch)[i] != want[i]) { std::printf("scratch memory at +%llx differs", LL(i)); finish(kDiffers); }
    finish(kEqual);
}

void map(uint64_t at, uint64_t size) {
    if (mmap(reinterpret_cast<void *>(at), size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0) != reinterpret_cast<void *>(at))
        throw nx::LoadError("no room for the test's own memory");
}
}  // namespace

extern "C" {
volatile int g_fnprof;
void fnprof_hit(uint64_t, uint64_t, uint64_t) {}
// Where setjmp was called: longjmp ends with a jump there, with the stack pointer of that time.
struct Mark { uint64_t back, sp; jmp_buf host; };
static std::deque<Mark> marks;
void *rt_setjmp(Cpu *c) { return &marks.emplace_front(Mark{c->x[30], c->sp, {}}).host; }
void rt_dispatch(Cpu *c) {
    GuestFn f = find(c->pc);
    if (!f)
        for (Mark &m : marks)
            if (m.back == c->pc && m.sp == c->sp) _longjmp(m.host, 1);
    if (!f) { std::printf("%llx", LL(c->pc)); finish(kNoFunction); }
    __attribute__((musttail)) return f(c);
}
int rt_hook(Cpu *, uint64_t) { return 0; }
void rt_svc(Cpu *, uint32_t, uint64_t pc) { trap("system call", pc); }
void rt_brk(Cpu *, uint32_t, uint64_t pc) { trap("brk", pc); }
void rt_udf(Cpu *, uint64_t pc) { trap("untranslated instruction", pc); }
uint64_t rt_ticks(void) { return 0; }
}

int main(int argc, char **argv) try {
    if (argc < 3 || uint64_t(argc - 2) != rt_module_count) throw nx::LoadError("wrong number of module files");
    nx::Loader loader;
    for (uint64_t i = 0; i < rt_module_count; i++) {
        const RtModule &t = rt_modules[i];
        const nx::Module &m = loader.load(t.name, contents(argv[i + 2]), t.base, t.build_id);
        if (m.size != t.size) throw nx::LoadError(m.name + ": size differs from the generator's");
    }
    const nx::LinkReport report = loader.link();
    if (!std::strcmp(argv[1], "-")) {
        for (const nx::Module *m : loader.modules()) std::printf("loaded %s %llx %llx\n", m->name.c_str(), LL(m->base), LL(m->size));
        for (const auto &u : report.unresolved) std::printf("unresolved %s\n", u.c_str());
        for (const auto &t : report.tls_descriptors) std::printf("tls %s %llx\n", t.module.c_str(), LL(t.slot));
        return 0;
    }
    map(kScratch, kScratchSize), map(kStack - kStackSize, kStackSize + 0x2000);
    Reader r{contents(argv[1])};
    std::vector<State> states(r.get<uint32_t>());
    const uint32_t jobs = r.get<uint32_t>();
    for (State &s : states) s = r.get<State>();
    for (uint32_t i = 0; i < jobs; i++) {
        const Job j = r.get<Job>();
        const size_t writes = r.at;
        for (uint32_t k = 0; k < j.writes; k++) { r.get<uint64_t>(); r.take(r.get<uint64_t>()); }
        std::fflush(stdout);
        const pid_t pid = fork();
        if (pid < 0) throw nx::LoadError("cannot start a process");
        if (!pid) {
            r.at = writes;
            run(j, states.at(j.state), r);
        }
        int st = 0;
        waitpid(pid, &st, 0);
        // after the child's own words: how it ended
        if (WIFSIGNALED(st)) std::printf("\tsignal %d\n", WTERMSIG(st));
        else std::printf("\t%d\n", WEXITSTATUS(st));
    }
    return 0;
} catch (const nx::LoadError &e) {
    std::printf("load error: %s\n", e.what());
    return 2;
}
