// Copyright (c) 2026 Skitzelles - part of Dolphin for Game Vault. Licensed like the rest of Dolphin
// SPDX-License-Identifier: GPL-2.0-or-later
// One 3x3 convolution + PReLU of the upscaler network; four output groups (16 channels) per dispatch.
cbuffer C : register(b0) { uint W, H, inG, outG, base, woff, boff, poff; };
StructuredBuffer<float4> Wt : register(t0);
StructuredBuffer<float4> In : register(t1);
RWStructuredBuffer<float4> Out : register(u0);
[numthreads(8, 8, 1)] void main(uint3 p : SV_DispatchThreadID) {
    if (p.x >= W || p.y >= H) return;
    float4 a[4]; uint j;
    [unroll] for (j = 0; j < 4; j++) a[j] = Wt[boff + base + j];
    [loop] for (uint t = 0; t < 9; t++) {
        int2 q = int2(p.xy) + int2(t % 3, t / 3) - 1;
        float m = (q.x >= 0 && q.y >= 0 && q.x < int(W) && q.y < int(H)) ? 1 : 0;
        uint s = m > 0 ? (q.y * W + q.x) * inG : 0;
        [loop] for (uint i = 0; i < inG; i++) {
            float4 f = In[s + i] * m;
            [unroll] for (j = 0; j < 4; j++) {
                uint u = woff + (((base + j) * 9 + t) * inG + i) * 4;
                a[j] += f.x * Wt[u] + f.y * Wt[u + 1] + f.z * Wt[u + 2] + f.w * Wt[u + 3];
            }
        }
    }
    uint o = (p.y * W + p.x) * outG + base;
    [unroll] for (j = 0; j < 4; j++) if (base + j < outG) Out[o + j] = max(a[j], 0) + Wt[poff + base + j] * min(a[j], 0);
}
