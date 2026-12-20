// Copyright (c) 2026 Skitzelles - part of Dolphin for Game Vault. Licensed like the rest of Dolphin
// SPDX-License-Identifier: GPL-2.0-or-later
//
// Game Vault's AI Enhance in Dolphin: a game's textures are saved while it runs, and the next time it starts the new
// ones are made four times larger by an AI model on the console itself (Engine.h). Off until the player turns it on
// for a game. The textures are on a drive with a Game Vault folder ("X:\Game Vault\ai enhance\GameCube, Wii"), so that
// they fit and move with the drive, or on the Dev storage, or in <user>/GvEnhance, whichever has room (Feature.cpp,
// ChoosePlace). The player's own texture packs always win:
//   New/<game ID>/   saved, not enhanced yet        Pack/<game ID>/  enhanced, used by the game
//   settings.ini     the games it is on for, and which tests already ran
#pragma once

#include <atomic>
#include <functional>
#include <string>
#include <vector>

#include "Common/CommonTypes.h"
#include "VideoCommon/GvEnhance/Engine.h"

namespace GvEnhance
{
// in a test build every console runs the self-test once and each game's speed is compared once, by themselves
constexpr bool kTestBuild = false;
constexpr const char* kVersion = "1";  // of the model and the corrections; also "which tests already ran"

// main.cpp: where the report lines go (Game Vault sends that log with a problem report), and the app's memory
void SetHost(std::function<void(const std::string&)> log, std::function<u32()> memory_mb);
void Log(const std::string& line);

enum class Place
{
  App,  // the 30 GB all of the apps share
  Dev,  // the Dev storage, where apps are installed
  Drive,
};

// ---- before a game starts (main thread)
void BeginGame(const std::string& id, const std::string& title);  // reads whether it is on for this game
bool WorkWaiting();                                               // new textures, or a self-test to run
void StartWork();                                                 // on its own thread; then poll GetWork()
void SkipWork();
struct Work
{
  bool running = false, testing = false, moving = false;
  bool no_room = false;  // the storage is too full to enhance (more)
  u32 total = 0, done = 0;
  float fraction = 0;
  double seconds = 0;
  std::string title;
  std::vector<Check> checks;  // of the self-test, when it ran
  Result result;
};
Work GetWork();
void FinishWork();  // waits for the thread, and writes the report

// the progress screen needs a picture, but not the game's shaders (about 30 s of work on a Series X)
inline std::atomic<bool> g_screen_only{false};

// ---- while a game runs
void BeginPlay();         // right before it starts: saving new textures can begin
bool On();                // for this game
bool PackOn();            // and it has enhanced textures
bool ShowingOriginal();   // compare: the game's own textures for now
void ShowOriginal(bool);  // any thread
bool TakeRefresh();       // video thread: true once after a switch (the texture cache must start over)
std::string PackFolder();
bool Prefetch();   // small enough to load all of it at the start
void CountPink();  // a frame without its picture (TextureCacheBase.cpp): the report says how many
void CountUsed();  // an enhanced texture was put on screen

// video thread: is this new texture one to save? Then Capture() with its pixels (copied; saved on another thread)
bool WantsCapture(u32 w, u32 h, u32 format);
void Capture(const std::string& name, const u8* rgba, u32 w, u32 h, u32 row_pixels);

// main thread, as often as it likes: speed (1 = full), frames per second; playing = not paused, no menu open
void Tick(bool playing, double speed, double fps);
void EndGame();

// ---- the menu (video thread)
struct Status
{
  bool on = false, comparing = false, showing_original = false, test_next_start = false;
  bool has_game = false;
  u32 ready = 0, waiting = 0;
  u64 pack_bytes = 0;
  bool no_room = false;
  Place place = Place::App;
  char letter = 0;  // of the drive
  std::string last_compare;  // "" = not compared yet
  bool last_compare_ok = false;
};
Status GetStatus();
void SetOn(bool on);
void RequestTests();  // compares the speed now (if there is a pack) and runs the self-test at the next start
void DeletePack();
}  // namespace GvEnhance
