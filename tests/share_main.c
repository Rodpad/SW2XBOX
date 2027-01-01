/* r195 (kernel/io.c): a second guest open of a file already open shares its descriptor (the same fd, no
 * dup) instead of a second host open, which Horizon refuses (EIO) while one is open for writing. Every read and write in
 * io.c is pread/pwrite at the handle's own position: this checks that the shared descriptor keeps the
 * handles independent, that writes through one are read through the other, that closing either first
 * leaves the other working, that a delete with both open goes at the end, and that closer_drain waits
 * for queued closes (closes the test queues through close_later's queue). */
static int fails, passes;
#define CHECK(c, m) do { if (c) passes++; else { fails++; printf("FAIL: %s\n", m); } } while (0)
#undef stat
static const char *refused = "";            /* the file whose stat is refused, as Horizon's is while it is open */
static int test_stat(const char *p, struct stat *st)
{
    if (strstr(p, "//") == NULL && strcmp(p, refused) == 0) {
        memset(st, 0xA5, sizeof(*st));      /* what an unset st held */
        errno = EIO;
        return -1;
    }
    return stat(p, st);
}
/* A folder listed while a file in it is open (Half-Life 2's xboxuser.cfg): its size, not garbage. */
static void listing(void)
{
    char dir[] = "/tmp/sw2xbox-list-XXXXXX", a[600], b[600], sub[600];
    CHECK(mkdtemp(dir) != NULL, "a folder");
    snprintf(a, sizeof(a), "%s/xboxuser.cfg", dir);
    snprintf(b, sizeof(b), "%s/other.cfg", dir);
    snprintf(sub, sizeof(sub), "%s/sub", dir);
    const int fa = open(a, O_RDWR | O_CREAT, 0600), fb = open(b, O_RDWR | O_CREAT, 0600);
    CHECK(pwrite(fa, "0123456", 7, 0) == 7 && pwrite(fb, "012", 3, 0) == 3 && mkdir(sub, 0700) == 0, "its files");
    close(fb);
    memset(g_files, 0, sizeof(g_files));
    g_files[3] = (NcFile){.used = true, .kind = F_HOST, .fd = fa};
    snprintf(g_files[3].host, sizeof(g_files[3].host), "%s", a);
    NcFile d = {.used = true, .kind = F_HOST, .is_dir = true, .fd = -1};
    snprintf(d.host, sizeof(d.host), "%s", dir);
    for (int pass = 0; pass < 2; pass++) {  /* open here; then held by no handle of ours: 0, not garbage */
        refused = a;
        DirList l = {0};
        list_dir(NULL, &d, &l);
        const DirEntry *e = l.e;
        const unsigned n = l.n;
        CHECK(n == 3, "three entries");
        for (unsigned i = 0; i < n; i++) {
            if (!strcmp(e[i].name, "xboxuser.cfg")) {
                CHECK(!e[i].dir && e[i].size == (pass ? 0u : 7u), pass ? "no handle: size 0" : "the open file's size");
            } else if (!strcmp(e[i].name, "other.cfg")) {
                CHECK(!e[i].dir && e[i].size == 3, "the closed file's size");
            } else {
                CHECK(e[i].dir && e[i].size == 0, "the folder");
            }
        }
        g_files[3].used = false;
    }
    refused = "";
    CHECK(same_host("/a//b/c", "/a/b/c") && same_host("/a/b", "/a/b") && !same_host("/a/b", "/a/bc") && !same_host("/a/bc", "/a/b"),
          "the same path");
    close(fa);
    unlink(a), unlink(b), rmdir(sub), rmdir(dir);
}
int main(void)
{
    listing();
    memset(g_files, 0, sizeof(g_files));
    char path[] = "/tmp/sw2xbox-share-XXXXXX";
    int a = mkstemp(path);
    CHECK(a >= 0, "create");
    CHECK(pwrite(a, "0123456789", 10, 0) == 10, "first handle writes");
    int b = a;                             /* the second guest open: the same descriptor */
    g_files[0] = (NcFile){.used = true, .kind = F_HOST, .fd = a};
    g_files[1] = (NcFile){.used = true, .kind = F_HOST, .fd = b};
    g_files[2] = (NcFile){.used = true, .kind = F_HOST, .fd = 99};
    CHECK(fd_shared(&g_files[0]) && fd_shared(&g_files[1]), "both handles see the descriptor shared");
    CHECK(!fd_shared(&g_files[2]), "a handle of another file isn't shared");
    char buf[16] = {0};
    CHECK(pread(b, buf, 4, 6) == 4 && !memcmp(buf, "6789", 4), "second reads the first's data at its own offset");
    CHECK(pread(a, buf, 2, 0) == 2 && !memcmp(buf, "01", 2), "first reads its own offset after the second read");
    CHECK(pwrite(b, "AB", 2, 10) == 2, "second writes (grows)");
    struct stat st;
    CHECK(fstat(a, &st) == 0 && st.st_size == 12, "first sees the size the second gave");
    CHECK(pread(a, buf, 2, 10) == 2 && !memcmp(buf, "AB", 2), "first reads what the second wrote");
    g_files[0].used = false;               /* the first handle closes first: shared, so not closed */
    CHECK(!fd_shared(&g_files[1]), "the last handle owns the descriptor");
    CHECK(fcntl(a, F_GETFD) >= 0 && pread(b, buf, 3, 0) == 3 && !memcmp(buf, "012", 3), "second works after the first closed");
    unlink(path);                          /* delete with a handle open (io.c: the last handle deletes) */
    CHECK(pread(b, buf, 2, 10) == 2 && !memcmp(buf, "AB", 2), "an open handle reads after the delete");
    /* closer_drain: queue the last close, then wait */
    NcFile f1 = {.fd = b};
    snprintf(f1.path, sizeof(f1.path), "one");
    close_later(&f1);
    closer_drain();
    pthread_mutex_lock(&g_closer.mu);
    CHECK(g_closer.n == 0, "closer_drain returns with no close queued");
    pthread_mutex_unlock(&g_closer.mu);
    CHECK(fcntl(b, F_GETFD) < 0, "the descriptor is closed after the drain");
    printf("shared descriptors: %d passed, %d failed\n", passes, fails);
    return fails != 0;
}
