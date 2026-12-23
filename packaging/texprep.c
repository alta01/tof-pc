/* Texture pages for the upscaler, from a VRAM image or a raw picture.
 *   texprep pages VRAM.bin OUTDIR   stdin: "px py depth cx cy" per line -> prints the page key per line, writes OUTDIR/<key>.png
 *   texprep raw IN.rgba OUT.png     256 x 256 RGBA
 * The key is native/hdkey.h's (FNV-1a 64 of the decoded RGBA page). See-through pixels take the nearest solid colour, so
 * the upscaler makes no dark edges. PNGs are stored, not compressed: they live a few seconds. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64;
enum { N = 256 };
static u16 vram[512 * 1024];
static u8 rgba[N * N * 4], rgb[N * N * 3], seen[N * N];
static u32 queue[N * N], crct[256];

static void decode(int px, int py, int depth, int cx, int cy) {
    int per = 16 / depth;
    for (int v = 0; v < N; v++)
        for (int u = 0; u < N; u++) {
            u16 w = vram[((py + v) & 511) * 1024 + ((px + u / per) & 1023)];
            u16 c = vram[cy * 1024 + cx + ((w >> (u % per * depth)) & ((1 << depth) - 1))];
            u8 *o = rgba + 4 * (v * N + u);
            for (int k = 0; k < 3; k++) { u8 x = c >> (5 * k) & 31; o[k] = (u8)(x << 3 | x >> 2); }
            o[3] = c ? 255 : 0;
        }
}
static u64 key(void) {
    u64 h = 14695981039346656037ull;
    for (size_t i = 0; i < sizeof rgba; i++) h = (h ^ rgba[i]) * 1099511628211ull;
    return h;
}
static void fill(void) {
    u32 a = 0, b = 0;
    memset(rgb, 0, sizeof rgb);
    for (u32 i = 0; i < N * N; i++) {
        seen[i] = rgba[4 * i + 3] != 0;
        if (seen[i]) { memcpy(rgb + 3 * i, rgba + 4 * i, 3); queue[b++] = i; }
    }
    while (a < b) {
        u32 i = queue[a++], x = i % N, y = i / N, j[4] = {i - 1, i + 1, i - N, i + N};
        int ok[4] = {x > 0, x < N - 1, y > 0, y < N - 1};
        for (int k = 0; k < 4; k++)
            if (ok[k] && !seen[j[k]]) { seen[j[k]] = 1; memcpy(rgb + 3 * j[k], rgb + 3 * i, 3); queue[b++] = j[k]; }
    }
}
static void be(u8 *p, u32 v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
static void chunk(FILE *f, const char *t, const u8 *d, u32 n) {
    u8 h[8]; u32 c = ~0u;
    be(h, n); memcpy(h + 4, t, 4); fwrite(h, 1, 8, f); fwrite(d, 1, n, f);
    for (u32 i = 0; i < 4 + n; i++) c = crct[(c ^ (i < 4 ? h[4 + i] : d[i - 4])) & 255] ^ c >> 8;
    be(h, ~c); fwrite(h, 1, 4, f);
}
static int png(const wchar_t *path) {
    enum { RAW = N * (1 + 3 * N) };
    static u8 raw[RAW], z[RAW + 64];
    u32 a = 1, b = 0, n = 2; u8 h[13] = {0};
    FILE *f = _wfopen(path, L"wb");
    if (!f) return 1;
    for (int y = 0; y < N; y++) { raw[y * (1 + 3 * N)] = 0; memcpy(raw + y * (1 + 3 * N) + 1, rgb + y * 3 * N, 3 * N); }
    z[0] = 0x78; z[1] = 1;
    for (u32 o = 0; o < RAW; o += 65535) {
        u32 m = RAW - o < 65535 ? RAW - o : 65535;
        z[n++] = o + m == RAW; z[n++] = m; z[n++] = m >> 8; z[n++] = ~m; z[n++] = ~m >> 8;
        memcpy(z + n, raw + o, m); n += m;
    }
    for (u32 i = 0; i < RAW; i++) { a = (a + raw[i]) % 65521; b = (b + a) % 65521; }
    be(z + n, b << 16 | a); n += 4;
    be(h, N); be(h + 4, N); h[8] = 8; h[9] = 2;
    fwrite("\x89PNG\r\n\x1a\n", 1, 8, f);
    chunk(f, "IHDR", h, 13); chunk(f, "IDAT", z, n); chunk(f, "IEND", h, 0);
    return ferror(f) | fclose(f);
}
int wmain(int argc, wchar_t **argv) {
    FILE *f;
    for (u32 i = 0; i < 256; i++) { u32 c = i; for (int k = 0; k < 8; k++) c = c & 1 ? 0xedb88320u ^ c >> 1 : c >> 1; crct[i] = c; }
    if (argc != 4 || !(f = _wfopen(argv[2], L"rb"))) return 2;
    if (!wcscmp(argv[1], L"raw")) {
        if (fread(rgba, 1, sizeof rgba, f) != sizeof rgba) return 3;
        fill(); return png(argv[3]);
    }
    if (fread(vram, 1, sizeof vram, f) != sizeof vram) return 3;
    for (int px, py, d, cx, cy; scanf("%d %d %d %d %d", &px, &py, &d, &cx, &cy) == 5;) {
        wchar_t path[1200]; u64 k;
        if ((d != 4 && d != 8) || cx < 0 || cx + (1 << d) > 1024 || cy < 0 || cy > 511) return 4;
        decode(px, py, d, cx, cy); k = key(); fill();
        swprintf(path, 1200, L"%ls\\%016llx.png", argv[3], (unsigned long long)k);
        if (png(path)) return 5;
        printf("%016llx\n", (unsigned long long)k);
    }
    return 0;
}
