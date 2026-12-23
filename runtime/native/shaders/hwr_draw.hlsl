// hwr_draw.hlsl: the display-only hardware renderer's primitive pass (native/hwr.c, plan 007 item 1.2).
//
// Every primitive is one record in a storage buffer (HwPrim in hwr.c; keep the two layouts equal). The vertex
// shader (vs_main) turns record (base + SV_VertexID / 6) into the quad of its bounding box, already clipped by hwr.c
// to the drawing area and to VRAM. The pixel shader (ps_main) then does, in integer arithmetic, what the software
// rasteriser does for that pixel: coverage (poly.c tri), attribute interpolation, texel fetch (pixel.c pix_texel) and
// the pixel stage (pixel.c pix_plot). The target is the VRAM as raw 16-bit PS1 words (R16_UINT, 1024S x 512S), so
// there is no fixed-function blending: semi-transparency and the mask bit read the destination from `rd`, a copy of
// the target that hwr.c brings up to date before any draw that needs it.
//
// Coordinates and the sampling rule (plan 007 item 2.1): X, Y are target pixels; x = X / S, y = Y / S are VRAM
// pixels. Target pixel (X, Y) samples the PS1 edge and interpolation functions at the 1x position (X / S, Y / S):
// the PS1's own convention (pixel x is sampled at integer x, the top-left corner of [x, x + 1)) applied to the S x
// grid. So the top-left sub-pixel (xS, yS) of every S x S block samples exactly the 1x point, and S = 1 is the
// software rule itself. In integers: vertices scaled by S, sample at (X, Y). Edge values fit 32 bits up to S = 9
// (|dx S| <= 1023 S); the interpolation numerators (weights up to area S^2, times 255) do not above S = 4, so they
// are 64-bit when area S^2 * 255 would pass 2^32 (SM 6.0 int64).
//
// What stays at 1x: texels and CLUT entries are read from the top-left sub-pixel of their block (vram_at), so a
// page that was drawn into (render to texture) is read as its 1x-equivalent sample, the same rule as the CLUT. The
// destination for blending and the mask check is the target pixel itself. Dithering applies at S = 1 only (PsU.dither;
// a 4x4 PS1 pattern at S x is noise); TEST ONLY TOF_HWR_DITHER_HIRES=1 keeps it, which makes every top-left sub-pixel
// bit-identical to the software picture (the scale gate's exactness check).
//
// HD textures (plan 007 3.3, hdtex.h): a textured record with MB_HD takes its colour from an RGBA8 HD image of its page,
// hdt[ext.w] (a draw binds up to HD_SLOTS pages), k = ext.z HD pixels per 1x texel. The PS1 UV rules and the texture window are applied in 1x texel space first (the
// texel the draw would fetch); the HD pixel is that texel times k plus the sub-texel fraction of the same interpolation
// (exact remainder) times k, floored: nearest sampling. Transparency (texel 0x0000) and the STP bit come from the
// original 1x texel, so blending, index-0 transparency and the mask bit are unchanged; the HD colour is quantized to
// 5 bits per channel (the target is 15-bit). With k = 1 the fraction term is 0 and an HD image equal to the decoded
// page reproduces the original exactly ((c << 3 | c >> 2) >> 3 == c) at every S.
//
// Bindings (SDL GPU, DXIL): vertex t0/space0 = prims, b0/space1 = VsU. Pixel t0/space2 = rd (target copy),
// t1/space2 = stg (upload staging, 1x), t2..t7/space2 = hdt[6] (the draw's HD pages; unused slots a 1x1 stand-in),
// t8/space2 = prims, b0/space3 = PsU.

struct Prim {
    int4 box;   // inclusive VRAM rect x0, y0, x1, y1 (already clipped)
    uint4 mode; // kind, flags (R_*), semi mode, bits (see MB_* below)
    uint4 tex;  // page_x, page_y, depth, clut_x | clut_y << 16
    uint4 tw;   // texture window mask_x, mask_y, off_x, off_y (8-pixel units, as in GpuState)
    int4 v0, v1, v2, v3; // x, y, rgb (0xBBGGRR), u | v << 8
    int4 ext;   // per kind: POLY area1, area2; RECT w, h; FILL value; COPY source offset dx, dy. With MB_HD, z = k, w = slot
    float4 w;   // MB_PERSP: per-vertex depth (SZ); 0 = no PGXP position (that triangle stays affine)
};

// kinds (hwr.c HK_*)
#define K_POLY 0
#define K_RECT 1
#define K_FILL 2
#define K_COPY 3
#define K_PIXEL 4
#define K_UPLOAD 5
// raster.h R_*
#define R_TEX 1u
#define R_GOURAUD 2u
#define R_SEMI 4u
#define R_RAW 8u
#define R_DITHER 16u
// mode.w bits (hwr.c MB_*)
#define MB_MASK_SET 1u
#define MB_MASK_CHECK 2u
#define MB_TRI1 4u
#define MB_TRI2 8u
#define MB_NEAREST 65536u // K_COPY: read the top-left sub-pixel of each source block (MoveImage)
#define MB_HD 131072u     // K_POLY / K_RECT: colour from hdt (ext.z = k)
#define MB_PGXP 262144u   // K_POLY: vertices already in S-space (PGXP, pgxp.h); ext.x/y are S-space areas
#define MB_PERSP 524288u  // K_POLY with MB_PGXP: u, v interpolated by 1/w where the triangle's three depths are known
#define MB_HUD 1048576u   // K_POLY / K_RECT in 16:9: squeezed by 3/4 around VRAM column w.x; look up the original column
// bits 4-9: triangle 1 vertex indices (2 bits each, already wound so that its area is positive); 10-15: triangle 2

// SDL binds storage buffers as raw (byte address) views on D3D12, so the records are read with Load4, not through a
// StructuredBuffer (which reads only record 0 right there). Record i is 10 x 16 bytes at i * 160.
#define PRIM_BYTES 160u // sizeof(HwPrim) in hwr.c (its size check); every record load uses this
Prim load_prim(ByteAddressBuffer b, uint i) {
    Prim p;
    uint a = i * PRIM_BYTES;
    p.box = (int4)b.Load4(a);
    p.mode = b.Load4(a + 16u);
    p.tex = b.Load4(a + 32u);
    p.tw = b.Load4(a + 48u);
    p.v0 = (int4)b.Load4(a + 64u);
    p.v1 = (int4)b.Load4(a + 80u);
    p.v2 = (int4)b.Load4(a + 96u);
    p.v3 = (int4)b.Load4(a + 112u);
    p.ext = (int4)b.Load4(a + 128u);
    p.w = asfloat(b.Load4(a + 144u));
    return p;
}

struct VSOut {
    nointerpolation uint prim : TEXCOORD0;
    float4 pos : SV_Position;
};

#ifdef HWR_VS
ByteAddressBuffer vprims : register(t0, space0);
cbuffer VsU : register(b0, space1) {
    float2 tsize;   // target size in pixels (1024S, 512S)
    uint vscale;    // S
    uint base;      // first record of this draw (SV_VertexID does not include the draw's first vertex on D3D)
};

VSOut vs_main(uint vid : SV_VertexID) {
    VSOut o;
    uint p = base + vid / 6u, c = vid % 6u;
    uint cx = (c == 1u || c == 3u || c == 4u) ? 1u : 0u;
    uint cy = (c == 2u || c == 4u || c == 5u) ? 1u : 0u;
    int4 b = (int4)vprims.Load4(p * PRIM_BYTES); // the record's box (first 16 bytes)
    float x = (float)((cx ? b.z + 1 : b.x) * (int)vscale);
    float y = (float)((cy ? b.w + 1 : b.y) * (int)vscale);
    o.prim = p;
    o.pos = float4(x / tsize.x * 2.0 - 1.0, 1.0 - y / tsize.y * 2.0, 0.0, 1.0);
    return o;
}
#endif

#ifdef HWR_PS
Texture2D<uint> rd : register(t0, space2);
Texture2D<uint> stg : register(t1, space2);
#define HD_SLOTS 6 // hwr.c HD_SLOTS
Texture2D<float4> hdt[HD_SLOTS] : register(t2, space2);
ByteAddressBuffer prims : register(t8, space2);
cbuffer PsU : register(b0, space3) {
    uint scale;     // S
    uint fault;     // TEST ONLY (TOF_HWR_FAULT=blend): 1 swaps blend modes 0 and 1
    uint dither;    // 1: apply R_DITHER (S = 1, or TEST ONLY TOF_HWR_DITHER_HIRES)
    uint pad0;
};

// pixel.c dither_tab, [y & 3][x & 3]
static const int dither_tab[16] = {-4, 0, -3, 1, 2, -2, 3, -1, -3, 1, -4, 0, 3, -1, 2, -2};

// One VRAM word at VRAM pixel (x, y), wrapping like pixel.c (X at 1024, Y at 512); the top-left sample of its S x S block.
uint vram_at(int x, int y) {
    return rd.Load(int3((x & 1023) * (int)scale, (y & 511) * (int)scale, 0));
}

// pixel.c pix_texel, first step: the texture window (E2), in 1x texel space.
uint2 window_uv(Prim p, uint u, uint v) {
    u = (u & ~(p.tw.x * 8u)) | ((p.tw.z & p.tw.x) * 8u);
    v = (v & ~(p.tw.y * 8u)) | ((p.tw.w & p.tw.y) * 8u);
    return uint2(u & 255u, v & 255u);
}

// pixel.c pix_texel: texture window (E2), then 4-bit / 8-bit CLUT or 15-bit direct.
uint texel_at(Prim p, uint u, uint v) {
    uint2 w = window_uv(p, u, v);
    u = w.x;
    v = w.y;
    int row = (int)((p.tex.y + v) & 511u);
    int cx = (int)(p.tex.w & 0xFFFFu), cy = (int)(p.tex.w >> 16);
    if (p.tex.z == 0u) {
        uint hw = vram_at((int)(p.tex.x + (u >> 2)), row);
        uint idx = (hw >> (4u * (u & 3u))) & 15u;
        return vram_at(cx + (int)idx, cy);
    }
    if (p.tex.z == 1u) {
        uint hw = vram_at((int)(p.tex.x + (u >> 1)), row);
        uint idx = (hw >> (8u * (u & 1u))) & 255u;
        return vram_at(cx + (int)idx, cy);
    }
    return vram_at((int)(p.tex.x + u), row);
}

// pixel.c blend: per 5-bit channel, clamped to 0..31.
uint blend(uint mode, uint b, uint f) {
    int r;
    if (fault != 0u && mode < 2u) mode ^= 1u; // TEST ONLY fault: modes 0 and 1 swapped
    if (mode == 0u) r = (int)((b + f) >> 1);
    else if (mode == 1u) r = (int)(b + f);
    else if (mode == 2u) r = (int)b - (int)f;
    else r = (int)(b + (f >> 2));
    return (uint)clamp(r, 0, 31);
}

// poly.c edge(): (b - a) x (p - a), in the S-scaled space.
int edge(int2 a, int2 b, int2 q) { return (b.x - a.x) * (q.y - a.y) - (b.y - a.y) * (q.x - a.x); }

// poly.c owns(): a zero edge function on a->b is covered only on a top edge (dy == 0, dx > 0) or a left edge (dy < 0).
bool owns(int2 a, int2 b) { int dx = b.x - a.x, dy = b.y - a.y; return dy < 0 || (dy == 0 && dx > 0); }

int4 vert(Prim p, uint i) { return i == 0u ? p.v0 : i == 1u ? p.v1 : i == 2u ? p.v2 : p.v3; }

// poly.c tri() for one pixel: 1 when covered, with the interpolated rgb and u, v (floor of the exact barycentric
// value; inside the triangle every weight is >= 0, so the floor is a plain unsigned division).
// ru, rv: the remainders of the u and v divisions (the sub-texel fraction is ru / ar), ar the divisor.
bool tri_at(Prim p, uint idx, int area, int2 q, out uint rgb, out uint u, out uint v, out uint ru, out uint rv, out uint ar) {
    int4 A = vert(p, idx & 3u), B = vert(p, (idx >> 2) & 3u), C = vert(p, (idx >> 4) & 3u);
    bool pg = (p.mode.w & MB_PGXP) != 0u;
    int s = pg ? 1 : (int)scale; // PGXP vertices arrive scaled (hwr.c rounds the sub-pixel position at S)
    int2 a = A.xy * s, b = B.xy * s, c = C.xy * s;
    int w0 = edge(b, c, q), w1 = edge(c, a, q), w2 = edge(a, b, q);
    rgb = 0u;
    u = 0u;
    v = 0u;
    ru = 0u;
    rv = 0u;
    ar = 1u;
    if (w0 < 0 || w1 < 0 || w2 < 0) return false;
    if ((w0 == 0 && !owns(b, c)) || (w1 == 0 && !owns(c, a)) || (w2 == 0 && !owns(a, b))) return false;
    uint uw0 = (uint)w0, uw1 = (uint)w1, uw2 = (uint)w2;
    ar = pg ? (uint)area : (uint)area * scale * scale; // ar <= 2^20 * 81 (PGXP: the S-space area, same bound)
    uint3 au = uint3((uint)A.w & 255u, ((uint)A.w >> 8) & 255u, 0u), bu = uint3((uint)B.w & 255u, ((uint)B.w >> 8) & 255u, 0u),
          cu = uint3((uint)C.w & 255u, ((uint)C.w >> 8) & 255u, 0u);
    if (ar <= 16843009u) { // ar * 255 < 2^32: 32-bit numerators (always at S = 1)
        uint nu = uw0 * au.x + uw1 * bu.x + uw2 * cu.x, nv = uw0 * au.y + uw1 * bu.y + uw2 * cu.y;
        u = nu / ar;
        v = nv / ar;
        ru = nu - u * ar;
        rv = nv - v * ar;
        if ((p.mode.y & R_GOURAUD) != 0u) {
            [unroll] for (uint sh = 0u; sh < 24u; sh += 8u) {
                uint num = uw0 * (((uint)A.z >> sh) & 255u) + uw1 * (((uint)B.z >> sh) & 255u) + uw2 * (((uint)C.z >> sh) & 255u);
                rgb |= (num / ar) << sh;
            }
        }
    } else {
        uint64_t w0l = uw0, w1l = uw1, w2l = uw2, arl = ar;
        uint64_t nu = w0l * au.x + w1l * bu.x + w2l * cu.x, nv = w0l * au.y + w1l * bu.y + w2l * cu.y;
        u = (uint)(nu / arl);
        v = (uint)(nv / arl);
        ru = (uint)(nu - (uint64_t)u * arl); // < ar
        rv = (uint)(nv - (uint64_t)v * arl);
        if ((p.mode.y & R_GOURAUD) != 0u) {
            [unroll] for (uint sh = 0u; sh < 24u; sh += 8u) {
                uint64_t num = w0l * (((uint)A.z >> sh) & 255u) + w1l * (((uint)B.z >> sh) & 255u) + w2l * (((uint)C.z >> sh) & 255u);
                rgb |= (uint)(num / arl) << sh;
            }
        }
    }
    if ((p.mode.y & R_GOURAUD) == 0u) rgb = (uint)p.v0.z & 0xFFFFFFu; // flat: hwr.c already copied v0's colour (raster_poly)
    if ((p.mode.w & MB_PERSP) != 0u) { // PGXP stage B: u, v perspective-correct (weights / w); colour stays affine
        float wa = p.w[idx & 3u], wb = p.w[(idx >> 2) & 3u], wc = p.w[(idx >> 4) & 3u]; // the depths of A, B, C
        if (wa > 0.0f && wb > 0.0f && wc > 0.0f) {
            float ka = (float)uw0 / wa, kb = (float)uw1 / wb, kc = (float)uw2 / wc, ks = ka + kb + kc;
            if (ks > 0.0f) {
                // clamped to the triangle's own u, v range: reads stay inside what hwr.c's feedback check covered
                float fu = clamp((ka * au.x + kb * bu.x + kc * cu.x) / ks, (float)min(au.x, min(bu.x, cu.x)),
                                 (float)max(au.x, max(bu.x, cu.x)));
                float fv = clamp((ka * au.y + kb * bu.y + kc * cu.y) / ks, (float)min(au.y, min(bu.y, cu.y)),
                                 (float)max(au.y, max(bu.y, cu.y)));
                u = (uint)floor(fu);
                v = (uint)floor(fv);
                ru = min((uint)(frac(fu) * (float)ar), ar - 1u); // the HD sub-texel fraction, as ru / ar
                rv = min((uint)(frac(fv) * (float)ar), ar - 1u);
            }
        }
    }
    return true;
}

uint ps_main(VSOut i) : SV_Target {
    Prim p = load_prim(prims, i.prim);
    int X = (int)i.pos.x, Y = (int)i.pos.y;
    uint kind = p.mode.x, flags = p.mode.y, bits = p.mode.w;
    uint dst = rd.Load(int3(X, Y, 0)); // meaningful only when hwr.c synced it (semi, mask check, copy with E6)
    if ((bits & MB_HUD) != 0u) {
        float hc = p.w.x * (float)scale;
        X = (int)floor(hc + ((float)X + 0.5f - hc) * 4.0f / 3.0f);
        if (X < 0) discard;
    }
    int x = X / (int)scale, y = Y / (int)scale;
    uint rgb = 0u, texel = 0u;
    uint2 hd = uint2(0u, 0u); // the HD pixel (MB_HD)
    uint hk = (uint)p.ext.z;

    if (kind == K_FILL) return (uint)p.ext.x; // rect.c raster_fill / gpu.c ClearImage: always written, no clip, no mask
    if (kind == K_UPLOAD) return stg.Load(int3(x, y, 0)); // gpu.c LoadImage: staged at its VRAM position, no mask
    if (kind == K_COPY) {
        // rect.c raster_copy (E6 honoured) and gpu.c MoveImage (hwr.c passes no mask bits): the source is the
        // snapshot in rd, so overlapping rectangles behave as through a buffer, as in both.
        // GP0 80 copies the scaled region (keeps detail); MoveImage (MB_NEAREST) copies the 1x-equivalent sample of
        // each source block into the whole destination block, like the other libgpu writes (plan 007 2.1).
        int sx = (x + p.ext.x) & 1023, sy = (y + p.ext.y) & 511;
        int ox = (bits & MB_NEAREST) != 0u ? 0 : X % (int)scale, oy = (bits & MB_NEAREST) != 0u ? 0 : Y % (int)scale;
        uint src = rd.Load(int3(sx * (int)scale + ox, sy * (int)scale + oy, 0));
        if ((bits & MB_MASK_CHECK) != 0u && (dst & 0x8000u) != 0u) discard;
        return src | ((bits & MB_MASK_SET) != 0u ? 0x8000u : 0u);
    }
    if (kind == K_PIXEL) {
        rgb = (uint)p.v0.z; // poly.c segment(): hwr.c ran the DDA, one record per plotted pixel
    } else if (kind == K_RECT) {
        // rect.c raster_rect: pixel (i, j) samples ((u + i) & 0xFF, (v + j) & 0xFF); flips are refused by hwr.c
        int ii = x - p.v0.x, jj = y - p.v0.y;
        if (ii < 0 || jj < 0 || ii >= p.ext.x || jj >= p.ext.y) discard;
        rgb = (uint)p.v0.z;
        if ((flags & R_TEX) != 0u) {
            uint tu = ((uint)p.v0.w + (uint)ii) & 255u, tv = (((uint)p.v0.w >> 8) + (uint)jj) & 255u;
            texel = texel_at(p, tu, tv);
            if ((bits & MB_HD) != 0u) { // u advances 1 per VRAM pixel: the fraction is (X mod S) / S
                uint2 w = window_uv(p, tu, tv);
                hd = w * hk + uint2((uint)(X % (int)scale) * hk, (uint)(Y % (int)scale) * hk) / scale;
            }
        }
    } else { // K_POLY: poly.c raster_poly, triangle v0-v1-v2 then v1-v2-v3 (hwr.c splits quads whose halves overlap)
        int2 q = int2(X, Y);
        uint u = 0u, v = 0u, ru = 0u, rv = 0u, ar = 1u;
        bool hit = false;
        if ((bits & MB_TRI1) != 0u) hit = tri_at(p, (bits >> 4) & 63u, p.ext.x, q, rgb, u, v, ru, rv, ar);
        if (!hit && (bits & MB_TRI2) != 0u) hit = tri_at(p, (bits >> 10) & 63u, p.ext.y, q, rgb, u, v, ru, rv, ar);
        if (!hit) discard;
        if ((flags & R_TEX) != 0u) {
            texel = texel_at(p, u, v);
            if ((bits & MB_HD) != 0u) // ru * k < 2^31: ru < ar <= 2^20 * 81, k <= 16
                hd = window_uv(p, u, v) * hk + uint2(ru * hk, rv * hk) / ar;
        }
    }

    // pixel.c pix_plot, steps 2-6 (step 1, the drawing-area clip, is the clipped box)
    bool tex = (flags & R_TEX) != 0u;
    if (tex && texel == 0u) discard; // texel 0x0000 is transparent
    uint ctex = texel; // the colour channels: the texel's, or the HD pixel's quantized to 5 bits (STP stays the texel's)
    if (tex && (bits & MB_HD) != 0u) {
        uint3 c8 = (uint3)(hdt[NonUniformResourceIndex((uint)p.ext.w)].Load(int3((int)hd.x, (int)hd.y, 0)).rgb * 255.0 + 0.5);
        ctex = (c8.r >> 3) | ((c8.g >> 3) << 5) | ((c8.b >> 3) << 10) | (texel & 0x8000u);
    }
    uint c0, c1, c2;
    if (tex && (flags & R_RAW) != 0u) { // raw texture: the 5-bit texel channels, no modulation, no dither
        c0 = ctex & 31u;
        c1 = (ctex >> 5) & 31u;
        c2 = (ctex >> 10) & 31u;
    } else {
        int d = ((flags & R_DITHER) != 0u && dither != 0u) ? dither_tab[(y & 3) * 4 + (x & 3)] : 0;
        uint cc[3];
        [unroll] for (uint k = 0u; k < 3u; k++) {
            int v8 = (int)((rgb >> (8u * k)) & 255u);
            int c8 = tex ? (int)((((ctex >> (5u * k)) & 31u) * (uint)v8) >> 4) : v8; // texel5 * vertex8 / 16
            c8 = clamp(c8 + d, 0, 255);
            cc[k] = (uint)c8 >> 3;
        }
        c0 = cc[0];
        c1 = cc[1];
        c2 = cc[2];
    }
    if ((flags & R_SEMI) != 0u && (!tex || (texel & 0x8000u) != 0u)) { // textured: only texels with bit 15
        uint sm = p.mode.z;
        c0 = blend(sm, dst & 31u, c0);
        c1 = blend(sm, (dst >> 5) & 31u, c1);
        c2 = blend(sm, (dst >> 10) & 31u, c2);
    }
    if ((bits & MB_MASK_CHECK) != 0u && (dst & 0x8000u) != 0u) discard;
    uint m = ((bits & MB_MASK_SET) != 0u || (tex && (texel & 0x8000u) != 0u)) ? 0x8000u : 0u;
    return c0 | (c1 << 5) | (c2 << 10) | m;
}
#endif
