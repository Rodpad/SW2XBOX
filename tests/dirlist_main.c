/* Folder listings: Super Monkey Ball Deluxe's stage folder has more files than the 2048 the listing
 * once had room for, and the stages past them were reported missing. */
static uint8_t *g_dir;
static uint32_t g_off[6000], g_size;

static void w16(uint8_t *p, unsigned v) { p[0] = v, p[1] = v >> 8; }

static unsigned place(unsigned lo, unsigned hi, bool chain)     /* the subtree's root, as an offset in dwords */
{
    if (lo >= hi) {
        return 0;
    }
    const unsigned mid = chain ? hi - 1 : (lo + hi) / 2;        /* chain: left children only */
    w16(g_dir + g_off[mid], place(lo, mid, chain));
    w16(g_dir + g_off[mid] + 2, place(mid + 1, hi, chain));
    return g_off[mid] / 4;
}

/* n files s0000.lz... in a new image; the root entry first, as on a disc */
static int image(unsigned n, bool chain)
{
    char path[] = "/tmp/dirlist.XXXXXX";
    const int fd = mkstemp(path);
    unlink(path);
    g_size = (n * 24 + 2047) & ~2047u;
    g_dir = malloc(g_size);
    memset(g_dir, 0xFF, g_size);
    const unsigned root = chain ? n - 1 : n / 2;
    for (unsigned i = 0; i < n; i++) {
        g_off[i] = (i == root ? 0 : i == 0 ? root : i) * 24;
        uint8_t *e = g_dir + g_off[i];
        char name[16];
        snprintf(name, sizeof(name), "s%04u.lz", i);
        memset(e, 0, 24);
        e[4] = 100;
        e[8] = i, e[9] = i >> 8;
        e[13] = 8;
        memcpy(e + 14, name, 8);
    }
    place(0, n, chain);
    uint8_t vd[2048] = {0};
    memcpy(vd, k_magic, 20);
    memcpy(vd + 0x7EC, k_magic, 20);
    vd[20] = 40;
    memcpy(vd + 24, &g_size, 4);
    pwrite(fd, vd, sizeof(vd), 32 * 2048);
    pwrite(fd, g_dir, g_size, 40 * 2048);
    return fd;
}

int main(void)
{
    unsigned bad = 0;
    for (int chain = 0; chain < 2; chain++) {
        const unsigned n = chain ? 2600 : 5000;
        NcDisc d;
        bad += !nc_disc_open(&d, image(n, chain));
        NcKernel k = {&d};
        NcFile f = {.kind = F_DISC, .disc = {d.root_sector, d.root_size, 0x10}};
        DirList l = {0};
        list_dir(&k, &f, &l);
        bad += l.fail || l.n != n;
        for (unsigned i = 0; i < l.n; i++) {
            char name[16];
            snprintf(name, sizeof(name), "s%04u.lz", i);
            bad += strcmp(l.e[i].name, name) || l.e[i].size != i || l.e[i].dir;
        }
        NcDiscFile at;
        char last[16];
        snprintf(last, sizeof(last), "S%04u.LZ", chain ? 0 : n - 1);
        bad += !nc_disc_find(&d, last, &at) || at.size != (chain ? 0 : n - 1);
        bad += nc_disc_find(&d, "s9999.lz", &at);
        free(l.e);
        w16(g_dir + 2, chain ? 6 : 0);          /* an entry that leads back to one above it */
        w16(g_dir + g_off[0], g_off[n / 2] / 4 ? g_off[n / 2] / 4 : 6);
        w16(g_dir + g_off[n / 2], g_off[0] / 4);
        w16(g_dir, g_off[0] / 4);
        l = (DirList){0};
        bad += nc_disc_dir_walk(g_dir, g_size, disc_entry, &l);
        free(l.e);
        free(g_dir);
        nc_disc_close(&d);
    }
    char dir[] = "/tmp/dirlist.XXXXXX", p[64];
    mkdtemp(dir);
    for (unsigned i = 0; i < 2500; i++) {
        snprintf(p, sizeof(p), "%s/f%u", dir, i);
        close(open(p, O_CREAT | O_WRONLY, 0600));
    }
    NcFile h = {.kind = F_HOST};
    snprintf(h.host, sizeof(h.host), "%s", dir);
    DirList l = {0};
    list_dir(NULL, &h, &l);
    bad += l.fail || l.n != 2500;
    for (unsigned i = 0; i < l.n; i++) {
        snprintf(p, sizeof(p), "%s/%s", dir, l.e[i].name);
        unlink(p);
    }
    rmdir(dir);
    free(l.e);
    printf("folder listings: %s\n", bad ? "FAILED" : "passed");
    return bad != 0;
}
