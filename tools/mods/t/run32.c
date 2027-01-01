/* run32 IMAGE OUT ENTRY: the image at 0x10000, a far call to ENTRY in a 32-bit segment, the image back. */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#include <signal.h>
#include <unistd.h>
#include <fcntl.h>
#include <architecture/i386/table.h>
#include <i386/user_ldt.h>
static struct { uint32_t o; uint16_t s; } g;
static uint64_t keep_sp;
static char **args;      /* (the 32-bit code leaves r8-r15 as it likes) */
static void on(int n, siginfo_t *i, void *u)
{
    ucontext_t *c = u;
    const uint32_t *sp = (void *)(uintptr_t)(uint32_t)c->uc_mcontext->__ss.__rsp;
    fprintf(stderr, "signal %d at %llx (address %p) eax %llx ecx %llx esp %p:", n, c->uc_mcontext->__ss.__rip, i->si_addr,
            c->uc_mcontext->__ss.__rax, c->uc_mcontext->__ss.__rcx, sp);
    for (int k = 0; k < 12 && (uintptr_t)sp < 0x2100000 && (uintptr_t)sp >= 0x2000000; k++) fprintf(stderr, " %x", sp[k]);
    fprintf(stderr, "\n");
    _exit(2);
}
int main(int c, char **v)
{
    static char alt[65536];
    stack_t ss = {.ss_sp = alt, .ss_size = sizeof alt};
    struct sigaction sa = {.sa_sigaction = on, .sa_flags = SA_SIGINFO | SA_ONSTACK};
    sigaltstack(&ss, 0);
    for (int n = SIGILL; n <= SIGALRM; n++) if (n != SIGKILL) sigaction(n, &sa, 0);
    args = v;
    alarm(5);
    union ldt_entry e;
    memset(&e, 0, sizeof e);
    e.code.limit00 = 0xffff; e.code.limit16 = 0xf; e.code.type = DESC_CODE_READ; e.code.dpl = 3;
    e.code.present = 1; e.code.opsz = DESC_CODE_32B; e.code.granular = DESC_GRAN_PAGE;
    const int s = i386_set_ldt(5, &e, 1);
    uint8_t *m = mmap((void *)0x10000, 0x1000000, 7, MAP_FIXED | MAP_PRIVATE | MAP_ANON, -1, 0);
    uint8_t *st = mmap((void *)0x2000000, 0x100000, 3, MAP_FIXED | MAP_PRIVATE | MAP_ANON, -1, 0);
    if (s < 0 || m != (void *)0x10000 || st != (void *)0x2000000) { perror("setup"); return 1; }
    const int in = open(v[1], O_RDONLY), out = open(v[2], O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (read(in, m, 0x1000000) != 0x1000000) return 1;
    g.o = strtoul(v[3], 0, 16); g.s = s << 3 | 7;
    uint64_t sp = 0x20FFF00;
    void *ga = &g;
    __asm__ volatile("pushq %%rbp; movq %%rsp,%2; movq %1,%%rsp; lcall *(%0); movq %2,%%rsp; popq %%rbp"
                     : "+a"(ga), "+c"(sp) : "m"(keep_sp)
                     : "rbx", "rdx", "rsi", "rdi", "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15", "memory", "cc");
    _exit(write(3 + 1, (void *)0x10000, 0x1000000) == 0x1000000 ? 0 : 1);      /* out */
}
