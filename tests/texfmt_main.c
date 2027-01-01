/* Host test of vk/draw.c's tex_format: each colour format's texel, as the NV2A lays it out in
 * memory, read through the Vulkan format and component swizzle chosen for it, must give the
 * channels the format's name says (names MSB first; the word little-endian in memory). */
static unsigned g_fail, g_pass;
static uint8_t comp(const uint8_t ch[4], VkComponentSwizzle s, int self)
{
    switch (s) {
    case VK_COMPONENT_SWIZZLE_IDENTITY: return ch[self];
    case VK_COMPONENT_SWIZZLE_ZERO: return 0;
    case VK_COMPONENT_SWIZZLE_ONE: return 255;
    case VK_COMPONENT_SWIZZLE_R: return ch[0];
    case VK_COMPONENT_SWIZZLE_G: return ch[1];
    case VK_COMPONENT_SWIZZLE_B: return ch[2];
    default: return ch[3];
    }
}
/* the channels (r, g, b, a) a Vulkan format reads from a 32-bit word */
static void vk_read(VkFormat f, uint32_t w, uint8_t ch[4])
{
    uint8_t b[4] = { w, w >> 8, w >> 16, w >> 24 };
    if (f == VK_FORMAT_B8G8R8A8_UNORM) { ch[0] = b[2]; ch[1] = b[1]; ch[2] = b[0]; ch[3] = b[3]; }
    else { ch[0] = b[0]; ch[1] = b[1]; ch[2] = b[2]; ch[3] = b[3]; }   /* R8G8B8A8 */
}
static void check(uint32_t x, const char *name, const char *order, bool x_alpha)
{
    /* the word: channels named MSB first, R=0x11 G=0x22 B=0x33 A=0x44 */
    uint32_t w = 0;
    for (int i = 0; i < 4; i++) {
        uint8_t v = order[i] == 'R' ? 0x11 : order[i] == 'G' ? 0x22 : order[i] == 'B' ? 0x33 : 0x44;
        w |= (uint32_t)v << (8 * (3 - i));
    }
    TexFmt t;
    if (!tex_format(x, &t)) { printf("FAIL %s: no format\n", name); g_fail++; return; }
    uint8_t ch[4], o[4];
    vk_read(t.fmt, w, ch);
    const VkComponentSwizzle s[4] = { t.sw.r, t.sw.g, t.sw.b, t.sw.a };
    for (int i = 0; i < 4; i++) o[i] = comp(ch, s[i], i);
    const uint8_t want[4] = { 0x11, 0x22, 0x33, x_alpha ? 255 : 0x44 };
    if (memcmp(o, want, 4)) { printf("FAIL %s: r%02x g%02x b%02x a%02x\n", name, o[0], o[1], o[2], o[3]); g_fail++; }
    else g_pass++;
}
int main(void)
{
    check(HLE_XFMT_A8R8G8B8, "A8R8G8B8", "ARGB", false);
    check(HLE_XFMT_LIN_A8R8G8B8, "LIN_A8R8G8B8", "ARGB", false);
    check(HLE_XFMT_X8R8G8B8, "X8R8G8B8", "ARGB", true);
    check(HLE_XFMT_LIN_X8R8G8B8, "LIN_X8R8G8B8", "ARGB", true);
    check(HLE_XFMT_A8B8G8R8, "A8B8G8R8", "ABGR", false);
    check(HLE_XFMT_LIN_A8B8G8R8, "LIN_A8B8G8R8", "ABGR", false);
    check(HLE_XFMT_B8G8R8A8, "B8G8R8A8", "BGRA", false);
    check(HLE_XFMT_LIN_B8G8R8A8, "LIN_B8G8R8A8", "BGRA", false);
    check(HLE_XFMT_R8G8B8A8, "R8G8B8A8", "RGBA", false);
    check(HLE_XFMT_LIN_R8G8B8A8, "LIN_R8G8B8A8", "RGBA", false);
    /* 16-bit: Vulkan's PACK16 names are MSB first, as D3D's */
    const struct { uint32_t x; VkFormat f; const char *n; } k16[] = {
        { HLE_XFMT_R5G6B5, VK_FORMAT_R5G6B5_UNORM_PACK16, "R5G6B5" },
        { HLE_XFMT_A1R5G5B5, VK_FORMAT_A1R5G5B5_UNORM_PACK16, "A1R5G5B5" },
        { HLE_XFMT_X1R5G5B5, VK_FORMAT_A1R5G5B5_UNORM_PACK16, "X1R5G5B5" },
        { HLE_XFMT_A4R4G4B4, VK_FORMAT_A4R4G4B4_UNORM_PACK16_EXT, "A4R4G4B4" },
    };
    for (unsigned i = 0; i < sizeof(k16) / sizeof(k16[0]); i++) {
        TexFmt t;
        if (!tex_format(k16[i].x, &t) || t.fmt != k16[i].f || t.sw.r || t.sw.g || t.sw.b) {
            printf("FAIL %s\n", k16[i].n); g_fail++;
        } else g_pass++;
    }
    printf("texture formats: %u passed, %u failed\n", g_pass, g_fail);
    return g_fail != 0;
}
