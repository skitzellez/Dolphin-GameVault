// Copyright (c) 2026 Skitzelles - part of Dolphin for Game Vault. Licensed like the rest of Dolphin
// SPDX-License-Identifier: GPL-2.0-or-later
// 48 channels -> 4x4 RGB pixels, added to the original pixel.
cbuffer C : register(b0) { uint W, H, inG, outG, base, woff, boff, poff; };
StructuredBuffer<float4> Src : register(t0);
StructuredBuffer<float4> In : register(t1);
RWStructuredBuffer<uint> Out : register(u0);
[numthreads(8, 8, 1)] void main(uint3 p : SV_DispatchThreadID) {
    if (p.x >= W || p.y >= H) return;
    uint i = p.y * W + p.x; float3 c = Src[i].rgb;
    [unroll] for (uint y = 0; y < 4; y++) [unroll] for (uint x = 0; x < 4; x++) {
        uint g = y, k = x; float3 v = float3(In[i * 12 + g][k], In[i * 12 + 4 + g][k], In[i * 12 + 8 + g][k]);
        uint3 b = uint3(saturate(c + v) * 255 + 0.5);
        Out[(p.y * 4 + y) * W * 4 + p.x * 4 + x] = b.r | b.g << 8 | b.b << 16 | 0xff000000;
    }
}
