// The runtime around the translated code. The kernel objects, threads, message passing and most small services are LASRecomp's
// (MIT, reference/LASRecomp/runtime), compiled unchanged; this is what FC 26 needs differently: any number of large modules, a
// memory manager that works on ranges, thread-local descriptors, and a start-up that says how far it got.
#pragma once
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <string_view>

#include "module_loader.hpp"
#include "rt_modules.h"

extern "C" {
#include "hle.h"
#include "kernel.h"
const char *hle_name_at(uint64_t pc);
}

namespace nx {

// ---- memory.cpp: the guest's address space above the modules. Ranges the guest has not mapped cannot be accessed.
void memory_init();
bool memory_svc(Cpu *c, uint32_t number);  // false: not a memory call
uint64_t memory_after(uint64_t addr);  // how many bytes from there on are mapped
uint64_t memory_reserve(uint64_t size);                          // addresses without memory, for virtual graphics memory
void memory_release(uint64_t addr, uint64_t size);
bool memory_alias(uint64_t to, uint64_t from, uint64_t size);    // addresses in such a range stand for guest memory; from = 0: none again
struct AliasPiece { uint64_t at, size, real; };
constexpr uint64_t kLowest = 0x1000000000;  // no address below it stands for anything of the program's
std::vector<AliasPiece> memory_pieces();                          // all such ranges that stand for memory
uint64_t memory_changes();                                       // another number whenever those have changed
uint64_t memory_real(uint64_t addr, uint64_t *run);              // the guest memory behind an address of the graphics processor, or 0
void memory_copy(uint64_t to, uint64_t from, uint64_t size);     // between such addresses
void memory_add(uint64_t addr, uint64_t size, uint32_t type, uint32_t perm);
struct ProcessInfo {
    uint64_t title_id = 0, system_resource = 0, stack = 0x100000;
    int priority = 44;
};
extern ProcessInfo g_process;

// ---- system.cpp: system calls newer than LASRecomp's game, and the service manager's own message format
bool system_svc(Cpu *c, uint32_t number);  // false: not one of these

// ---- dispatch.cpp
// Address the guest can call to reach `fn`. Null: a call stops the program and names the function.
uint64_t host_function(std::string_view name, HostFn fn);
std::string describe(uint64_t guest_address);  // "sdk!nn::...+0x10" as far as it is known
[[noreturn]] void jump_back(Cpu *c, const char *name);  // longjmp
void look_back(int argument, const char *what);  // notes who passed this argument, for tests/game/find_fault.py
std::string host_place(uint64_t pc);  // translated function around a host address; empty: none
void print_host_calls(const char *tag);  // the last host functions that this thread called
void print_calls();  // host functions and system calls used so far
[[noreturn]] void stop(int status);  // report and end the process, whatever the other threads do

// ---- tls.cpp: thread-local variables of modules that the game loads itself
void tls_link(const LinkReport &report);
struct TlsImage { uint64_t init = 0, init_size = 0, size = 0, align = 1; };
void tls_image(std::string_view module, TlsImage image);

// ---- watch.cpp: what the program does over time, and what it is busy with at the end
void watch_begin(uint64_t tick);  // seconds between two [time] lines; 0: ten
void watch_thread();                                                      // the calling thread is one of the program's
void watch_message(const char *to, uint32_t command, uint32_t result);    // a service has answered
void watch_look();                                                        // looks at all threads for a few seconds
void watch_report();

// ---- controller.cpp
bool controller_presses(const char *text);  // false: not understood

// ---- start.cpp
void run_initialisers(Cpu *c, const Module &m);

// ---- services/modules.cpp
uint64_t module_function(std::string_view name);  // the host's version of an nn::ro function, or 0

extern Loader g_loader;

}  // namespace nx
