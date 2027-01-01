// The workload, built twice: for the guest (32-bit x86, run through the JIT) and for the model
// (the harness's own build, memory through LD*/ST* functions on a flat image).
typedef unsigned int u32;
typedef unsigned short u16;
typedef unsigned char u8;

#ifdef GUEST
#define LD8(a) (*(volatile u8*)(a))
#define LD16(a) (*(volatile u16*)(a))
#define LD32(a) (*(volatile u32*)(a))
#define ST8(a, v) (*(volatile u8*)(a) = (u8)(v))
#define ST16(a, v) (*(volatile u16*)(a) = (u16)(v))
#define ST32(a, v) (*(volatile u32*)(a) = (u32)(v))
#define SYS() __asm__ volatile(".byte 0x0f, 0x0b" ::: "memory")
#define CPUID() do { u32 a_ = 0, b_, c_, d_; __asm__ volatile("cpuid" : "+a"(a_), "=b"(b_), "=c"(c_), "=d"(d_)); (void)b_; (void)c_; (void)d_; } while (0)
#else
u8 LD8(u32 a); u16 LD16(u32 a); u32 LD32(u32 a);
void ST8(u32 a, u32 v); void ST16(u32 a, u32 v); void ST32(u32 a, u32 v);
#define SYS() ((void)0)
#define CPUID() ((void)0)
#endif

#define SLOWPAGE 0x00070000u

static inline u32 rnd(u32* s) { *s = *s * 1664525u + 1013904223u; return *s >> 8; }

#include "ldwork_body.inc"
