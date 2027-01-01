/* A stand-in for the game around its real main loop (smbd_test.py): 32-bit, no library. */
typedef unsigned u32;
#define M32(a) (*(volatile u32 *)(a))
#define N 220
typedef struct { float m[12]; } Mtx;
typedef struct { u32 frame, kind, obj, step; float m[12]; } Out;   /* kind 1: a stepped frame's draw */
volatile u32 g_step, g_frame, g_nout, g_swaps, g_steps_wanted = 40, g_slow, g_flags_seen, g_ptd[16], g_allocs, g_fail_allocs, g_nested, g_blocks;
Out g_out[60000];
static Mtx cur __attribute__((aligned(16)));
static unsigned char buf[2048 * 128 + 800 * 80] __attribute__((aligned(4096)));
static float si(float x) { float r; __asm__("fsin" : "=t"(r) : "0"(x)); return r; }
static float co(float x) { float r; __asm__("fcos" : "=t"(r) : "0"(x)); return r; }
static int visible(u32 i, u32 s) { return i < 20 || (i * 7 + s / 3) % 11 != 0; }
static void model(u32 i, u32 s, Mtx *o)
{
    const float a = (i % 5 == 4 ? 2.1f : 0.03f * (float)(i % 5)) * (float)s, v = 0.1f * (float)(i % 7);
    const float k = i % 3 ? 1.0f : 3.0f;
    const float r[12] = {k * co(a), -k * si(a), 0, (float)(i % 20) * 1.5f + v * (float)s, k * si(a), k * co(a), 0, (float)(i / 20) * 3.0f,
                         0, 0, k, -30.0f - 0.3f * (float)s};
    for (int j = 0; j < 12; j++) o->m[j] = r[j];
}
u32 load(const Mtx *m, u32 id, u32 key);         /* as the game calls it, key in ebx, esi and edi; returns edx */
__asm__(".text\nload: pushl %ebx\n pushl %esi\n pushl %edi\n movl 16(%esp), %ecx\n movl 20(%esp), %eax\n"
        "movl 24(%esp), %edi\n movl %edi, %esi\n movl %edi, %ebx\n pushl %eax\n pushl %ecx\n movl $0x1234, %edx\n"
        "movl $0x31660, %eax\n call *%eax\n addl $8, %esp\n cmpl %edi, %ebx\n jne 1f\n cmpl %edi, %esi\n jne 1f\n"
        "movl %edx, %eax\n popl %edi\n popl %esi\n popl %ebx\n ret\n 1: ud2");
void render(void)
{
    const u32 stepped = !(M32(0x892114) & 2);
    g_flags_seen |= 1u << stepped;
    g_ptd[5] = g_ptd[5] * 5 + 1;        /* drawing takes random numbers */
    for (u32 i = 0; i < N; i++) {
        if (!visible(i, g_step)) continue;
        model(i, g_step, &cur);
        if (load(&cur, (i % 10) * 3, i < 100 ? 0x1000 + i * 64 : 0x9000) != 0x1234) __builtin_trap();   /* from 100 on: one key for all */
        Out *o = &g_out[g_nout++];
        o->frame = g_frame; o->kind = stepped; o->obj = i; o->step = g_step;
        for (int j = 0; j < 12; j++) o->m[j] = ((volatile float *)0x6DE550)[(i % 10) * 12 + j];
    }
}
/* the 2D overlay (0x6A1E0): every frame must draw the step's own sprites, whatever the last drawing left in the list */
volatile u32 g_overlays, g_bad_overlays, g_windows;
#define QN M32(0x71B2F8)
#define Q(i, j) M32(0x7094A0 + (i) * 80 + (j) * 4)
static u32 count(u32 s) { return s % 7 == 3 ? 0 : s % 7 == 5 ? 800 : 30 + s % 11; }
void overlay(void)
{
    u32 ok = QN == (g_step ? count(g_step) : 0);     /* (nothing before the first step) */
    for (u32 i = 0; i < QN; i++) for (u32 j = 0; j < 20; j++) ok &= Q(i, j) == g_step * 100000 + i * 20 + j;
    g_overlays++; g_bad_overlays += !ok;
    QN = 0; for (u32 i = 0; i < 5; i++) for (u32 j = 0; j < 20; j++) Q(i, j) = 0xDEAD; /* its second half fills the list again */
    QN = 5; M32(0x72860C)++; M32(0x728614)--; M32(0x728618)++; M32(0x6D010C)++;
    ((void (*)(void))0x73470)();
}
void window(void *w) { (void)w; g_windows++; }
void clearq(void) { QN = 0; }
void sim(void) { g_step++; QN = count(g_step); for (u32 i = 0; i < QN; i++) for (u32 j = 0; j < 20; j++) Q(i, j) = g_step * 100000 + i * 20 + j; if (g_step >= g_steps_wanted) M32(0x6C92F8) |= 0x200000; }
void swap(u32 flags) { (void)flags; g_frame++; g_swaps++; M32(0x6E88C8) += g_slow ? g_slow : 1; }
void __attribute__((stdcall)) swap_std(u32 f) { swap(f); }
u32 vbl(void) { if (g_nested) M32(0x6E88C8)++; return M32(0x6E88C8); }
void block(void) { g_blocks++; M32(0x6E88C8)++; }       /* BlockUntilVerticalBlank: an idle thread (the movie decoder) has the CPU */
void begin(void) { M32(0x6DD798) = M32(0x6E88C8); }
u32 *ptd(void) { return (u32 *)g_ptd; }
void *__attribute__((stdcall)) alloc(u32 n) { g_allocs++; return g_allocs <= g_fail_allocs || n > sizeof buf ? 0 : buf; }
void endf(void) { ((void (*)(void))0x2A640)(); }
