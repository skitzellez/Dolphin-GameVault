// Copyright (c) 2026 Skitzelles - part of Dolphin for Game Vault. Licensed like the rest of Dolphin
// SPDX-License-Identifier: GPL-2.0-or-later
//
// Game Vault's AI Enhance, the engine: game textures (PNG) in, four times larger ones (DDS, with mipmaps) out.
// The AI model runs as plain Direct3D 12 compute on the console's own graphics chip: no DirectML, no internet.
// Model: Real-ESRGAN "realesr-general-x4v3" by Xintao Wang and contributors, BSD-3-Clause (GvEnhance/LICENSE.txt).
// This file knows nothing about the rest of Dolphin, so it can be tested as a PC program (Tools/GameVault/enhance).
#pragma once

#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "Common/CommonTypes.h"

namespace GvEnhance
{
struct Picture
{
  u32 w = 0, h = 0;
  std::vector<u8> rgba;
};

// How the engine reaches files and pictures; the paths are UTF-8, folders end with a slash
struct Host
{
  std::function<bool(const std::string& path, Picture* out)> load_png;
  std::function<bool(const std::string& path, const void* data, size_t size)> write;  // whole file or nothing
  std::function<bool(const std::string& path)> exists;
  std::function<void(const std::string& path)> remove;
  std::function<std::vector<std::string>(const std::string& dir, const std::string& ext)> list;  // file names only
  std::function<u64(const std::string& dir)> folder_size;
  std::function<u64(const std::string& dir)> free_space;
};

struct Progress
{
  std::atomic<u32> total{0}, done{0};
  std::atomic<float> fraction{0};
  std::atomic<bool> cancel{false};
};

struct Result
{
  u32 found = 0, enhanced = 0, bad = 0, left = 0;
  u32 tiles = 0;
  double seconds = 0, gpu_seconds = 0, tile_ms_max = 0;
  u64 bytes = 0;         // written this time
  bool stopped = false;  // the player skipped it
  bool full = false;     // a storage limit was reached
  std::string error;     // the graphics chip could not do it
};

class Gpu
{
public:
  Gpu();
  ~Gpu();
  bool Init(std::string* error);
  // one picture of at most kTile x kTile: RGB bytes in, 4x larger RGBA bytes out
  bool Run(const u8* rgb, u32 w, u32 h, u8* rgba_out, double* ms, std::string* error);
  std::string Describe() const;
  static constexpr u32 kCore = 112, kPad = 16, kTile = kCore + 2 * kPad;

private:
  struct Impl;
  std::unique_ptr<Impl> m;
};

struct Name
{
  u32 w = 0, h = 0, format = 0;
  bool mips = false;
};
// "tex1_64x64_m_0123456789abcdef_14" -> its parts; false = nothing to enhance (or not a texture name)
bool ParseName(const std::string& name, Name* out);
// worth enhancing at all? (movie frames, bump maps, fonts and tiny pictures are not)
bool Wanted(const Name& n);
// one colour only
bool Flat(const u8* rgba, size_t pixels);

// Enhances every picture in src whose .dds is not in dst yet. A finished picture's PNG is deleted from src.
// max_bytes: the most the pack may take; min_free: storage that must stay free.
Result EnhanceFolder(const Host& host, const std::string& src, const std::string& dst, u64 max_bytes, u64 min_free,
                     Progress* progress, bool keep_source = false);

struct Check
{
  const char* name;  // a fixed text: the menu translates it
  std::string detail;
  bool passed = false;
};
// The self-test: the graphics chip, the model's answer against known values, speed, compression, storage
// place: the storage's name for the report; need_free: less than this and nothing could be enhanced.
std::vector<Check> SelfTest(const Host& host, const std::string& folder, const std::string& place, u64 need_free,
                            Progress* progress);

// RGBA -> a whole .dds file: DXT1 when nothing is see-through, else DXT5
void EncodeDds(const std::vector<u8>& rgba, u32 w, u32 h, bool mips, std::vector<u8>* out);
void DecodeBlock(const u8* block, bool dxt5, u8* rgba);

std::vector<u8> TestPicture();  // kTile x kTile RGB, the same on every machine

// Model.cpp, made by Tools/GameVault/enhance/make_model.py
extern const u64 k_model[];  // 16-bit floats, four in each
extern const size_t k_model_floats;
extern const u32 k_model_convs[][2];  // groups of four channels: in, out
extern const size_t k_model_conv_count;
extern const u8 k_test_answer[];  // every 24th pixel (both ways) of the model's answer to TestPicture()
}  // namespace GvEnhance
