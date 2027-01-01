#define GUEST 1
#include "ldwork.h"
// parameters at 0x8000: seed, n, base, npages, flags; result to 0x8020
void entry(void) __attribute__((section(".text.entry"), naked));
static void run(void) __attribute__((noinline, used));
void entry(void) {
  __asm__("call run\n hlt\n");
}
static void run(void) {
  volatile u32* p = (volatile u32*)0x8000;
  p[8] = work(p[0], p[1], p[2], p[3], p[4]);
}
