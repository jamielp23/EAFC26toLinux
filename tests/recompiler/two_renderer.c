// The second module of the test in two_main.c.
#include <stdint.h>
typedef uint64_t u64;
#define EXPORT __attribute__((visibility("default"), noinline))
extern u64 main_note(u64);

static u64 scale(u64 v, u64 k) { return v * (k | 1) + 3; }
static u64 shift(u64 v, u64 k) { return v >> k | v << (63 - k); }
EXPORT u64 (*rend_proc_scale)(u64, u64) = scale;
EXPORT u64 (*rend_proc_shift)(u64, u64) = shift;
EXPORT const u64 rend_constants[4] = {3, 0x123456789ull, 77, ~0ull};
EXPORT u64 rend_submit(const u64 *list, u64 n, u64 (*done)(u64)) {
    u64 h = 0;
    for (u64 i = 0; i < n; i++) {
        switch (list[i] % 21) {
        case 0: h += list[i]; break;          case 1: h ^= list[i] << 3; break;      case 2: h = main_note(h); break;
        case 3: h -= list[i] >> 9; break;     case 4: h = h * 31 + 7; break;         case 5: h = done(h); break;
        case 6: h |= 0x1010; break;           case 7: h = ~h; break;                 case 8: h = scale(h, i); break;
        case 9: h ^= h >> 17; break;          case 10: h += 0x7777; break;           case 11: h = shift(h, i); break;
        case 12: h &= ~0xF0ull; break;        case 13: h += i * list[i]; break;      case 14: h ^= 0xDEAD; break;
        case 15: h = main_note(h ^ i); break; case 16: h = h / 3; break;             case 17: h = h % 1000003 + list[i]; break;
        case 18: h += h << 9; break;          case 19: h ^= list[i] * 5; break;      default: h = done(h + 1); break;
        }
    }
    return done(h);
}
