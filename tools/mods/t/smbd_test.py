"""smbd_test.py XBE MOD.TXT: runs the mod's code in the game's real main loop (0x14F00) on a Mac, under Rosetta
(32-bit code through an LDT segment), with everything the loop calls replaced by t/smbd_game.c. Checks each
matrix drawn against the steps it should be between."""
import os, re, struct, subprocess, sys, math
here = os.path.dirname(os.path.abspath(__file__)); work = os.environ.get('TMPDIR', '/tmp') + '/smbdt'; os.makedirs(work, exist_ok=True)
d = open(sys.argv[1], 'rb').read(); u = lambda o: struct.unpack_from('<I', d, o)[0]
LO, SIZE, EXTRA = 0x10000, 0x1000000, 0xB00000
img = bytearray(SIZE)
def put(va, b): img[va - LO:va - LO + len(b)] = b
def get(va, n): return bytes(img[va - LO:va - LO + n])
put(LO, d[:0x1000])
for i in range(u(0x11C)):
    _, va, _, raw, n = struct.unpack_from('<5I', d, u(0x120) - LO + i * 0x38); put(va, d[raw:raw + n])
for l in open(sys.argv[2]):
    m = re.match(r'0x(\w+): (.*) -> (.*)', l)
    if m:
        va = int(m[1], 16); assert get(va, len(bytes.fromhex(m[2]))) == bytes.fromhex(m[2]), l; put(va, bytes.fromhex(m[3]))
o = work + '/g.o'
subprocess.run(['clang', '-target', 'i386-unknown-linux-gnu', '-ffreestanding', '-fno-pic', '-fno-builtin', '-O1', '-msse2', '-mstackrealign', '-c', here + '/smbd_game.c', '-o', o], check=True)
e = open(o, 'rb').read(); shoff, = struct.unpack_from('<I', e, 0x20); nsh, _ = struct.unpack_from('<HH', e, 0x30)
sh = [list(struct.unpack_from('<10I', e, shoff + 40 * i)) for i in range(nsh)]; at = EXTRA; addr = {}
for i, s in enumerate(sh):
    if s[2] & 2:
        at = (at + max(s[8], 16) - 1) & -max(s[8], 16); addr[i] = at
        if s[1] != 8: put(at, e[s[4]:s[4] + s[5]])
        at += s[5]
symt = next(s for s in sh if s[1] == 2); strs = sh[symt[6]][4]; syms = []; S = {}
for k in range(symt[5] // 16):
    n, v, _, _, _, x = struct.unpack_from('<IIIBBH', e, symt[4] + 16 * k); a = addr.get(x, 0) + v; syms.append(a)
    S[e[strs + n:e.index(b'\0', strs + n)].decode()] = a
for s in sh:
    if s[1] == 9 and s[7] in addr:
        for k in range(s[5] // 8):
            off, inf = struct.unpack_from('<II', e, s[4] + 8 * k); p = addr[s[7]] + off; A, = struct.unpack('<i', get(p, 4)); v = syms[inf >> 8] + A
            assert inf & 255 in (1, 2, 4); put(p, struct.pack('<I', (v if inf & 255 == 1 else v - p) & 0xFFFFFFFF))
# the loop's calls: nothing, but for those the mod and the stand-in give
def jmp(va, to): put(va, b'\xE9' + struct.pack('<i', to - va - 5))
keep = {0x66E40, 0xE5990}
p = 0x14F00
while p < 0x15133:
    if img[p - LO] == 0xE8:
        t = p + 5 + struct.unpack('<i', get(p + 1, 4))[0]
        if 0x11000 <= t < 0x337000 and t not in keep: put(t, b'\xC3')
        p += 5 if 0x10000 < t < 0x337000 else 1
    else: p += 1
for va, n in ((0x66DC0, 'begin'), (0x14C30, 'render'), (0x168B0, 'sim'), (0x66E40, 'endf'), (0x320190, 'swap_std'), (0x36380, 'vbl'), (0x30F332, 'ptd'), (0x31D960, 'block'), (0x6A1E0, 'overlay'), (0x68730, 'clearq')): jmp(va, S[n])
for va in (0x66E00, 0x31030, 0x149B0, 0xBA870, 0x72350): put(va, b'\xC3')
put(0x3475A8, struct.pack('<I', S['alloc']))
put(0x6DD788, struct.pack('<I', 1))    # (0x2A720 sets it)
put(0x728604, b'\1'); put(0x728528, b'\1'); put(0x728528 + 0x1C, struct.pack('<I', S['window']))   # a text window
START = EXTRA - 0x100   # entry: call arg; lret
put(START, b'\x60\xB8' + struct.pack('<I', 0x14F00) + b'\xBE\x00\x00\x20\x00\xE8\x02\x00\x00\x00\x61\xCB\x56\xFF\xE0')   # (its caller's esi is on the stack)
put(START + 0x40, b'\x60\xB8' + struct.pack('<I', 0x2A640) + b'\xFF\xD0\x61\xCB')
run = work + '/run'
subprocess.run(['clang', '-arch', 'x86_64', '-O1', '-w', here + '/run32.c', '-o', run, '-Wl,-pagezero_size,0x1000', '-Wl,-image_base,0x20000000', '-Wl,-no_pie'], check=True, stderr=subprocess.DEVNULL)
def go(entry=START, movie=0, **kw):
    im = bytearray(img); im[0x756080 - LO] = im[0x756088 - LO] = movie
    for k, v in kw.items(): im[S[k] - LO:S[k] - LO + 4] = struct.pack('<I', v)
    open(work + '/i', 'wb').write(im); subprocess.run([run, work + '/i', work + '/o', hex(entry)], check=True)
    r = open(work + '/o', 'rb').read(); g = lambda n: struct.unpack_from('<I', r, S[n] - LO)[0]
    outs = [struct.unpack_from('<4I12f', r, S['g_out'] - LO + 64 * i) for i in range(g('g_nout'))]; return r, g, outs
def model(i, s):
    a = (2.1 if i % 5 == 4 else 0.03 * (i % 5)) * s; v = 0.1 * (i % 7); k = 1.0 if i % 3 else 3.0
    return [k * math.cos(a), -k * math.sin(a), 0, (i % 20) * 1.5 + v * s, k * math.sin(a), k * math.cos(a), 0, (i // 20) * 3.0, 0, 0, k, -30 - 0.3 * s]
vis = lambda i, s: i < 20 or (i * 7 + s // 3) % 11 != 0
def check(outs, name):
    n = {'half': 0, 'place': 0, 'as is, was hidden': 0, 'as is': 0, 'WRONG': 0}; same = [0, 0]
    for f, kind, i, s, *m in outs:
        c, q = model(i, s), model(i, s - 1); near = lambda a: max(abs(x - y) for x, y in zip(a, m)) < 2e-3
        if s < 2: continue
        half = [(x + y) / 2 for x, y in zip(c, q)]; place = [(x + y) / 2 if j % 4 == 3 else x for j, (x, y) in enumerate(zip(c, q))]
        if not kind: n['as is' if near(c) else 'WRONG'] += 1; continue
        if vis(i, s - 1):
            r = 'half' if near(half) else 'place' if near(place) else 'unblended' if near(c) else 'WRONG'
        else: r = 'as is, was hidden' if near(c) else 'WRONG'
        n[r] = n.get(r, 0) + 1
        if r == 'WRONG': same[i >= 100] += 1
    print(name, n, 'wrong with own keys %d, with one key %d' % tuple(same)); return n
r, g, outs = go()
print('steps %d swaps %d flags %x allocs %d stepped frames %d' % (g('g_step'), g('g_swaps'), g('g_flags_seen'), g('g_allocs'), len({o[0] for o in outs if o[1]})))
x = 0
for _ in range(g('g_step')): x = (x * 5 + 1) & 0xFFFFFFFF
n = check(outs, '120:'); seed = struct.unpack_from('<I', r, S['g_ptd'] + 20 - LO)[0]
assert seed == x and g('g_step') * 2 <= g('g_swaps') <= g('g_step') * 2 + 2 and g('g_flags_seen') == 3, 'the steps or the random numbers changed'
assert n['WRONG'] < 0.03 * n['half'], 'too many wrong matches'
w = lambda a: struct.unpack_from('<I', r, a - LO)[0]; k = g('g_step')
print('overlay: drawn %d times, wrong %d; windows moved %d times, counters %d %d %d %d' % (g('g_overlays'), g('g_bad_overlays'), g('g_windows'), w(0x72860C), 2**32 - w(0x728614), w(0x728618), w(0x6D010C)))
assert g('g_overlays') == g('g_swaps') and not g('g_bad_overlays') and g('g_windows') == w(0x72860C) == 2**32 - w(0x728614) == w(0x728618) == w(0x6D010C) == k, 'the overlay'
r, g, outs = go(g_slow=2); print('two vblanks a frame: steps %d swaps %d' % (g('g_step'), g('g_swaps'))); check(outs, '60:')
r, g, outs = go(g_fail_allocs=2); print('allocs', g('g_allocs')); check(outs, 'less memory:')
r, g, outs = go(g_fail_allocs=99); print('allocs', g('g_allocs')); check(outs, 'no memory:')
r, g, outs = go(START + 0x40, g_nested=1); print('another loop\'s frame: vblanks', struct.unpack_from('<I', r, 0x6E88C8 - LO)[0])
r, g, outs = go(movie=1); v = struct.unpack_from('<I', r, 0x6E88C8 - LO)[0]
print('a movie plays: steps %d swaps %d waits %d vblanks %d' % (g('g_step'), g('g_swaps'), g('g_blocks'), v)); check(outs, 'movie:')
assert g('g_step') <= g('g_swaps') <= g('g_step') + 2 and abs(v - 2 * g('g_step')) <= 3 and g('g_blocks') >= g('g_swaps') - 1, 'a movie: sixty frames, a wait in each'
print('passed')
