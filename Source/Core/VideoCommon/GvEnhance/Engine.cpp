// Copyright (c) 2026 Skitzelles - part of Dolphin for Game Vault. Licensed like the rest of Dolphin
// SPDX-License-Identifier: GPL-2.0-or-later
//
// The pictures around the AI model: which ones, cutting into pieces, the corrections after it, and the self-test.

#include "VideoCommon/GvEnhance/Engine.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <utility>

namespace GvEnhance
{
static double Now()
{
  return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

template <typename... A>
static std::string Text(const char* f, A... a)
{
  char b[400];
  std::snprintf(b, sizeof(b), f, a...);
  return b;
}

// Past an edge: a texture that repeats goes on at its other side, one that does not is mirrored
struct Edge
{
  int n;
  bool wrap;
  int operator()(int i) const
  {
    if (wrap)
      return ((i % n) + n) % n;
    i = ((i % (2 * n)) + 2 * n) % (2 * n);
    return i < n ? i : 2 * n - 1 - i;
  }
};

// For each of the four big pixels in a small one: how much the small pixels around it count
struct Taps
{
  float w[4][4];
  static int First(u32 sub) { return sub >= 2 ? -1 : -2; }  // where the first of the four is
  explicit Taps(bool cubic)
  {
    for (u32 s = 0; s < 4; s++)
    {
      const float center = (float(s) + 0.5f) / 4 - 0.5f;
      float sum = 0;
      for (int k = 0; k < 4; k++)
      {
        const float x = std::fabs(float(k + First(s)) - center);
        float v = std::max(0.f, 1 - x);
        if (cubic)  // a = -0.5
          v = x < 1 ? (1.5f * x - 2.5f) * x * x + 1 : x < 2 ? ((-0.5f * x + 2.5f) * x - 4) * x + 2 : 0;
        w[s][k] = v;
        sum += v;
      }
      for (float& v : w[s])
        v /= sum;
    }
  }
};

// The finished colours: the model's answer with its slow colour drift taken out, and its detail held to a share of
// the original's own local contrast (else smooth cloth and skin get cracks that were never there).
// small_px: w x h RGB; big: the model's answer, 4w x 4h RGB, changed in place
static void Fix(const std::vector<u8>& small_px, std::vector<u8>* big, u32 w, u32 h, Edge ex, Edge ey)
{
  static const Taps cubic(true), linear(false);
  constexpr float kShare = 0.6f;
  std::vector<float> corr(size_t(w) * h * 3), range(corr.size());
  for (u32 y = 0; y < h; y++)
  {
    for (u32 x = 0; x < w; x++)
    {
      for (u32 c = 0; c < 3; c++)
      {
        u32 sum = 0;
        for (u32 j = 0; j < 4; j++)
        {
          for (u32 i = 0; i < 4; i++)
            sum += (*big)[((size_t(y) * 4 + j) * w * 4 + x * 4 + i) * 3 + c];
        }
        const size_t at = (size_t(y) * w + x) * 3 + c;
        corr[at] = float(small_px[at]) - float(sum) / 16;
        int lo = 255, hi = 0;
        for (int j = -1; j <= 1; j++)
        {
          for (int i = -1; i <= 1; i++)
          {
            const size_t sx = size_t(std::clamp(int(x) + i, 0, int(w) - 1)),
                         sy = size_t(std::clamp(int(y) + j, 0, int(h) - 1));
            const int v = small_px[(sy * w + sx) * 3 + c];
            lo = std::min(lo, v), hi = std::max(hi, v);
          }
        }
        range[at] = float(hi - lo);
      }
    }
  }
  std::vector<std::array<u32, 4>> col(size_t(w) * 4);  // where the four small pixels of each big column are
  for (u32 x = 0; x < w * 4; x++)
  {
    for (int k = 0; k < 4; k++)
      col[x][k] = u32(ex(int(x / 4) + k + Taps::First(x % 4))) * 3;
  }
  std::vector<float> rb(size_t(w) * 3), rc(rb.size()), rr(rb.size());
  for (u32 y = 0; y < h * 4; y++)
  {
    std::fill(rb.begin(), rb.end(), 0.f);
    std::fill(rc.begin(), rc.end(), 0.f);
    std::fill(rr.begin(), rr.end(), 0.f);
    for (int k = 0; k < 4; k++)
    {
      const size_t row = size_t(ey(int(y / 4) + k + Taps::First(y % 4))) * w * 3;
      const float a = cubic.w[y % 4][k], b = linear.w[y % 4][k];
      for (size_t i = 0; i < rb.size(); i++)
      {
        rb[i] += a * float(small_px[row + i]);
        rc[i] += b * corr[row + i];
        rr[i] += b * range[row + i];
      }
    }
    u8* line = &(*big)[size_t(y) * w * 12];
    for (u32 x = 0; x < w * 4; x++)
    {
      const float *cw = cubic.w[x % 4], *lw = linear.w[x % 4];
      const auto& at = col[x];
      for (u32 c = 0; c < 3; c++)
      {
        float base = 0, drift = 0, contrast = 0;
        for (int k = 0; k < 4; k++)
        {
          base += cw[k] * rb[at[k] + c];
          drift += lw[k] * rc[at[k] + c];
          contrast += lw[k] * rr[at[k] + c];
        }
        const float lim = kShare * contrast + 2;
        const float v = base + lim * std::tanh((float(line[x * 3 + c]) + drift - base) / lim);
        line[x * 3 + c] = u8(std::clamp(v, 0.f, 255.f) + 0.5f);
      }
    }
  }
}

bool ParseName(const std::string& name, Name* out)
{
  // "_arb": its smaller versions hold other pictures on purpose, which a new set would lose
  if (name.rfind("tex1_", 0) != 0 || name.find("_arb") != std::string::npos || name.find("_mip") != std::string::npos)
    return false;
  int used = 0;
  if (std::sscanf(name.c_str(), "tex1_%ux%u%n", &out->w, &out->h, &used) != 2 || used <= 0)
    return false;
  out->mips = name.compare(size_t(used), 3, "_m_") == 0;
  const size_t last = name.rfind('_');
  if (last <= size_t(used) || last + 1 >= name.size() || name[last + 1] < '0' || name[last + 1] > '9')
    return false;
  out->format = u32(std::atoi(name.c_str() + last + 1));
  return out->w > 0 && out->h > 0 && out->w <= 1024 && out->h <= 1024;
}

bool Wanted(const Name& n)
{
  const auto pow2 = [](u32 v) { return (v & (v - 1)) == 0; };
  const u32 side = std::min(n.w, n.h);
  if ((n.format == 1 || n.format == 3) && !(pow2(n.w) && pow2(n.h)))
    return false;  // movie frames
  if (n.format == 2 || n.format == 3)
    return false;  // bump maps
  return side >= 32 && !((n.format == 8 || n.format == 9) && side < 64);  // tiny pictures, fonts
}

bool Flat(const u8* rgba, size_t pixels)
{
  for (int c = 0; c < 4; c++)
  {
    double sum = 0, sq = 0;
    for (size_t i = 0; i < pixels; i++)
    {
      const double v = rgba[i * 4 + c];
      sum += v, sq += v * v;
    }
    const double mean = sum / double(pixels);
    if (sq / double(pixels) - mean * mean >= 4)
      return false;
  }
  return true;
}

// does the texture go on at its other side?
static bool Repeats(const Picture& p, bool sideways)
{
  const u32 n = sideways ? p.w : p.h, across = sideways ? p.h : p.w;
  const auto at = [&](u32 i, u32 j, u32 c) {
    return int(p.rgba[(sideways ? size_t(j) * p.w + i : size_t(i) * p.w + j) * 4 + c]);
  };
  u64 step = 0, ends = 0;
  for (u32 j = 0; j < across; j++)
  {
    for (u32 c = 0; c < 4; c++)
    {
      for (u32 i = 1; i < n; i++)
        step += u64(std::abs(at(i, j, c) - at(i - 1, j, c)));
      ends += u64(std::abs(at(0, j, c) - at(n - 1, j, c)));
    }
  }
  const double count = double(across) * 4;
  return double(ends) / count <= 1.5 * double(step) / count / double(n - 1) + 1;
}

struct Job
{
  std::string name;
  bool mips = false, has_alpha = false, gray = false;
  Picture original;
  std::vector<u8> color, alpha;  // the model's answers, RGB
  Edge ex{1, false}, ey{1, false};
};

static std::vector<u8> Channels(const Picture& p, bool alpha)
{
  std::vector<u8> v(size_t(p.w) * p.h * 3);
  for (size_t i = 0; i < size_t(p.w) * p.h; i++)
  {
    for (size_t c = 0; c < 3; c++)
      v[i * 3 + c] = p.rgba[i * 4 + (alpha ? 3 : c)];
  }
  return v;
}

// The half on the processor: corrections, transparency, mipmaps, compression
static std::vector<u8> Finish(Job* j)
{
  const u32 w = j->original.w, h = j->original.h;
  const size_t n = size_t(w) * h * 16;
  Fix(Channels(j->original, false), &j->color, w, h, j->ex, j->ey);
  const bool own_alpha = j->has_alpha && !j->gray;
  if (own_alpha)
    Fix(Channels(j->original, true), &j->alpha, w, h, j->ex, j->ey);
  std::vector<u8> rgba(n * 4);
  for (size_t i = 0; i < n; i++)
  {
    const u8* c = &j->color[i * 3];
    if (j->gray)
    {
      std::memset(&rgba[i * 4], (c[0] + c[1] + c[2] + 1) / 3, 4);
      continue;
    }
    std::memcpy(&rgba[i * 4], c, 3);
    const u8* a = own_alpha ? &j->alpha[i * 3] : nullptr;
    rgba[i * 4 + 3] = a ? u8((a[0] + a[1] + a[2] + 1) / 3) : 255;
  }
  std::vector<u8> dds;
  EncodeDds(rgba, w * 4, h * 4, j->mips, &dds);
  return dds;
}

// The half on the graphics chip: the picture in pieces, each with the pixels around it
static bool Upscale(Gpu* gpu, const std::vector<u8>& rgb, u32 w, u32 h, Edge ex, Edge ey, std::vector<u8>* out,
                    Result* r, const std::function<bool()>& next)
{
  constexpr u32 kCore = Gpu::kCore, kPad = Gpu::kPad, kTile = Gpu::kTile;
  out->resize(size_t(w) * h * 48);
  std::vector<u8> in(size_t(kTile) * kTile * 3), big(size_t(kTile) * kTile * 64);
  for (u32 ty = 0; ty < h; ty += kCore)
  {
    for (u32 tx = 0; tx < w; tx += kCore)
    {
      const u32 cw = std::min(kCore, w - tx), ch = std::min(kCore, h - ty), pw = cw + 2 * kPad, ph = ch + 2 * kPad;
      for (u32 y = 0; y < ph; y++)
      {
        const size_t sy = size_t(ey(int(ty + y) - int(kPad)));
        for (u32 x = 0; x < pw; x++)
          std::memcpy(&in[(size_t(y) * pw + x) * 3], &rgb[(sy * w + size_t(ex(int(tx + x) - int(kPad)))) * 3], 3);
      }
      double ms = 0;
      if (!gpu->Run(in.data(), pw, ph, big.data(), &ms, &r->error))
        return false;
      r->tiles++;
      r->gpu_seconds += ms / 1000;
      r->tile_ms_max = std::max(r->tile_ms_max, ms);
      for (u32 y = 0; y < ch * 4; y++)
      {
        const u8* s = &big[(size_t(y + kPad * 4) * pw * 4 + kPad * 4) * 4];
        u8* d = &(*out)[(size_t(ty * 4 + y) * w * 4 + tx * 4) * 3];
        for (u32 x = 0; x < cw * 4; x++)
          std::memcpy(d + x * 3, s + x * 4, 3);
      }
      if (!next())
        return false;
    }
  }
  return true;
}

static u32 TileCount(u32 w, u32 h)
{
  return ((w + Gpu::kCore - 1) / Gpu::kCore) * ((h + Gpu::kCore - 1) / Gpu::kCore);
}

Result EnhanceFolder(const Host& host, const std::string& src, const std::string& dst, u64 max_bytes, u64 min_free,
                     Progress* progress, bool keep_source)
{
  Result r;
  const double start = Now();
  std::vector<std::pair<std::string, Name>> work;
  u64 tiles = 0;
  for (const std::string& file : host.list(src, ".png"))
  {
    const std::string name = file.substr(0, file.size() - 4);
    Name n;
    if (!ParseName(name, &n) || !Wanted(n))
      continue;
    if (host.exists(dst + name + ".dds"))
    {
      if (!keep_source)
        host.remove(src + file);  // done already (stopped between writing and deleting)
      continue;
    }
    work.emplace_back(name, n);
    tiles += TileCount(n.w, n.h);
  }
  r.found = u32(work.size());
  progress->total = r.found;
  if (work.empty())
  {
    progress->fraction = 1;
    return r;
  }
  std::atomic<u64> used{host.folder_size(dst)}, written{0};
  const u64 free_at_start = host.free_space(dst);
  Gpu gpu;
  if (!gpu.Init(&r.error))
  {
    r.left = r.found;
    return r;
  }

  // finished answers go to a few helpers: corrections and compression are the slow part on the processor
  std::mutex lock;
  std::condition_variable wake;
  std::deque<Job> queue;
  bool closing = false;
  std::atomic<u32> bad{0};
  const auto helper = [&] {
    while (true)
    {
      Job j;
      {
        std::unique_lock l(lock);
        wake.wait(l, [&] { return closing || !queue.empty(); });
        if (queue.empty())
          return;
        j = std::move(queue.front());
        queue.pop_front();
      }
      wake.notify_all();
      const std::vector<u8> dds = Finish(&j);
      if (host.write(dst + j.name + ".dds", dds.data(), dds.size()))
      {
        used += dds.size(), written += dds.size();
        if (!keep_source)
          host.remove(src + j.name + ".png");
        progress->done++;
      }
      else
      {
        bad++;
      }
    }
  };
  std::vector<std::thread> helpers;
  for (u32 i = 0; i < std::clamp(std::thread::hardware_concurrency(), 3u, 6u) - 1; i++)
    helpers.emplace_back(helper);

  u64 tiles_done = 0;
  const auto next = [&] {
    tiles_done++;
    progress->fraction = std::min(0.99f, float(tiles_done) / float(std::max<u64>(1, tiles)));
    return !progress->cancel.load();
  };
  for (const auto& [name, n] : work)
  {
    if (progress->cancel)
      break;
    const u64 most = u64(n.w) * n.h * 16 * 4 / 3;  // its size as DXT5 with mipmaps
    if (used + most > max_bytes || free_at_start < written + most + min_free)
    {
      r.full = true;
      break;
    }
    Job j;
    j.name = name;
    j.mips = n.mips;
    if (!host.load_png(src + name + ".png", &j.original) || j.original.w != n.w || j.original.h != n.h)
    {
      host.remove(src + name + ".png");  // cut off while it was saved: the game saves it again
      bad++;
      continue;
    }
    const Picture& p = j.original;
    j.gray = true;
    for (size_t i = 0; i < p.rgba.size(); i += 4)
    {
      const u8* c = &p.rgba[i];
      j.has_alpha |= c[3] < 255;
      j.gray &= c[0] == c[3] && c[1] == c[3] && c[2] == c[3];
    }
    j.gray &= j.has_alpha;
    j.ex = {int(p.w), Repeats(p, true)};
    j.ey = {int(p.h), Repeats(p, false)};
    if (!Upscale(&gpu, Channels(p, false), p.w, p.h, j.ex, j.ey, &j.color, &r, next))
      break;
    if (j.has_alpha && !j.gray)
    {
      tiles += TileCount(p.w, p.h);
      if (!Upscale(&gpu, Channels(p, true), p.w, p.h, j.ex, j.ey, &j.alpha, &r, next))
        break;
    }
    {
      std::unique_lock l(lock);
      wake.wait(l, [&] { return queue.size() < 4; });  // keeps the memory small
      queue.push_back(std::move(j));
    }
    wake.notify_all();
  }
  {
    std::lock_guard l(lock);
    closing = true;
  }
  wake.notify_all();
  for (auto& t : helpers)
    t.join();
  r.stopped = progress->cancel;
  r.enhanced = progress->done;
  r.bad = bad;
  r.left = r.found - r.enhanced - r.bad;
  r.bytes = written;
  r.seconds = Now() - start;
  progress->fraction = 1;
  return r;
}

std::vector<u8> TestPicture()
{
  // smooth colour, hard edges and fine noise; whole numbers only
  constexpr u32 n = Gpu::kTile;
  std::vector<u8> v(size_t(n) * n * 3);
  u32 seed = 12345;
  for (u32 y = 0; y < n; y++)
  {
    for (u32 x = 0; x < n; x++)
    {
      seed = seed * 1103515245u + 12345u;
      const u32 noise = (seed >> 16) % 24, check = ((x / 9 + y / 9) & 1) * 60, ring = ((x * x + y * y) / 300 & 1) * 50;
      u8* p = &v[(size_t(y) * n + x) * 3];
      p[0] = u8(std::min(255u, x + check + noise));
      p[1] = u8(std::min(255u, y + ring + noise));
      p[2] = u8(std::min(255u, (x + y) / 2 + check / 2 + ring));
    }
  }
  return v;
}

std::vector<Check> SelfTest(const Host& host, const std::string& folder, const std::string& place, u64 need_free,
                            Progress* progress)
{
  std::vector<Check> out;
  const auto add = [&](const char* name, bool ok, std::string detail) {
    out.push_back({name, std::move(detail), ok});
    if (progress)
      progress->fraction = std::min(1.f, float(out.size()) / 5);
  };
  constexpr u32 n = Gpu::kTile;
  std::vector<u8> big(size_t(n) * n * 64);
  std::string error;
  {
    Gpu gpu;
    const bool ready = gpu.Init(&error);
    add("Graphics", ready, ready ? gpu.Describe() : error);
    if (ready)
    {
      const std::vector<u8> in = TestPicture();
      std::vector<double> times;
      bool ran = true;
      for (int i = 0; i < 12 && ran; i++)
      {
        double ms = 0;
        ran = gpu.Run(in.data(), n, n, big.data(), &ms, &error);
        times.push_back(ms);
      }
      int worst = 0, off = 0, count = 0;
      for (u32 y = 0; y < n * 4; y += 24)
      {
        for (u32 x = 0; x < n * 4; x += 24)
        {
          for (u32 c = 0; c < 3; c++, count++)
          {
            const int d = std::abs(int(big[(size_t(y) * n * 4 + x) * 4 + c]) - int(k_test_answer[count]));
            worst = std::max(worst, d);
            off += d > 2;
          }
        }
      }
      add("AI Model", ran && worst <= 6 && off * 50 <= count,
          ran ? Text("%d of %d answers right, largest difference %d", count - off, count, worst) : error);
      if (ran)
      {
        std::sort(times.begin(), times.end());
        const double median = times[times.size() / 2];
        // 250 textures of a real game were about 840 pieces
        add("Speed", times.back() < 1000,
            Text("%.1f ms a piece, longest %.1f ms: about %.0f seconds for 250 textures", median, times.back(),
                 median * 0.84));
      }
    }
  }
  {
    // smooth colours and soft transparency must come back nearly unchanged
    std::vector<u8> px(64 * 64 * 4), dds;
    for (u32 i = 0; i < 64 * 64; i++)
    {
      const u32 x = i % 64, y = i / 64;
      px[i * 4] = u8(x * 4), px[i * 4 + 1] = u8(y * 4), px[i * 4 + 2] = u8(128 + x), px[i * 4 + 3] = u8(x * 2 + y * 2);
    }
    EncodeDds(px, 64, 64, true, &dds);
    double sq = 0;
    for (u32 b = 0; b < 256; b++)
    {
      u8 got[64];
      DecodeBlock(&dds[128 + b * 16], true, got);
      for (u32 i = 0; i < 16; i++)
      {
        const size_t at = ((b / 16 * 4 + i / 4) * 64 + b % 16 * 4 + i % 4) * 4;
        for (u32 c = 0; c < 4; c++)
        {
          const double d = double(got[i * 4 + c]) - px[at + c];
          sq += d * d;
        }
      }
    }
    const double rms = std::sqrt(sq / (64 * 64 * 4));
    add("Compression", rms < 6 && dds.size() == 128 + 16 * (256 + 64 + 16 + 4 + 1),
        Text("average difference %.1f of 255, %d bytes", rms, int(dds.size())));
  }
  {
    const std::string file = folder + "self-test.bin";
    const u64 free_bytes = host.free_space(folder);
    const bool written = host.write(file, big.data(), big.size()) && host.exists(file);
    host.remove(file);
    add("Storage", written && !host.exists(file) && free_bytes > need_free,
        Text("%s: %s, %.1f GB free, %.1f needed", place.c_str(), written ? "can be written" : "could NOT be written",
             double(free_bytes) / 1073741824.0, double(need_free) / 1073741824.0));
  }
  return out;
}
}  // namespace GvEnhance
