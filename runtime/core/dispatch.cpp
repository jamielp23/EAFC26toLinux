// Calls by guest address, system calls, and the end of the program with a report of where it stood.
#include <cxxabi.h>
#include <execinfo.h>
#include <setjmp.h>
#include <signal.h>
#include <sys/ucontext.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <deque>
#include <memory>
#include <mutex>
#include <set>

#include "../graphics/graphics.hpp"
#include "core.hpp"

extern "C" {
#include "ipc.h"
}

extern "C" const char __executable_start;
extern "C" {
[[gnu::weak]] extern const uint64_t rt_more_count, rt_more_addrs[];
[[gnu::weak]] extern const GuestFn rt_more_ptrs[];
}
namespace nx {
Loader g_loader;

namespace {
struct Host { std::string name; HostFn fn; std::atomic<uint64_t> calls{0}; };
std::deque<Host> g_host;  // addresses HLE_BASE + 16 * index
std::mutex g_host_lock;
std::atomic<uint64_t> g_svc[0x80];
struct Message { const char *to; uint32_t command, result; };  // to a service; result kNoAnswer: not answered
constexpr uint32_t kNoAnswer = ~0u, kCalls = 128;
struct Call { uint32_t number, times; uint64_t x[4], pc, lr, thread; Message message; };
Call g_last[kCalls];  // the latest system calls (threads may overwrite each other's: a hint, not a record)
std::atomic<uint64_t> g_last_count;

// The position of the header with this name in a message (its start depends on what comes before), or 0.
uint32_t header(const uint32_t *m, uint32_t magic) {
    for (uint32_t i = 4; i < 56; i += 4)
        if (m[i] == magic) return i;
    return 0;
}

// Who a request is for, for the report.
Message message_to(const Cpu *c) {
    const auto *m = reinterpret_cast<const uint32_t *>(c->tpidrro);
    const uint32_t type = m[0] & 0xFFFF, at = header(m, 0x49434653);  // "SFCI"
    KObject *o = handle_get(uint32_t(c->x[0]));
    if ((type != 4 && type != 6) || !at || !o || o->type != KOBJ_SESSION) return {};
    const auto *s = reinterpret_cast<const KSession *>(o);
    const Service *to = s->svc;
    if (s->domain) to = at >= 8 && m[at - 3] < 256 ? s->domain->objs[m[at - 3]] : nullptr;
    return {to ? to->name : "?", m[at + 2], kNoAnswer};
}

// The host functions a thread called last: when one of them crashes, no other trace of it is left.
struct HostCall { const char *name; uint64_t x[4], from; };
constexpr unsigned kHostCalls = 8;
thread_local HostCall t_host[kHostCalls];
thread_local unsigned t_host_count;

GuestFn found(uint64_t a) {
    for (uint64_t i = 0; i < rt_module_count; i++) {
        const RtModule &m = rt_modules[i];
        if (a - m.base >= m.size) continue;
        const uint64_t *e = m.fn_addrs + m.fn_count, *p = std::lower_bound(m.fn_addrs, e, a);
        return p != e && *p == a ? m.fn_ptrs[p - m.fn_addrs] : nullptr;
    }
    return nullptr;
}
GuestFn find(uint64_t a) {
    if (const GuestFn f = found(a)) return f;
    if (!&rt_more_count) return nullptr;  // (recompiler/more_functions.py has not run)
    const uint64_t *e = rt_more_addrs + rt_more_count, *p = std::lower_bound(rt_more_addrs, e, a);
    if (p == e || *p != a) return nullptr;
    static std::mutex one;
    static std::set<uint64_t> said;
    if (std::lock_guard l(one); said.insert(a).second && said.size() < 200) LOG("[more] %s was called: one of the functions found afterwards\n", describe(a).c_str());
    return rt_more_ptrs[p - rt_more_addrs];
}

constexpr unsigned kCache = 4096;
thread_local struct { uint64_t addr; GuestFn fn; } t_cache[kCache];
unsigned slot(uint64_t pc) { return unsigned((pc >> 4) ^ (pc >> 14)) & (kCache - 1); }

// setjmp and longjmp. The guest's own functions keep and bring back the guest's registers; what is kept here is the place in the translated
// program (generate.py calls _setjmp there). An entry is dead once its function has returned: the stack pointer tells.
struct HostPlace { jmp_buf at; };
struct Mark { uint64_t buffer, sp, back; std::unique_ptr<HostPlace> host; };
thread_local std::vector<Mark> t_marks;
thread_local const Mark *t_landing;  // longjmp is under way
thread_local uint64_t t_landings, t_landed;  // how often on this thread, and where last

[[noreturn]] void land(Cpu *c) {
    const Mark *m = t_landing;
    t_landing = nullptr;
    c->x[30] = m->back;
    t_landings++, t_landed = m->back;
    _longjmp(m->host->at, 1);
}

[[gnu::noinline]] void miss(Cpu *c) {
    const uint64_t pc = c->pc;
    if (t_landing && pc == t_landing->back) land(c);  // (the SDK's longjmp ends with a jump there)
    if (pc - HLE_BASE < HLE_SIZE && !(pc & 15) && (pc - HLE_BASE) / 16 < g_host.size()) {
        Host &h = g_host[(pc - HLE_BASE) / 16];
        h.calls.fetch_add(1, std::memory_order_relaxed);
        t_host[t_host_count++ % kHostCalls] = {h.name.c_str(), {c->x[0], c->x[1], c->x[2], c->x[3]}, c->x[30]};
        if (!h.fn) FATAL("the game needs %s, which the runtime does not have yet (called from %s)\n", h.name.c_str(), describe(c->x[30]).c_str());
        // Objects such as builders lie on the program's stack, with sizes that only the program knows. A function of ours that takes one for
        // bigger than it is writes over the caller's saved registers, and the program crashes much later. So it is noticed here.
        const uint64_t frame = c->x[29];
        if (frame & 7 || frame < c->sp || frame - c->sp > 0x10000) [[clang::musttail]] return h.fn(c);
        uint64_t saved[2];
        std::memcpy(saved, reinterpret_cast<void *>(frame), 16);
        h.fn(c);
        if (std::memcmp(saved, reinterpret_cast<void *>(frame), 16)) [[unlikely]]
            FATAL("%s wrote over the frame of its caller, %s, at %llx: an object there is smaller than the runtime thinks\n", h.name.c_str(),
                  describe(saved[1]).c_str(), (unsigned long long)frame);
        return;
    }
    GuestFn f = find(pc);
    if (!f) FATAL("no function at %s (called from %s)\n", describe(pc).c_str(), describe(c->x[30]).c_str());
    t_cache[slot(pc)] = {pc, f};
    [[clang::musttail]] return f(c);
}

std::string demangled(std::string_view s) {
    int status = 0;
    char *p = abi::__cxa_demangle(std::string(s).c_str(), nullptr, nullptr, &status);
    std::string out = p ? p : std::string(s);
    free(p);
    return out;
}

thread_local uint64_t t_fault;  // where this thread crashed
std::atomic<int> g_ending{0};
char g_reason[1024];

void on_fault(int sig, siginfo_t *info, void *context) {
    const auto *u = static_cast<const ucontext_t *>(context);
    // Translated functions keep the guest's registers in memory, so the host address is the best hint to the place.
    rt_fatal_msg("%s at address %llx, host code %llx\n", sig == SIGSEGV || sig == SIGBUS ? "memory fault" : "crash",
                 (unsigned long long)(uintptr_t)info->si_addr, (unsigned long long)u->uc_mcontext.gregs[REG_RIP]);
    t_fault = u->uc_mcontext.gregs[REG_RIP];
    // For a crash that no operation of the guest explains: what the machine was doing.
    const auto g = [&](int r) { return (unsigned long long)u->uc_mcontext.gregs[r]; };
    if (sig == SIGSEGV) LOG("[fatal]   %s\n", g(REG_ERR) & 16 ? "running code" : g(REG_ERR) & 2 ? "writing" : "reading");
    LOG("[fatal]   host ax %llx bx %llx cx %llx dx %llx si %llx di %llx bp %llx sp %llx\n", g(REG_RAX), g(REG_RBX), g(REG_RCX), g(REG_RDX), g(REG_RSI), g(REG_RDI), g(REG_RBP), g(REG_RSP));
    LOG("[fatal]   host 8 %llx 9 %llx 10 %llx 11 %llx 12 %llx 13 %llx 14 %llx 15 %llx\n", g(REG_R8), g(REG_R9), g(REG_R10), g(REG_R11), g(REG_R12), g(REG_R13), g(REG_R14), g(REG_R15));
    if (t_landings) LOG("[fatal]   this thread did %llu longjmps, the last one to %s\n", (unsigned long long)t_landings, describe(t_landed).c_str());
    rt_fatal_trace();
}

}  // namespace

uint64_t host_function(std::string_view name, HostFn fn) {
    std::lock_guard lock(g_host_lock);
    for (size_t i = 0; i < g_host.size(); i++)
        if (g_host[i].name == name) return HLE_BASE + 16 * i;
    if (g_host.size() * 16 >= HLE_SIZE) FATAL("too many host functions\n");
    auto &h = g_host.emplace_back();
    h.name = name, h.fn = fn;
    return HLE_BASE + 16 * (g_host.size() - 1);
}

std::string describe(uint64_t a) {
    char b[64];
    if (const char *n = hle_name_at(a)) return n;
    for (const Module *m : g_loader.modules()) {
        if (a - m->base >= m->size) continue;
        // The function around it, named only if exactly that function is exported: the nearest name would mislead.
        uint64_t at = a;
        for (uint64_t i = 0; i < rt_module_count; i++) {
            const RtModule &t = rt_modules[i];
            const uint64_t *p = std::upper_bound(t.fn_addrs, t.fn_addrs + t.fn_count, a);
            if (t.base == m->base && p != t.fn_addrs) at = p[-1];
        }
        std::string_view name;
        for (const auto &[n, v] : m->exports)
            if (v == at) name = n;
        std::snprintf(b, sizeof b, "%s+0x%llx", m->name.c_str(), (unsigned long long)(a - m->base));
        if (name.empty()) return b;
        std::string s = std::string(b) + " (" + demangled(name).substr(0, 200);
        std::snprintf(b, sizeof b, "+0x%llx)", (unsigned long long)(a - at));
        return s + b;
    }
    std::snprintf(b, sizeof b, "0x%llx", (unsigned long long)a);
    return b;
}

// Host address -> translated function, for backtraces.
std::string host_place(uint64_t pc) {
    static const auto all = [] {
        std::vector<std::pair<uint64_t, uint64_t>> v;
        for (uint64_t i = 0; i < rt_module_count; i++)
            for (uint64_t k = 0; k < rt_modules[i].fn_count; k++) v.push_back({reinterpret_cast<uint64_t>(rt_modules[i].fn_ptrs[k]), rt_modules[i].fn_addrs[k]});
        std::sort(v.begin(), v.end());
        return v;
    }();
    auto it = std::upper_bound(all.begin(), all.end(), std::pair<uint64_t, uint64_t>{pc, ~0ull});
    return it == all.begin() || it == all.end() ? "" : describe(it[-1].second);  // (after the last one comes the runtime's own code)
}

void jump_back(Cpu *c, const char *name) {
    const uint64_t buffer = c->x[0], real = g_loader.find(name);
    const auto m = std::find_if(t_marks.begin(), t_marks.end(), [&](const Mark &x) { return x.buffer == buffer; });
    if (!real) FATAL("no module has %s\n", name);
    if (m == t_marks.end() || m->sp < c->sp) FATAL("%s to a place that is not known (%llx), called from %s\n", name, (unsigned long long)buffer, describe(c->x[30]).c_str());
    t_landing = &*m;
    guest_call(c, real);
    land(c);
}

void look_back(int argument, const char *what) {
    LOG("[look] x%d %s\n", argument, what);
    const Cpu *c = kernel_current_cpu();
    if (!c) return;
    uint64_t back = c->x[30], frame = c->x[29];
    for (int i = 0; i < 8 && back; i++) {
        LOG("[look] place %#llx in %s\n", (unsigned long long)back, describe(back).c_str());
        if (frame & 7 || frame < c->sp || frame - c->sp > 0x10000) break;
        back = LD64(frame + 8), frame = LD64(frame);
    }
}

void print_host_calls(const char *tag) {
    for (unsigned i = t_host_count > kHostCalls ? t_host_count - kHostCalls : 0; i < t_host_count; i++) {
        const HostCall &h = t_host[i % kHostCalls];
        LOG("%s   called %s(%llx, %llx, %llx, %llx) from %s\n", tag, h.name, (unsigned long long)h.x[0], (unsigned long long)h.x[1], (unsigned long long)h.x[2],
            (unsigned long long)h.x[3], describe(h.from).c_str());
    }
}

void print_calls() {
    const uint64_t n = g_last_count;
    for (uint64_t i = n > kCalls ? n - kCalls : 0; i < n; i++) {
        const Call &k = g_last[i % kCalls];
        if (const Message &m = k.message; m.to) {
            char answer[32] = "ok";
            if (m.result == kNoAnswer) std::strcpy(answer, "no answer");
            else if (m.result) std::snprintf(answer, sizeof answer, "%04u-%04u", 2000 + (m.result & 0x1FF), m.result >> 9 & 0x1FFF);
            LOG("[last] thread %llu message to %s: command %u -> %s%s\n", (unsigned long long)k.thread, m.to, m.command, answer,
                k.times > 1 ? (" (the last of " + std::to_string(k.times) + ")").c_str() : "");
            continue;
        }
        LOG("[last] thread %llu system call 0x%02x(%llx, %llx, %llx, %llx) %s from %s\n", (unsigned long long)k.thread, k.number, (unsigned long long)k.x[0],
            (unsigned long long)k.x[1], (unsigned long long)k.x[2], (unsigned long long)k.x[3], (k.times > 1 ? "and " + std::to_string(k.times - 1) + " more" : "in " + describe(k.pc) + ",").c_str(), describe(k.lr).c_str());
    }
    for (const Host &h : g_host)
        if (uint64_t n = h.calls) LOG("[calls] host %s: %llu\n", h.name.c_str(), (unsigned long long)n);
    for (unsigned i = 0; i < 0x80; i++)
        if (uint64_t n = g_svc[i]) LOG("[calls] system call 0x%02x: %llu\n", i, (unsigned long long)n);
}

void stop(int status) {
    alarm(20);  // (should the report itself get stuck, for example on a lock)
    print_calls();
    watch_report();
    graphics_report();
    kernel_dump_threads("[threads]");
    LOG("[end] %s", *g_reason ? g_reason : "stopped\n");
    _exit(status);
}
}  // namespace nx

using namespace nx;

extern "C" const char *nx_where(uint64_t a) {  // (for the corrected kernel.c)
    static thread_local std::string s;
    return (s = describe(a)).c_str();
}
extern "C" {
// Called just before the guest's setjmp: where the host's own is to put its registers.
void *rt_setjmp(Cpu *c) {
    const uint64_t buffer = c->x[0], sp = c->sp;
    std::erase_if(t_marks, [&](const Mark &m) { return m.sp < sp || m.buffer == buffer; });
    t_marks.push_back({buffer, sp, c->x[30], std::make_unique<HostPlace>()});
    return &t_marks.back().host->at;
}
volatile int g_fnprof;
void fnprof_hit(uint64_t, uint64_t, uint64_t) {}
int rt_hook(Cpu *, uint64_t) { return 0; }

// Always a tail call, so that chains of indirect jumps do not use up the host's stack.
void rt_dispatch(Cpu *c) {
    const auto &e = t_cache[slot(c->pc)];
    if (__builtin_expect(e.addr == c->pc, 1)) [[clang::musttail]] return e.fn(c);
    [[clang::musttail]] return miss(c);
}

void guest_call(Cpu *c, uint64_t addr) {
    const uint64_t lr = c->x[30];
    c->x[30] = 0, c->pc = addr;
    rt_dispatch(c);
    c->x[30] = lr;
}

void las_svc(Cpu *c, uint32_t number, uint64_t pc);  // LASRecomp's kernel.c

void rt_svc(Cpu *c, uint32_t number, uint64_t pc) {
    watch_thread();
    if (number < 0x80) g_svc[number].fetch_add(1, std::memory_order_relaxed);
    const KThread *t = kernel_current_thread();
    const uint64_t thread = t ? t->id : 0, count = g_last_count.load(std::memory_order_relaxed);
    Call &before = g_last[(count - 1) % kCalls];
    Call *mine = &before;
    const Message message = number == 0x21 ? message_to(c) : Message{};
    // The same again (another address, perhaps) only counts, or a loop would push out everything else.
    if (count && before.number == number && before.thread == thread && before.message.to == message.to && before.message.command == message.command &&
        (message.to || (number != 0x21 && before.lr == c->x[30])))
        before.times++;
    else *(mine = &g_last[g_last_count.fetch_add(1, std::memory_order_relaxed) % kCalls]) =
             {number, 1, {c->x[0], c->x[1], c->x[2], c->x[3]}, pc, c->x[30], thread, message};
    rt_unwind_point();
    if (memory_svc(c, number) || system_svc(c, number)) return;
    if (number == 0x07) {
        std::snprintf(g_reason, sizeof g_reason, "the program ended itself (ExitProcess)\n");
        stop(0);
    }
    if (number == 0x26 && !(c->x[0] >> 31 & 1))
    {
        char code[64] = "";
        if (c->x[1] && c->x[2] == 4) {  // the usual case: the result code of what went wrong
            const uint32_t r = LD32(c->x[1]);
            std::snprintf(code, sizeof code, ", error %04u-%04u (0x%x)", 2000 + (r & 0x1FF), r >> 9 & 0x1FFF, r);
        }
        FATAL("the program gave up (svcBreak, reason %llx%s) in %s, called from %s\n", (unsigned long long)c->x[0], code, describe(pc).c_str(),
              describe(c->x[30]).c_str());
    }
    if (message.to) {
        const auto *m = reinterpret_cast<const uint32_t *>(c->tpidrro);
        mine->message.result = kNoAnswer;
        las_svc(c, number, pc);
        const uint32_t at = header(m, 0x4F434653);  // "SFCO"
        if (!c->x[0] && at) mine->message.result = m[at + 2];
        watch_message(message.to, message.command, !c->x[0] && at ? m[at + 2] : kNoAnswer);
        return;
    }
    [[clang::musttail]] return las_svc(c, number, pc);
}
void rt_udf(Cpu *, uint64_t pc) { FATAL("reached code that is not translated, in %s\n", describe(pc).c_str()); }
void rt_brk(Cpu *c, uint32_t imm, uint64_t pc) {
    FATAL("the program stopped itself (brk %u) in %s, called from %s\n", imm, describe(pc).c_str(), describe(c->x[30]).c_str());
}

void rt_fatal_msg(const char *format, ...) {
    if (g_ending.exchange(1)) for (;;) pause();  // the first one reports
    va_list args;
    va_start(args, format);
    vsnprintf(g_reason, sizeof g_reason, format, args);
    va_end(args);
    LOG("[fatal] %s", g_reason);
}
void rt_fatal_trace(void) {
    signal(SIGSEGV, SIG_DFL), signal(SIGBUS, SIG_DFL), signal(SIGALRM, SIG_DFL);
    alarm(20);
    if (Cpu *c = kernel_current_cpu()) {
        LOG("[fatal] thread %llu, sp %llx, return address %s\n", (unsigned long long)kernel_current_thread()->id, (unsigned long long)c->sp, describe(c->x[30]).c_str());
        for (int i = 0; i < 31; i += 4)
            LOG("[fatal]   x%-2d %016llx %016llx %016llx %016llx\n", i, (unsigned long long)c->x[i], (unsigned long long)c->x[i + 1], (unsigned long long)c->x[i + 2],
                (unsigned long long)(i + 3 < 31 ? c->x[i + 3] : 0));
    }
    print_host_calls("[fatal]");
    plat_print_backtrace();
    stop(3);
}

const char *hle_name_at(uint64_t pc) {
    const uint64_t i = (pc - HLE_BASE) / 16;
    return pc >= HLE_BASE && i < g_host.size() ? g_host[i].name.c_str() : nullptr;
}
uint64_t loader_find_symbol(const char *name) { return g_loader.find(name); }

void plat_print_backtrace(void) {
    void *frames[64];
    const int n = backtrace(frames, 64);
    // The runtime's own functions between the crash and the game: tests/game/find_fault.py turns these offsets into names and lines.
    const auto base = reinterpret_cast<uint64_t>(&__executable_start);
    int first = 0;
    while (t_fault && first < n && reinterpret_cast<uint64_t>(frames[first]) != t_fault) first++;
    for (int i = first; t_fault && i < n && i < first + 12; i++) {
        const auto at = reinterpret_cast<uint64_t>(frames[i]);
        LOG("[fatal]   place %#llx\n", (unsigned long long)(at - base - (i > first)));
        if (!host_place(at).empty()) break;
    }
    if (t_fault && first == n) LOG("[fatal]   place %#llx\n", (unsigned long long)(t_fault - base));
    std::string last;
    for (int i = 0, shown = 0; i < n && shown < 30; i++) {
        std::string s = host_place(reinterpret_cast<uint64_t>(frames[i]));
        if (!s.empty() && s != last) LOG("[fatal]   in %s\n", s.c_str()), shown++, last = s;
    }
}

void crash_handler_install(void) {
    static thread_local uint8_t stack[0x10000];
    const stack_t alt = {stack, 0, sizeof stack};
    sigaltstack(&alt, nullptr);
    struct sigaction a = {};
    a.sa_sigaction = on_fault, a.sa_flags = SA_SIGINFO | SA_ONSTACK;
    for (int s : {SIGSEGV, SIGBUS, SIGILL, SIGFPE}) sigaction(s, &a, nullptr);
}
}
