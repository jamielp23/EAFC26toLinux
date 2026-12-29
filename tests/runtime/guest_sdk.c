// A stand-in for Nintendo's SDK, written for this test: an entry point of the same name, and the system calls the test uses.
typedef unsigned long long u64;
typedef unsigned u32;
#define EXPORT __attribute__((visibility("default")))

#define SVC(n) register u64 x0 __asm__("x0") = a, x1 __asm__("x1") = b, x2 __asm__("x2") = c, x3 __asm__("x3") = d, x4 __asm__("x4") = e, x5 __asm__("x5") = f; \
    __asm__ volatile("svc " #n : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3), "+r"(x4), "+r"(x5) :: "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", \
                     "x16", "x17", "x18", "memory", "cc"); if (out) out[0] = x1, out[1] = x2; return x0;
#define CALL(name, n) EXPORT u64 name(u64 a, u64 b, u64 c, u64 d, u64 e, u64 f, u64 *out) { SVC(n) }
CALL(svc_set_heap, 0x01) CALL(svc_permission, 0x02) CALL(svc_map, 0x04) CALL(svc_unmap, 0x05) CALL(svc_query, 0x06)
CALL(svc_map_shared, 0x13) CALL(svc_unmap_shared, 0x14)
CALL(svc_create_thread, 0x08) CALL(svc_start_thread, 0x09) CALL(svc_exit_thread, 0x0A) CALL(svc_sleep, 0x0B)
CALL(svc_signal, 0x11) CALL(svc_wait, 0x18) CALL(svc_lock, 0x1A) CALL(svc_unlock, 0x1B) CALL(svc_wait_key, 0x1C) CALL(svc_signal_key, 0x1D)
CALL(svc_close, 0x16) CALL(svc_reset, 0x17) CALL(svc_connect, 0x1F) CALL(svc_request, 0x21) CALL(svc_break, 0x26) CALL(svc_print, 0x27) CALL(svc_info, 0x29)
CALL(svc_map_physical, 0x2C) CALL(svc_unmap_physical, 0x2D) CALL(svc_event, 0x45) CALL(svc_exit, 0x07) CALL(svc_request_async, 0x23) CALL(svc_preemption, 0x36)
EXPORT u64 thread_region(void) { u64 v; __asm__("mrs %0, tpidrro_el0" : "=r"(v)); return v; }
EXPORT void set_tpidr(u64 v) { __asm__("msr tpidr_el0, %0" :: "r"(v)); }

EXPORT volatile int sdk_ready;
__attribute__((constructor)) static void ctor(void) { sdk_ready += 7; }
EXPORT void __nnmusl_init_dso(u64 a, u64 b) { sdk_ready += 100; }

// setjmp and longjmp as C libraries have them on this processor; the first ends with ret, the second with a jump
__asm__(".text\n.globl setjmp\n.type setjmp, %function\nsetjmp:\n"
        "stp x19, x20, [x0]\nstp x21, x22, [x0, #16]\nstp x23, x24, [x0, #32]\nstp x25, x26, [x0, #48]\nstp x27, x28, [x0, #64]\nstp x29, x30, [x0, #80]\n"
        "mov x2, sp\nstr x2, [x0, #104]\nstp d8, d9, [x0, #112]\nstp d10, d11, [x0, #128]\nstp d12, d13, [x0, #144]\nstp d14, d15, [x0, #160]\nmov w0, #0\nret\n.size setjmp, .-setjmp\n"
        ".globl longjmp\n.type longjmp, %function\nlongjmp:\n"
        "ldp x19, x20, [x0]\nldp x21, x22, [x0, #16]\nldp x23, x24, [x0, #32]\nldp x25, x26, [x0, #48]\nldp x27, x28, [x0, #64]\nldp x29, x30, [x0, #80]\n"
        "ldr x2, [x0, #104]\nmov sp, x2\nldp d8, d9, [x0, #112]\nldp d10, d11, [x0, #128]\nldp d12, d13, [x0, #144]\nldp d14, d15, [x0, #160]\n"
        "cmp w1, #0\ncsinc w0, w1, wzr, ne\nbr x30\n.size longjmp, .-longjmp\n");

// Stand-ins for functions that the runtime watches or replaces
EXPORT u32 open_file(u64 *out, const char *path, int mode) __asm__("_ZN2nn2fs8OpenFileEPNS0_10FileHandleEPKci");
u32 open_file(u64 *out, const char *path, int mode) { return path[0] == 'r' && mode == 1 ? (*out = 77, 0) : 0x202; }
EXPORT u32 initialize_graphics(void *memory, u64 size) __asm__("_ZN2nv18InitializeGraphicsEPvm");
u32 initialize_graphics(void *memory, u64 size) { return *(volatile u32 *)0; }

extern void nnMain(u64 test);
EXPORT void nn_start(u64 thread, u64 args, void (*first)(void), void (*second)(void), void (*third)(void)) __asm__("_ZN2nn4init5StartEmmPFvvES2_S2_");
void nn_start(u64 thread, u64 args, void (*first)(void), void (*second)(void), void (*third)(void)) {
    first();
    second();
    nnMain(args);
    svc_exit(0, 0, 0, 0, 0, 0, 0);
}
