// What the program does over time: a line for every ten seconds. And at the end, where all its threads spend a few seconds. A program that
// waits for something that never comes shows neither an error nor a stop; this shows since when, and which functions ask again and again.
#include <execinfo.h>
#include <signal.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <map>
#include <mutex>
#include <set>
#include <thread>

#include "../graphics/graphics.hpp"
#include "../graphics/vulkan.hpp"
#include "../services/files.hpp"
#include "core.hpp"

namespace nx {
namespace {
struct Thread { pid_t host; uint64_t id; };
struct Count { uint64_t times = 0, before = 0, last = 0; uint32_t result = 0; };
std::mutex g_lock;
std::vector<Thread> g_threads;
std::map<std::pair<std::string, uint32_t>, Count> g_messages;
uint64_t g_begin;

struct Gone {  // a thread that ends is not looked at any more
    pid_t host = 0;
    ~Gone() {
        if (!host) return;
        std::lock_guard l(g_lock);
        std::erase_if(g_threads, [&](const Thread &t) { return t.host == host; });
    }
};

void look(const char *tag, size_t lines);
uint64_t g_tick = 10;  // seconds

void timeline() {
    int still = 0, slow = 0, slow_looks = 0;
    FileReads read_before{};
    uint64_t frames_before = 0;
    for (;;) {
        sleep(unsigned(g_tick));
        const FileReads r = romfs_reads();
        const uint64_t frames = frames_shown();
        std::string s;
        {
            std::lock_guard l(g_lock);
            std::vector<std::pair<uint64_t, std::string>> most;
            for (auto &[what, n] : g_messages) {
                if (n.times != n.before) most.push_back({n.times - n.before, what.first + " " + std::to_string(what.second)});
                n.before = n.times;
            }
            std::sort(most.rbegin(), most.rend());
            for (size_t i = 0; i < most.size() && i < 8; i++) s += (i ? ", " : "") + most[i].second + " x" + std::to_string(most[i].first);
        }
        LOG("[time] %3.0f s: %llu frames%s, %llu reads of %.1f MB%s%s; messages: %s\n", double(plat_now_ns() - g_begin) / 1e9, (unsigned long long)(frames - frames_before), vulkan_busy().c_str(),
            (unsigned long long)(r.reads - read_before.reads), double(r.bytes - read_before.bytes) / 1e6, r.reads != read_before.reads ? ", the last from " : "", r.reads != read_before.reads ? r.last.c_str() : "", s.c_str());
        // The first time that the picture stands still for long: what every thread is doing. Whoever sees the report was not there.
        if (still >= 0 && (still = frames == frames_before ? still + 1 : 0) == 2) still = -1, look("still", 8);
        // And when it has run at less than two thirds of its best speed for half a minute: which functions take the time. Again after two minutes,
        // because the first time is mostly while a match loads.
        static uint64_t best = 0;
        best = std::max(best, frames - frames_before);
        if (slow < 0) slow++;
        else if ((slow = frames != frames_before && (frames - frames_before) * 3 < best * 2 ? slow + 1 : 0) == 3) slow = slow_looks++ < 3 ? -9 : -1000000000, look("speed", 10);
        read_before = r, frames_before = frames;
    }
}

constexpr int kDepth = 48, kSamples = 24000;
struct Sample { pid_t thread; int n; void *at[kDepth]; };
Sample *g_samples;
std::atomic<int> g_sampled;
void sample(int) {
    const int i = g_sampled.fetch_add(1);
    if (i >= kSamples) return;
    Sample &s = g_samples[i];
    s.thread = pid_t(syscall(SYS_gettid));
    __atomic_store_n(&s.n, backtrace(s.at, kDepth), __ATOMIC_RELEASE);
}
void look(const char *tag, size_t lines) {
    static std::mutex one;
    std::lock_guard alone(one);
    if (!g_samples) g_samples = static_cast<Sample *>(calloc(kSamples, sizeof(Sample)));
    if (!g_samples) return;
    for (int i = 0; i < kSamples; i++) g_samples[i].n = 0;
    g_sampled = 0;
    struct sigaction a = {};
    a.sa_handler = sample, a.sa_flags = SA_RESTART;
    sigaction(SIGUSR2, &a, nullptr);
    std::map<pid_t, uint64_t> ids;
    int rounds = 0;
    for (const uint64_t end = plat_now_ns() + 3000000000; plat_now_ns() < end && g_sampled < kSamples; rounds++) {
        {
            std::lock_guard l(g_lock);  // (a thread cannot end meanwhile)
            for (const Thread &t : g_threads) ids[t.host] = t.id, syscall(SYS_tgkill, getpid(), t.host, SIGUSR2);
        }
        usleep(5000);
    }
    usleep(50000);
    std::map<uint64_t, std::map<std::string, int>> inside;  // the same for the innermost function alone
    std::map<uint64_t, std::map<std::string, int>> found;  // by thread: in how many looks a function was there
    std::map<void *, std::string> names;
    const int n = std::min(g_sampled.load(), kSamples);
    for (int i = 0; i < n; i++) {
        const Sample &s = g_samples[i];
        std::set<std::string> here;
        if (__atomic_load_n(&s.n, __ATOMIC_ACQUIRE) > 2) {  // (after this handler and what called it)
            const std::string at = host_place(reinterpret_cast<uint64_t>(s.at[2]));
            inside[ids[s.thread]][at.empty() ? "a library" : at]++;
        }
        for (int k = 0; k < __atomic_load_n(&s.n, __ATOMIC_ACQUIRE); k++) {
            const auto [it, first] = names.try_emplace(s.at[k]);
            if (first) it->second = host_place(reinterpret_cast<uint64_t>(s.at[k]));
            if (!it->second.empty()) here.insert(it->second);
        }
        for (const std::string &f : here) found[ids[s.thread]][f]++;
    }
    LOG("[%s] %d looks at %zu threads; how often each function was there\n", tag, rounds, ids.size());
    for (const auto &[id, all] : found) {
        std::vector<std::pair<int, std::string>> most;
        for (const auto &[f, times] : all) most.push_back({times, f});
        std::sort(most.rbegin(), most.rend());
        for (size_t i = 0; i < most.size() && i < lines; i++) LOG("[%s] thread %llu: %d %s\n", tag, (unsigned long long)id, most[i].first, most[i].second.c_str());
        most.clear();
        for (const auto &[f, times] : inside[id]) most.push_back({times, f});
        std::sort(most.rbegin(), most.rend());
        for (size_t i = 0; i < most.size() && i < 5; i++) LOG("[%s] thread %llu itself: %d %s\n", tag, (unsigned long long)id, most[i].first, most[i].second.c_str());
    }
}
}  // namespace

void watch_look() { look("busy", 60); }

void watch_begin(uint64_t tick) {
    if (tick) g_tick = tick;
    g_begin = plat_now_ns();
    std::thread(timeline).detach();
}

void watch_thread() {
    thread_local Gone here;
    if (here.host) [[likely]] return;
    const KThread *t = kernel_current_thread();
    if (!t) return;
    here.host = pid_t(syscall(SYS_gettid));
    std::lock_guard l(g_lock);
    g_threads.push_back({here.host, t->id});
}

void watch_message(const char *to, uint32_t command, uint32_t result) {
    std::lock_guard l(g_lock);
    Count &n = g_messages[{to, command}];
    n.times++, n.result = result, n.last = plat_now_ns();
}

void watch_report() {
    std::unique_lock l(g_lock, std::try_to_lock);
    if (!l) return;
    for (const auto &[what, n] : g_messages) {
        char answer[32] = "ok";
        if (n.result == ~0u) std::snprintf(answer, sizeof answer, "no answer");
        else if (n.result) std::snprintf(answer, sizeof answer, "%04u-%04u", 2000 + (n.result & 0x1FF), n.result >> 9 & 0x1FFF);
        LOG("[messages] %s command %u: %llu, the last at %.0f s -> %s\n", what.first.c_str(), what.second, (unsigned long long)n.times, double(n.last - g_begin) / 1e9, answer);
    }
}
}  // namespace nx
