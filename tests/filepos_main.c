/* The file position (kernel/io.c file_advance): Burnout 2's loader, which reads 128 KiB at the
 * position it got from SetFilePointer and then steps it by what was read, gets every piece of the
 * file once on an overlapped handle; a synchronous handle's position follows its reads. */
int main(void)
{
    unsigned bad = 0;
    NcVm vm; NcKernel k = {&vm};
    const uint64_t size = 4820992, step = 0x20000;
    NcFile f = {.async = true};
    uint64_t want = 0;
    while (f.pos < size) {
        bad += f.pos != want;
        const uint64_t n = size - f.pos < step ? size - f.pos : step;
        g_mem[0] = (uint32_t)f.pos, g_mem[1] = 0;
        file_advance(&k, &f, 4, f.pos + n);     /* the read */
        f.pos += n;                             /* SetFilePointer(n, FILE_CURRENT) */
        want += n;
    }
    bad += want != size;
    f.pos = 100;
    file_advance(&k, &f, 0, 200);               /* no offset: at the position */
    bad += f.pos != 200;
    g_mem[0] = 0xFFFFFFFEu, g_mem[1] = 0xFFFFFFFFu;
    file_advance(&k, &f, 4, 300);               /* FILE_USE_FILE_POINTER_POSITION */
    bad += f.pos != 300;
    NcFile s = {.async = false};
    g_mem[0] = 0, g_mem[1] = 0;
    file_advance(&k, &s, 4, 0x1000);
    bad += s.pos != 0x1000;
    printf("file position: %s\n", bad ? "FAILED" : "passed");
    return bad != 0;
}
