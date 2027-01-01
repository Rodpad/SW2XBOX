static u32 work(u32 seed, u32 n, u32 base, u32 npages, u32 flags) {
  u32 s = seed, acc = 0, a = base, b = base + 4096 * 3;
  const u32 span = npages * 4096 - 64;
  for (u32 i = 0; i < n; i++) {
    const u32 r = rnd(&s);
    switch (r & 15) {
    case 0: a = base + (rnd(&s) % span); break;
    case 1: acc += LD32(a) + LD32(a + 4) + LD32(a + 8); break;
    case 2: acc ^= LD8(a + 1) + LD16(a + 2); break;
    case 3: b = base + (LD32(a & ~3u) % span); break;
    case 4: acc += LD32(a) ^ LD32(b); acc += LD32(a + 4) ^ LD32(b + 4); break;
    case 5: ST32(a & ~3u, acc); acc += LD32(a & ~3u); break;
    case 6: if (flags & 1) { SYS(); } acc += LD32(a); break;
    case 7: acc += LD8(b); b += 4093; if (b >= base + span) b = base; acc += LD8(b); break;
    case 8: if (flags & 2) { CPUID(); } acc += LD32(a + 12); break;
    case 9: { for (u32 k = 0; k < 8; k++) acc = acc * 31 + LD8(a + k); } break;
    case 10: acc += LD16((a | 0xfff)); break;
    case 11: if (flags & 4) { acc += LD32(SLOWPAGE + ((r >> 8) & 0xffc)); } acc += LD32(a); break;
    case 12: ST8(b, acc); ST16((b & ~1u) + 2, acc >> 3); acc += LD32(b & ~3u); break;
    case 13: acc += (u32)(int)(signed char)LD8(a) + (u32)(int)(short)LD16(a & ~1u); break;
    default: acc += LD32(a + 16) - LD32(a + 20); break;
    }
  }
  return acc;
}
