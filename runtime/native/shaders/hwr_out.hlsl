// hwr_out.hlsl: the display pass of the hardware renderer (native/hwr.c, plan 007 item 1.2). Crops the displayed
// rectangle out of the VRAM target and expands each 15-bit word to 8-bit RGB exactly as present_core.c does for the
// software picture: R = bits 0-4, G = 5-9, B = 10-14, bit 15 dropped, c5 -> (c5 << 3) | (c5 >> 2). The output is an
// RGBA8 texture of (w S) x (h S) that present.c draws through the unchanged SDL path (CRT state, banner, overlay).
//
// Bindings (SDL GPU, DXIL): pixel t0/space2 = the VRAM target (read-only storage texture), b0/space3 = OutU.
// The vertex shader is a full-target triangle from SV_VertexID (no buffers).

struct VSOut {
    float4 pos : SV_Position;
};

#ifdef HWR_VS
VSOut vs_main(uint vid : SV_VertexID) {
    VSOut o;
    float2 t = float2((float)((vid << 1) & 2u), (float)(vid & 2u)); // (0,0) (2,0) (0,2)
    o.pos = float4(t.x * 2.0 - 1.0, 1.0 - t.y * 2.0, 0.0, 1.0);
    return o;
}
#endif

#ifdef HWR_PS
Texture2D<uint> vram : register(t0, space2);
cbuffer OutU : register(b0, space3) {
    int disp_x, disp_y; // display origin in VRAM pixels (gpu_display.x, y)
    int scale;          // S
    int pad0;
};

float4 ps_main(VSOut i) : SV_Target {
    int X = (int)i.pos.x, Y = (int)i.pos.y;
    // present_core.c: the rectangle wraps at the VRAM edges, as the scan-out does
    int vx = ((disp_x & 1023) * scale + X) % (1024 * scale);
    int vy = ((disp_y & 511) * scale + Y) % (512 * scale);
    uint w = vram.Load(int3(vx, vy, 0));
    uint3 c5 = uint3(w & 31u, (w >> 5) & 31u, (w >> 10) & 31u);
    uint3 c8 = (c5 << 3) | (c5 >> 2);
    return float4((float3)c8 / 255.0, 1.0);
}
#endif
