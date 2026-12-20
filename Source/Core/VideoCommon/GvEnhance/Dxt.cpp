// Copyright (c) 2026 Skitzelles - part of Dolphin for Game Vault. Licensed like the rest of Dolphin
// SPDX-License-Identifier: GPL-2.0-or-later
//
// DXT1 / DXT5 compression and the .dds file around it.

#include "VideoCommon/GvEnhance/Engine.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstring>
#include <utility>

namespace GvEnhance
{
static u16 To565(const float* c)
{
  const auto q = [](float v, int top) {
    return u32(std::clamp(v * float(top) / 255.f + 0.5f, 0.f, float(top)));
  };
  return u16(q(c[0], 31) << 11 | q(c[1], 63) << 5 | q(c[2], 31));
}

static void Palette(u16 c0, u16 c1, bool four, int pal[4][3])
{
  const u16 ends[2] = {c0, c1};
  for (int i = 0; i < 2; i++)
  {
    const int r = ends[i] >> 11, g = (ends[i] >> 5) & 63, b = ends[i] & 31;
    pal[i][0] = (r << 3) | (r >> 2);
    pal[i][1] = (g << 2) | (g >> 4);
    pal[i][2] = (b << 3) | (b >> 2);
  }
  for (int c = 0; c < 3; c++)
  {
    pal[2][c] = four ? (2 * pal[0][c] + pal[1][c]) / 3 : (pal[0][c] + pal[1][c]) / 2;
    pal[3][c] = four ? (pal[0][c] + 2 * pal[1][c]) / 3 : 0;
  }
}

// 16 RGBA pixels -> 8 bytes, always the four-colour kind
static void EncodeColor(const u8* px, u8* out)
{
  float mean[3] = {}, lo[3] = {255, 255, 255}, hi[3] = {};
  for (int i = 0; i < 16; i++)
  {
    for (int c = 0; c < 3; c++)
    {
      const float v = px[i * 4 + c];
      mean[c] += v / 16;
      lo[c] = std::min(lo[c], v);
      hi[c] = std::max(hi[c], v);
    }
  }
  // the main direction of the colours in the block
  float cov[6] = {};
  for (int i = 0; i < 16; i++)
  {
    const float r = px[i * 4] - mean[0], g = px[i * 4 + 1] - mean[1], b = px[i * 4 + 2] - mean[2];
    cov[0] += r * r, cov[1] += r * g, cov[2] += r * b, cov[3] += g * g, cov[4] += g * b, cov[5] += b * b;
  }
  // start from the row of the widest channel, so colours that run against each other are right too
  float d[3];
  if (cov[0] >= cov[3] && cov[0] >= cov[5])
    d[0] = cov[0], d[1] = cov[1], d[2] = cov[2];
  else if (cov[3] >= cov[5])
    d[0] = cov[1], d[1] = cov[3], d[2] = cov[4];
  else
    d[0] = cov[2], d[1] = cov[4], d[2] = cov[5];
  for (int k = 0; k < 5; k++)
  {
    const float len = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (len < 1e-3f)
    {
      d[0] = d[1] = d[2] = 0;
      break;
    }
    const float x = d[0] / len, y = d[1] / len, z = d[2] / len;
    d[0] = x, d[1] = y, d[2] = z;
    if (k < 4)
    {
      d[0] = cov[0] * x + cov[1] * y + cov[2] * z;
      d[1] = cov[1] * x + cov[3] * y + cov[4] * z;
      d[2] = cov[2] * x + cov[4] * y + cov[5] * z;
    }
  }
  float tmin = 0, tmax = 0;
  for (int i = 0; i < 16; i++)
  {
    const float t =
        (px[i * 4] - mean[0]) * d[0] + (px[i * 4 + 1] - mean[1]) * d[1] + (px[i * 4 + 2] - mean[2]) * d[2];
    tmin = std::min(tmin, t), tmax = std::max(tmax, t);
  }
  float a[3], b[3];
  for (int c = 0; c < 3; c++)
  {
    a[c] = mean[c] + d[c] * tmax;
    b[c] = mean[c] + d[c] * tmin;
  }
  int best = INT_MAX;
  u16 best0 = 0, best1 = 0;
  u32 best_bits = 0;
  for (int pass = 0; pass < 3; pass++)
  {
    u16 c0 = To565(a), c1 = To565(b);
    if (c0 < c1)
      std::swap(c0, c1);
    int pal[4][3];
    Palette(c0, c1, true, pal);
    int err = 0, pick[16];
    u32 bits = 0;
    for (int i = 0; i < 16; i++)
    {
      int be = INT_MAX, bi = 0;
      for (int j = 0; j < (c0 == c1 ? 1 : 4); j++)  // equal ends read as "three colours + black": entry 0 only
      {
        const int r = px[i * 4] - pal[j][0], g = px[i * 4 + 1] - pal[j][1], bl = px[i * 4 + 2] - pal[j][2];
        const int e = r * r + g * g + bl * bl;
        if (e < be)
          be = e, bi = j;
      }
      err += be;
      pick[i] = bi;
      bits |= u32(bi) << (i * 2);
    }
    if (err < best)
      best = err, best0 = c0, best1 = c1, best_bits = bits;
    if (best == 0 || pass == 2)
      break;
    // the two end colours that suit these picks best
    static constexpr float share[4] = {1, 0, 2.f / 3, 1.f / 3};
    float aa = 0, ab = 0, bb = 0, ax[3] = {}, bx[3] = {};
    for (int i = 0; i < 16; i++)
    {
      const float u = share[pick[i]], v = 1 - u;
      aa += u * u, ab += u * v, bb += v * v;
      for (int c = 0; c < 3; c++)
        ax[c] += u * px[i * 4 + c], bx[c] += v * px[i * 4 + c];
    }
    const float det = aa * bb - ab * ab;
    if (std::fabs(det) < 1e-4f)
      break;
    for (int c = 0; c < 3; c++)
    {
      a[c] = std::clamp((ax[c] * bb - bx[c] * ab) / det, 0.f, 255.f);
      b[c] = std::clamp((bx[c] * aa - ax[c] * ab) / det, 0.f, 255.f);
    }
  }
  std::memcpy(out, &best0, 2);
  std::memcpy(out + 2, &best1, 2);
  std::memcpy(out + 4, &best_bits, 4);
}

static void AlphaPalette(int a0, int a1, int* pal)
{
  pal[0] = a0, pal[1] = a1;
  if (a0 > a1)
  {
    for (int i = 1; i < 7; i++)
      pal[i + 1] = ((7 - i) * a0 + i * a1) / 7;
  }
  else
  {
    for (int i = 1; i < 5; i++)
      pal[i + 1] = ((5 - i) * a0 + i * a1) / 5;
    pal[6] = 0, pal[7] = 255;
  }
}

static void EncodeAlpha(const u8* px, u8* out)
{
  int lo = 255, hi = 0, lo2 = 255, hi2 = 0;  // lo2, hi2: without the pure 0 and 255, which the second kind has anyway
  for (int i = 0; i < 16; i++)
  {
    const int a = px[i * 4 + 3];
    lo = std::min(lo, a), hi = std::max(hi, a);
    if (a != 0 && a != 255)
      lo2 = std::min(lo2, a), hi2 = std::max(hi2, a);
  }
  if (lo2 > hi2)
    lo2 = hi2 = 128;
  const int ends[2][2] = {{hi, lo}, {lo2, hi2}};
  int best = INT_MAX;
  for (const auto& e : ends)
  {
    int pal[8], err = 0;
    AlphaPalette(e[0], e[1], pal);
    u64 bits = 0;
    for (int i = 0; i < 16; i++)
    {
      int be = INT_MAX, bi = 0;
      for (int j = 0; j < 8; j++)
      {
        const int diff = px[i * 4 + 3] - pal[j];
        if (diff * diff < be)
          be = diff * diff, bi = j;
      }
      err += be;
      bits |= u64(bi) << (i * 3);
    }
    if (err < best)
    {
      best = err;
      out[0] = u8(e[0]), out[1] = u8(e[1]);
      for (int i = 0; i < 6; i++)
        out[2 + i] = u8(bits >> (i * 8));
    }
  }
}

void DecodeBlock(const u8* block, bool dxt5, u8* rgba)
{
  int alpha[16];
  std::fill(alpha, alpha + 16, 255);
  if (dxt5)
  {
    int pal[8];
    AlphaPalette(block[0], block[1], pal);
    u64 bits = 0;
    std::memcpy(&bits, block + 2, 6);
    for (int i = 0; i < 16; i++)
      alpha[i] = pal[(bits >> (i * 3)) & 7];
    block += 8;
  }
  u16 c0, c1;
  u32 bits;
  std::memcpy(&c0, block, 2);
  std::memcpy(&c1, block + 2, 2);
  std::memcpy(&bits, block + 4, 4);
  int pal[4][3];
  Palette(c0, c1, dxt5 || c0 > c1, pal);
  for (int i = 0; i < 16; i++)
  {
    for (int c = 0; c < 3; c++)
      rgba[i * 4 + c] = u8(pal[(bits >> (i * 2)) & 3][c]);
    rgba[i * 4 + 3] = u8(alpha[i]);
  }
}

void EncodeDds(const std::vector<u8>& rgba, u32 w, u32 h, bool mips, std::vector<u8>* out)
{
  bool opaque = true;
  for (size_t i = 3; i < rgba.size() && opaque; i += 4)
    opaque = rgba[i] == 255;
  const u32 block = opaque ? 8 : 16;
  u32 levels = 0, cw = w, ch = h;
  out->assign(128, 0);
  std::vector<u8> cur = rgba;
  while (true)
  {
    const u32 bw = (cw + 3) / 4, bh = (ch + 3) / 4;
    size_t at = out->size();
    out->resize(at + size_t(bw) * bh * block);
    for (u32 y = 0; y < bh; y++)
    {
      for (u32 x = 0; x < bw; x++, at += block)
      {
        u8 px[64];
        for (u32 i = 0; i < 16; i++)
        {
          const u32 sx = std::min(x * 4 + i % 4, cw - 1), sy = std::min(y * 4 + i / 4, ch - 1);
          std::memcpy(px + i * 4, &cur[(size_t(sy) * cw + sx) * 4], 4);
        }
        if (!opaque)
          EncodeAlpha(px, &(*out)[at]);
        EncodeColor(px, &(*out)[at + block - 8]);
      }
    }
    levels++;
    if (!mips || std::min(cw, ch) <= 4)
      break;
    const u32 nw = cw / 2, nh = ch / 2;
    std::vector<u8> next(size_t(nw) * nh * 4);
    for (u32 y = 0; y < nh; y++)
    {
      for (u32 x = 0; x < nw; x++)
      {
        for (u32 c = 0; c < 4; c++)
        {
          const size_t a = (size_t(y) * 2 * cw + x * 2) * 4 + c, b = a + size_t(cw) * 4;
          next[(size_t(y) * nw + x) * 4 + c] = u8((cur[a] + cur[a + 4] + cur[b] + cur[b + 4] + 2) / 4);
        }
      }
    }
    cur = std::move(next);
    cw = nw, ch = nh;
  }
  u32 head[32] = {};
  head[0] = 0x20534444;  // "DDS "
  head[1] = 124;
  head[2] = 0x1007 | 0x80000 | (levels > 1 ? 0x20000 : 0);
  head[3] = h;
  head[4] = w;
  head[5] = ((w + 3) / 4) * ((h + 3) / 4) * block;
  head[7] = levels;
  head[19] = 32;
  head[20] = 4;  // the format is named by four letters: DXT1 or DXT5
  head[21] = opaque ? 0x31545844 : 0x35545844;
  head[27] = 0x1000 | (levels > 1 ? 0x400008 : 0);
  std::memcpy(out->data(), head, sizeof(head));
}
}  // namespace GvEnhance
