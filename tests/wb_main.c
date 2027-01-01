/* write-behind (kernel/io.c) on this computer: writes of random sizes at random offsets to two
 * files through the queue, reads between them after wb_wait, a drain at the end; the files must
 * equal a model written in place */
#include <fcntl.h>
int main(void)
{
    char p1[] = "/tmp/sw2wb1XXXXXX", p2[] = "/tmp/sw2wb2XXXXXX";
    int f[2] = {mkstemp(p1), mkstemp(p2)};
    const char *host[2] = {p1, p2};
    static uint8_t model[2][4 << 20];
    unsigned seed = 1, fails = 0;
    for (int i = 0; i < 3000; i++) {
        const int w = (seed = seed * 1103515245u + 12345u) >> 31 & 1;
        const uint32_t len = 4096 + (seed = seed * 1103515245u + 12345u) % (600 << 10);
        const uint64_t off = (seed = seed * 1103515245u + 12345u) % ((4 << 20) - len);
        uint8_t *src = malloc(len);
        for (uint32_t j = 0; j < len; j++) src[j] = (uint8_t)(i + j * 7);
        memcpy(model[w] + off, src, len);
        /* as NtWriteFile: copy, queue */
        uint8_t *buf = malloc(len); memcpy(buf, src, len);
        memset(src, 0xEE, len); free(src);     /* the guest's buffer reused at once */
        const int fd = dup(f[w]);
        pthread_mutex_lock(&g_wb.mu);
        if (!g_wb.started) { pthread_t t; pthread_create(&t, NULL, wb_thread, NULL); pthread_detach(t);
                             __atomic_store_n(&g_wb.started, true, __ATOMIC_RELEASE); }
        while (g_wb.n == WB_JOBS || g_wb.bytes + len > WB_MAX) pthread_cond_wait(&g_wb.done_cv, &g_wb.mu);
        g_wb.q[(g_wb.head + g_wb.n++) % WB_JOBS] = (WbJob){fd, off, buf, len, wb_hash(host[w])};
        g_wb.bytes += len;
        pthread_cond_signal(&g_wb.cv);
        pthread_mutex_unlock(&g_wb.mu);
        if (i % 37 == 0) {     /* a read of the other file, as NtReadFile: after its writes */
            const int r = !w;
            wb_wait(host[r]);
            uint8_t chk[4096]; const uint64_t o = (uint64_t)(i * 4093) % ((4 << 20) - 4096);
            memset(chk, 0, sizeof chk);
            pread(f[r], chk, 4096, (off_t)o);
            fails += memcmp(chk, model[r] + o, 4096) != 0;
        }
    }
    nc_io_write_drain();
    for (int w = 0; w < 2; w++) {
        static uint8_t got[4 << 20]; memset(got, 0, sizeof got);
        pread(f[w], got, sizeof got, 0);
        fails += memcmp(got, model[w], sizeof got) != 0;
        unlink(host[w]);
    }
    printf("write-behind: %llu jobs, %llu MB, %llu errors, %u mismatches: %s\n", (unsigned long long)g_wb.jobs,
           (unsigned long long)(g_wb.total >> 20), (unsigned long long)g_wb.errors, fails, fails ? "FAILED" : "passed");
    return fails != 0;
}
