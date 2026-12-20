// Copyright (c) 2026 Skitzelles - part of Dolphin for Game Vault. Licensed like the rest of Dolphin
// SPDX-License-Identifier: GPL-2.0-or-later
// AI Enhance as a PC program:  test.exe <folder with .png textures> <folder for the .dds files>   (build_test.bat)
#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include "VideoCommon/GvEnhance/Engine.h"
using namespace GvEnhance;
namespace fs = std::filesystem;
static thread_local Microsoft::WRL::ComPtr<IWICImagingFactory> wic;
static bool Png(const std::string& p, Picture* o)
{
  if (!wic) { CoInitializeEx(nullptr, COINIT_MULTITHREADED); CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)); }
  Microsoft::WRL::ComPtr<IWICBitmapDecoder> d; Microsoft::WRL::ComPtr<IWICBitmapFrameDecode> f; Microsoft::WRL::ComPtr<IWICFormatConverter> c;
  if (FAILED(wic->CreateDecoderFromFilename(fs::u8path(p).c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &d)) || FAILED(d->GetFrame(0, &f))) return false;
  wic->CreateFormatConverter(&c); c->Initialize(f.Get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom);
  c->GetSize(&o->w, &o->h); o->rgba.resize(size_t(o->w) * o->h * 4);
  return SUCCEEDED(c->CopyPixels(nullptr, o->w * 4, UINT(o->rgba.size()), o->rgba.data()));
}
int main(int, char** v)
{
  Host h;
  h.load_png = Png;
  h.write = [](const std::string& p, const void* d, size_t n) { std::ofstream f(fs::u8path(p), std::ios::binary); f.write((const char*)d, n); return f.good(); };
  h.exists = [](const std::string& p) { return fs::exists(fs::u8path(p)); };
  h.remove = [](const std::string& p) { fs::remove(fs::u8path(p)); };
  h.list = [](const std::string& d, const std::string& e) { std::vector<std::string> r; for (auto& x : fs::directory_iterator(d)) if (x.path().extension() == e) r.push_back(x.path().filename().string()); return r; };
  h.folder_size = [](const std::string& d) { u64 n = 0; for (auto& x : fs::directory_iterator(d)) n += x.file_size(); return n; };
  h.free_space = [](const std::string& d) { return u64(fs::space(d).available); };
  Progress p;
  for (auto& c : SelfTest(h, v[2], "PC", 0, &p)) printf("%s  %s: %s\n", c.passed ? "PASS" : "FAIL", c.name, c.detail.c_str());
  Progress q;
  const Result r = EnhanceFolder(h, v[1], v[2], u64(4) << 30, u64(1) << 30, &q, true);
  printf("found %u, enhanced %u, bad %u, left %u, pieces %u, %.1f s (graphics %.1f s, longest %.0f ms), %.1f MB, error '%s'\n", r.found, r.enhanced, r.bad, r.left, r.tiles, r.seconds, r.gpu_seconds, r.tile_ms_max, r.bytes / 1e6, r.error.c_str());
}
