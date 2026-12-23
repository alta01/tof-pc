// crt-lottes, ported to an HLSL fragment shader for the SDL 3.4 GPU renderer (SDL_GPURenderState).
// See native/shaders/README.md for the source, the licence wording and what was changed.
//
// PUBLIC DOMAIN CRT STYLED SCAN-LINE SHADER
//
//   by Timothy Lottes
//
// This is more along the style of a really good CGA arcade monitor.
// With RGB inputs instead of NTSC.
// The shadow mask example has the mask rotated 90 degrees for less chromatic aberration.
//
// Left it unoptimized to show the theory behind the algorithm.
//
// It is an example what I personally would want as a display option for pixel art games.
// Please take and use, change, or whatever.
//
// Binding layout (SDL GPU renderer, DXIL): the fragment inputs are the renderer's vertex outputs
// (TEXCOORD0 colour, TEXCOORD1 uv, see PSInput); texture and sampler are t0/s0 in space2; the uniform block is b0 in space3.
// The input is the native-resolution game frame (nearest sampler); the output is the letterboxed
// window area of that frame.

cbuffer Context : register(b0, space3) {
    float2 output_size;  // size of the drawn picture in window pixels
    float2 source_size;  // size of the game frame in texels
    float2 warp;         // screen curvature: (0.031, 0.041) curved, (0, 0) flat
    float2 pad;          // 16-byte packing, unused
};

Texture2D u_texture : register(t0, space2);
SamplerState u_sampler : register(s0, space2);

// SDL's D3D12 vertex shaders are built from SPIR-V by shadercross, which names every varying TEXCOORD<location>:
// the colour is TEXCOORD0 and the uv TEXCOORD1 (not the COLOR0 / TEXCOORD0 of the HLSL source in SDL's
// src/render/gpu/shaders). A pixel shader that says COLOR0 / TEXCOORD0 links but draws black.
struct PSInput {
    float4 v_color : TEXCOORD0;
    float2 v_uv : TEXCOORD1;
};

struct PSOutput {
    float4 o_color : SV_Target;
};

// Parameters (the libretro crt-lottes defaults).
static const float hardScan = -8.0;
static const float hardPix = -3.0;
static const float maskDark = 0.5;
static const float maskLight = 1.5;
static const float shadowMask = 3.0;
static const float brightBoost = 1.0;
static const float hardBloomPix = -1.5;
static const float hardBloomScan = -2.0;
static const float bloomAmount = 0.15;
static const float shape = 2.0;

// ------------- //

// sRGB to Linear.
float ToLinear1(float c)
{
    return (c <= 0.04045) ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4);
}

float3 ToLinear(float3 c)
{
    return float3(ToLinear1(c.r), ToLinear1(c.g), ToLinear1(c.b));
}

// Linear to sRGB.
float ToSrgb1(float c)
{
    return (c < 0.0031308 ? c * 12.92 : 1.055 * pow(c, 0.41666) - 0.055);
}

float3 ToSrgb(float3 c)
{
    return float3(ToSrgb1(c.r), ToSrgb1(c.g), ToSrgb1(c.b));
}

// Nearest emulated sample given floating point position and texel offset.
float3 Fetch(float2 pos, float2 off)
{
    pos = (floor(pos * source_size + off) + float2(0.5, 0.5)) / source_size;
    return ToLinear(brightBoost * u_texture.SampleLevel(u_sampler, pos, 0).rgb);
}

// Distance in emulated pixels to nearest texel.
float2 Dist(float2 pos)
{
    pos = pos * source_size;
    return -((pos - floor(pos)) - float2(0.5, 0.5));
}

// 1D Gaussian.
float Gaus(float pos, float scale)
{
    return exp2(scale * pow(abs(pos), shape));
}

// 3-tap Gaussian filter along horz line.
float3 Horz3(float2 pos, float off)
{
    float3 b = Fetch(pos, float2(-1.0, off));
    float3 c = Fetch(pos, float2(0.0, off));
    float3 d = Fetch(pos, float2(1.0, off));
    float dst = Dist(pos).x;

    // Convert distance to weight.
    float scale = hardPix;
    float wb = Gaus(dst - 1.0, scale);
    float wc = Gaus(dst + 0.0, scale);
    float wd = Gaus(dst + 1.0, scale);

    // Return filtered sample.
    return (b * wb + c * wc + d * wd) / (wb + wc + wd);
}

// 5-tap Gaussian filter along horz line.
float3 Horz5(float2 pos, float off)
{
    float3 a = Fetch(pos, float2(-2.0, off));
    float3 b = Fetch(pos, float2(-1.0, off));
    float3 c = Fetch(pos, float2(0.0, off));
    float3 d = Fetch(pos, float2(1.0, off));
    float3 e = Fetch(pos, float2(2.0, off));

    float dst = Dist(pos).x;
    // Convert distance to weight.
    float scale = hardPix;
    float wa = Gaus(dst - 2.0, scale);
    float wb = Gaus(dst - 1.0, scale);
    float wc = Gaus(dst + 0.0, scale);
    float wd = Gaus(dst + 1.0, scale);
    float we = Gaus(dst + 2.0, scale);

    // Return filtered sample.
    return (a * wa + b * wb + c * wc + d * wd + e * we) / (wa + wb + wc + wd + we);
}

// 7-tap Gaussian filter along horz line.
float3 Horz7(float2 pos, float off)
{
    float3 a = Fetch(pos, float2(-3.0, off));
    float3 b = Fetch(pos, float2(-2.0, off));
    float3 c = Fetch(pos, float2(-1.0, off));
    float3 d = Fetch(pos, float2(0.0, off));
    float3 e = Fetch(pos, float2(1.0, off));
    float3 f = Fetch(pos, float2(2.0, off));
    float3 g = Fetch(pos, float2(3.0, off));

    float dst = Dist(pos).x;
    // Convert distance to weight.
    float scale = hardBloomPix;
    float wa = Gaus(dst - 3.0, scale);
    float wb = Gaus(dst - 2.0, scale);
    float wc = Gaus(dst - 1.0, scale);
    float wd = Gaus(dst + 0.0, scale);
    float we = Gaus(dst + 1.0, scale);
    float wf = Gaus(dst + 2.0, scale);
    float wg = Gaus(dst + 3.0, scale);

    // Return filtered sample.
    return (a * wa + b * wb + c * wc + d * wd + e * we + f * wf + g * wg) / (wa + wb + wc + wd + we + wf + wg);
}

// Return scanline weight.
float Scan(float2 pos, float off)
{
    float dst = Dist(pos).y;
    return Gaus(dst + off, hardScan);
}

// Return scanline weight for bloom.
float BloomScan(float2 pos, float off)
{
    float dst = Dist(pos).y;
    return Gaus(dst + off, hardBloomScan);
}

// Allow nearest three lines to effect pixel.
float3 Tri(float2 pos)
{
    float3 a = Horz3(pos, -1.0);
    float3 b = Horz5(pos, 0.0);
    float3 c = Horz3(pos, 1.0);

    float wa = Scan(pos, -1.0);
    float wb = Scan(pos, 0.0);
    float wc = Scan(pos, 1.0);

    return a * wa + b * wb + c * wc;
}

// Small bloom.
float3 Bloom(float2 pos)
{
    float3 a = Horz5(pos, -2.0);
    float3 b = Horz7(pos, -1.0);
    float3 c = Horz7(pos, 0.0);
    float3 d = Horz7(pos, 1.0);
    float3 e = Horz5(pos, 2.0);

    float wa = BloomScan(pos, -2.0);
    float wb = BloomScan(pos, -1.0);
    float wc = BloomScan(pos, 0.0);
    float wd = BloomScan(pos, 1.0);
    float we = BloomScan(pos, 2.0);

    return a * wa + b * wb + c * wc + d * wd + e * we;
}

// Distortion of scanlines, and end of screen alpha.
float2 Warp(float2 pos)
{
    pos = pos * 2.0 - 1.0;
    pos *= float2(1.0 + (pos.y * pos.y) * warp.x, 1.0 + (pos.x * pos.x) * warp.y);
    return pos * 0.5 + 0.5;
}

// Shadow mask (mode 3, the stretched VGA style mask: the libretro default).
float3 Mask(float2 pos)
{
    float3 mask = float3(maskDark, maskDark, maskDark);

    pos.x += pos.y * 3.0;
    pos.x = frac(pos.x * 0.166666666);

    if (pos.x < 0.333) mask.r = maskLight;
    else if (pos.x < 0.666) mask.g = maskLight;
    else mask.b = maskLight;

    return mask;
}

PSOutput main(PSInput input)
{
    PSOutput output;
    float2 pos = Warp(input.v_uv);
    float3 outColor = Tri(pos);

    // Add Bloom
    outColor += Bloom(pos) * bloomAmount;

    // Mask in output pixels (libretro: vTexCoord / OutputSize.zw, with zw = 1 / size).
    outColor *= Mask(input.v_uv * output_size * 1.000001);

    // The warp pushes the corners outside the picture: black there, as the libretro GL_ES path does
    // (the sampler would otherwise smear the edge texels into the corners).
    // Flat (warp 0) never leaves [0,1], so the test is skipped there: nothing is blacked out.
    if ((warp.x != 0.0 || warp.y != 0.0) && !(pos.x > 0.0001 && pos.x < 0.9999 && pos.y > 0.0001 && pos.y < 0.9999))
        outColor = float3(0.0, 0.0, 0.0);

    output.o_color = float4(ToSrgb(outColor) * input.v_color.rgb, 1.0);
    return output;
}
