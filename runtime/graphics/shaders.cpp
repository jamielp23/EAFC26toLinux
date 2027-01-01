// Translates every shader the game brings, once, from Maxwell machine code to GLSL (LASRecomp's nvn/maxwell/translate.c), and counts what
// cannot be translated and why. The results are generated from the game's code: they stay in the build folder.
#include <unistd.h>

#include <algorithm>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <thread>
#include <vector>

#include "../core/core.hpp"
#include "graphics.hpp"
extern "C" {
#include "nvn/maxwell/shader.h"
}

namespace nx {
namespace {
constexpr const char *kStage[6] = {"vert", "frag", "geom", "tesc", "tese", "comp"};
constexpr uint64_t kMost = 0x40000;  // bytes of one shader; the translator reads no more than 65,536 instructions either
struct Job { std::vector<uint8_t> code; int stage; uint64_t hash; std::vector<uint8_t> constants; };
std::mutex g_lock;
std::condition_variable g_more;
std::deque<Job> g_jobs;
std::set<uint64_t> g_seen;
std::string g_folder;
struct Count { unsigned seen = 0, translated = 0, memory = 0, zero = 0; } g_count[6];
std::map<std::string, unsigned> g_reasons;
std::map<std::string, unsigned> g_handles;
std::map<std::string, std::set<unsigned>> g_places;  // where the numbers of textures and images are in c2, by stage and instruction, and what is read of c0
std::map<uint64_t, unsigned> g_starts;
bool g_busy = false;

uint64_t word(const uint8_t *p) { uint64_t v; std::memcpy(&v, p, 8); return v; }

// Where the instructions of a compute shader begin. With the older SDK of LASRecomp's game that is at once; FC 26's have a header that
// begins with 0x12345679, whose length is not known: they begin at the first place from which on, without a gap, an EXIT is reached.
uint64_t start_of(const uint8_t *code, uint64_t limit) {
    if (limit < 8 || uint32_t(word(code)) != 0x12345679) return 0;
    for (uint64_t start = 0x20; start < std::min<uint64_t>(limit, 0x400); start += 0x20)
        for (uint64_t at = start, i = 0; at + 8 <= limit; at += 8, i++) {
            const uint64_t w = word(code + at);
            if (!w || (i % 4 == 0 && w >> 63)) break;  // (each fourth word holds timing: 63 bits)
            if (i % 4 && (w & 0xFFF0000000000000) == 0xE300000000000000) return start;
        }
    return ~0ull;
}

// Where the instructions end, by the translator's own rule: a branch to itself after the last one, or an empty word.
uint64_t end_of(const uint8_t *code, uint64_t limit, int stage) {
    const uint64_t start = stage == STAGE_COMPUTE ? 0 : 0x80;
    uint64_t end = start;
    for (uint64_t at = start, i = 0; at + 8 <= limit; at += 8, i++) {
        const uint64_t w = word(code + at);
        if (i % 4 == 0) continue;
        if ((w & 0xFFF0000000000000) == 0xE240000000000000 && (w >> 20 & 0xFFFFFF) == 0xFFFFF8 && end > start) return at + 8;
        if (!w && i > 4) return at;
        end = at + 8;
    }
    return end;
}

// How a shader makes the number (handle) that names a texture or image, when the instruction takes it from a register: "c2[]|c3[]" for two words
// of constant buffers put together. Only kinds, for the report: it tells what a translation has to follow.
std::string handle_from(const uint8_t *code, uint64_t at, unsigned reg, std::set<unsigned> &places, int depth = 0) {
    if (reg == 255) return "0";
    if (depth > 4) return "...";
    while (at >= 8) {
        at -= 8;
        if (at / 8 % 4 == 0) continue;
        const uint64_t w = word(code + at);
        const unsigned op = unsigned(w >> 48), to = w & 0xFF;
        const bool ldc = (op & 0xFFF8) == 0xEF90, two = ldc && (op & 7) == 5;
        if (op >= 0xE200 && op < 0xE400) return "(branch)";
        if ((to != reg && !(two && to + 1 == reg)) || (op & 0xFF00) == 0xEB00 || (op & 0xFFF0) == 0xEF50 || (op & 0xFFF8) == 0xEED8) continue;
        const auto constant = [&](unsigned buffer, unsigned offset) { if (buffer == 2) places.insert(offset); };
        const std::string slot = "c" + std::to_string(w >> 34 & 31) + "[]";
        const auto from = [&](unsigned r) { return handle_from(code, at, r, places, depth + 1); };
        if ((op & 0xFFF8) == 0x4C98 || (op & 0xFFF8) == 0x4C40) constant(w >> 34 & 31, (w >> 20 & 0x3FFF) * 4);
        if (ldc && (w >> 8 & 0xFF) == 0xFF) constant(w >> 36 & 31, (w >> 20 & 0xFFFF) + (to == reg ? 0 : 4));
        if (ldc) return "c" + std::to_string(w >> 36 & 31) + ((w >> 8 & 0xFF) == 0xFF ? "[]" : "[register]");
        switch (op & 0xFFF8) {
        case 0x4C98: return slot;                                      // MOV
        case 0x5C98: return from(w >> 20 & 0xFF);
        case 0x4C40: return "(" + from(w >> 8 & 0xFF) + "|" + slot + ")";  // LOP, whichever of its operations
        case 0x5C40: return "(" + from(w >> 8 & 0xFF) + "|" + from(w >> 20 & 0xFF) + ")";
        }
        char b[16];
        std::snprintf(b, sizeof b, "op%03x", op >> 4);
        return b;
    }
    return "nothing";
}
void handles(const uint8_t *code, uint64_t size, std::map<std::string, unsigned> &out, std::map<std::string, std::set<unsigned>> &places) {
    for (uint64_t at = 0; at + 8 <= size; at += 8) {
        const uint64_t w = word(code + at);
        if (at / 8 % 4 == 0) continue;
        const char *what = nullptr;
        unsigned reg = w >> 20 & 0xFF;
        if (w >> 51 == 0xDEB8 >> 3) what = "TEX";
        if (w >> 51 == 0xDEF8 >> 3) what = "TLD4";
        if (w >> 56 == 0xEB && !(w >> 51 & 1)) what = w >> 53 & 1 ? "SUST" : "SULD", reg = w >> 39 & 0xFF;
        if (what) out[std::string(what) + " " + handle_from(code, at, reg, places[what])]++;
    }
}

std::string reason(std::string e) {  // the same for all shaders with the same trouble: without the place
    if (const size_t at = e.find(" at 0x"); at != e.npos) e.resize(at);
    return e;
}

// Shaders whose branches stayed one big switch, on which a driver can spend half a minute, by the instructions that can be the reason
std::map<std::string, unsigned> g_switches;
void why_switch(const Job &job) {
    std::set<std::string> found;
    for (uint64_t at = job.stage == STAGE_COMPUTE ? 0 : 0x80; at + 8 <= job.code.size(); at += 8) {
        if (at / 8 % 4 == 0) continue;
        const unsigned op = unsigned(word(job.code.data() + at) >> 52);
        for (const auto &[code, name] : {std::pair{0xE20u, "JMX"}, {0xE21u, "JMP"}, {0xE22u, "JCAL"}, {0xE25u, "BRX"}, {0xE26u, "CAL"}, {0xE27u, "PRET"}, {0xE32u, "RET"}})
            if (op == code) found.insert(name);
    }
    std::string s = kStage[job.stage];
    for (const std::string &f : found) s += " " + f;
    if (found.contains("BRX")) s += job.constants.empty() ? " without constants" : " with constants";
    std::lock_guard l(g_lock);
    g_switches[s]++;
}

void work() {
    for (;;) {
        std::unique_lock l(g_lock);
        g_busy = false;
        g_more.wait(l, [] { return !g_jobs.empty(); });
        g_busy = true;
        Job job = std::move(g_jobs.front());
        g_jobs.pop_front();
        l.unlock();
        ShaderKey key = {};
        key.glsl = 1;
        key.vs_out_mask = ~0u;
        const uint64_t size = job.code.size();
        job.code.resize(size + 64);  // (it reads whole bundles)
        ShaderInfo *s = nullptr;
        std::string why;
        if (job.stage == STAGE_VERTEX || job.stage == STAGE_FRAGMENT || job.stage == STAGE_COMPUTE) {
            {
                std::lock_guard one(shader_translator());
                maxwell_gmem_base = GUEST_LO, maxwell_gmem_size = 0x320000000, maxwell_const_data = nullptr, maxwell_const_size = 0;
                maxwell_x_constants = job.constants.empty() ? nullptr : job.constants.data(), maxwell_x_constants_size = job.constants.size();
                s = maxwell_translate(job.code.data(), size, job.stage, &key);
            }
            if (s->msl && std::strstr(s->msl, "switch (pc)")) why_switch(job);
            if (!s->msl) why = reason(s->error[0] ? s->error : "no reason given");
        } else {
            why = std::string("no translation for this stage: ") + kStage[job.stage];
        }
        char name[40];
        std::snprintf(name, sizeof name, "%016llx.%s", (unsigned long long)job.hash, kStage[job.stage]);
        std::map<std::string, unsigned> made;
        std::map<std::string, std::set<unsigned>> places;
        if (job.stage == STAGE_COMPUTE || size > 0x80) handles(job.code.data() + (job.stage == STAGE_COMPUTE ? 0 : 0x80), size - (job.stage == STAGE_COMPUTE ? 0 : 0x80), made, places);
        l.lock();
        for (const auto &[k, v] : made) g_handles[k] += v;
        for (const auto &[k, v] : places) g_places["c2 for " + std::string(kStage[job.stage]) + " " + k].insert(v.begin(), v.end());
        for (const char *p = s && s->msl ? s->msl : ""; (p = std::strstr(p, "cb0[")); p++) {
            unsigned row, column;
            if (std::sscanf(p, "cb0[%u][%u]", &row, &column) == 2) g_places["c0 for " + std::string(kStage[job.stage])].insert(row * 16 + column * 4);
        }
        Count &n = g_count[job.stage];
        if (s && s->msl) n.translated++, n.memory += std::strstr(s->msl, "uniform XRanges") != nullptr, n.zero += std::strstr(s->msl, "float x_mulz(") != nullptr;
        else g_reasons[why]++;
        const std::string folder = g_folder;
        l.unlock();
        if (s && s->msl && !folder.empty()) std::ofstream(folder + "/" + name) << s->msl;
        if (s) maxwell_free(s);
    }
}
}  // namespace

void shader_folder(const char *folder) {
    std::error_code e;
    std::filesystem::create_directories(folder, e);
    for (const auto &f : std::filesystem::directory_iterator(folder, e))  // (only what an earlier start left here)
        for (const char *s : kStage)
            if (f.path().extension() == std::string(".") + s && f.path().stem().string().size() == 16) std::filesystem::remove(f.path(), e);
    std::lock_guard l(g_lock);
    g_folder = folder;
}

std::mutex &shader_translator() {
    static std::mutex one;
    return one;
}
std::pair<uint64_t, uint64_t> shader_extent(const uint8_t *code, uint64_t limit, int stage) {
    const uint64_t start = stage == STAGE_COMPUTE ? start_of(code, std::min(limit, kMost)) : 0;
    if (start == ~0ull) return {0, 0};
    return {start, end_of(code + start, std::min(limit - start, kMost), stage)};
}
uint64_t shader_constants(uint64_t code, uint64_t offset, uint64_t size) {
    return offset && size ? std::min<uint64_t>({size, 0x10000, memory_after(code + offset)}) : 0;
}
uint64_t shader_hash(const uint8_t *code, uint64_t size, int stage) {
    uint64_t h = 0xcbf29ce484222325 ^ uint64_t(stage);
    for (uint64_t i = 0; i < size; i++) h = (h ^ code[i]) * 0x100000001b3;
    return h;
}

void shader_seen(const uint8_t *code, uint64_t limit, int stage, const uint8_t *constants, uint64_t constants_size) {
    const auto [start, size] = shader_extent(code, limit, stage);
    code += start;
    const uint64_t h = shader_hash(code, size, stage);
    std::lock_guard l(g_lock);
    if (stage == STAGE_COMPUTE && g_starts[size ? start : ~0ull]++ == 0) LOG("[shaders] a compute shader's code begins %#llx bytes in%s\n", (unsigned long long)start, size ? "" : ": not found");
    if (!g_seen.insert(h).second) return;
    static bool started = false;
    if (!started) started = true, std::thread(work).detach();
    g_count[stage].seen++;
    g_jobs.push_back({{code, code + size}, stage, h, {constants, constants + constants_size}});
    g_more.notify_one();
}

void shader_report() {
    std::unique_lock l(g_lock, std::defer_lock);
    for (int i = 0; i < 500; i++) {  // (what is still waiting: at most five seconds)
        l.lock();
        if (g_jobs.empty() && !g_busy) break;
        l.unlock();
        usleep(10000);
    }
    if (!l.owns_lock()) l.lock();
    for (int i = 0; i < 6; i++)
        if (g_count[i].seen)
            LOG("[shaders] %s: %u different ones, %u translated, %u of them use memory by address, %u multiply so that 0 wins\n", kStage[i], g_count[i].seen, g_count[i].translated, g_count[i].memory, g_count[i].zero);
    if (!g_jobs.empty()) LOG("[shaders] %zu not looked at yet\n", g_jobs.size());
    for (const auto &[k, n] : g_switches) LOG("[shaders] branches left as one big switch, %u times: %s\n", n, k.c_str());
    std::string s;
    for (const auto &[k, v] : g_handles) s += "  " + k + " x" + std::to_string(v);
    if (!s.empty()) LOG("[shaders] textures and images named by a register:%s\n", s.substr(0, 520).c_str());
    for (const auto &[k, v] : g_places) {
        std::string list;
        for (unsigned at : v) { char b[12]; std::snprintf(b, sizeof b, " %x", at); list += b; }
        if (!list.empty()) LOG("[shaders] places in %s:%s\n", k.c_str(), list.substr(0, 480).c_str());
    }
    std::vector<std::pair<unsigned, std::string>> why;
    for (const auto &[r, n] : g_reasons) why.push_back({n, r});
    std::sort(why.rbegin(), why.rend());
    for (size_t i = 0; i < why.size() && i < 40; i++) LOG("[shaders] not translated, %u times: %s\n", why[i].first, why[i].second.c_str());
}
}  // namespace nx
