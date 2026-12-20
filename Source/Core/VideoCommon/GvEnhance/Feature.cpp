// Copyright (c) 2026 Skitzelles - part of Dolphin for Game Vault. Licensed like the rest of Dolphin
// SPDX-License-Identifier: GPL-2.0-or-later

#include "VideoCommon/GvEnhance/Feature.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <unordered_set>
#include <utility>

#include <fmt/format.h>

#include "Common/FileSearch.h"
#include "Common/FileUtil.h"
#include "Common/IOFile.h"
#include "Common/Image.h"
#include "Common/IniFile.h"
#include "Common/Logging/Log.h"
#include "Common/StringUtil.h"

#include "UICommon/ImGuiMenu/GvLang.h"

#include "VideoCommon/OnScreenDisplay.h"

namespace GvEnhance
{
constexpr u64 kMB = 1024 * 1024;
constexpr u64 kMaxPack = 1536 * kMB;      // of one game
constexpr u64 kMinFree = 2048 * kMB;      // storage that stays free
constexpr u64 kPrefetchUpTo = 400 * kMB;  // bigger packs load piece by piece while playing
constexpr u32 kMaxTextures = 6000;        // of one game: one that makes new ones forever must stop somewhere

static std::function<void(const std::string&)> s_log;
static std::function<u32()> s_memory_mb;

static std::string s_id, s_title, s_pack, s_new;  // of the running game; set only while none runs
static std::atomic<bool> s_on{false}, s_pack_on{false}, s_original{false}, s_refresh{false}, s_prefetch{false};
static std::atomic<u32> s_used{0}, s_ready{0};
static std::atomic<u64> s_pack_bytes{0};

static std::string Root()
{
  return File::GetUserPath(D_USER_IDX) + "GvEnhance/";
}

void SetHost(std::function<void(const std::string&)> log, std::function<u32()> memory_mb)
{
  s_log = std::move(log);
  s_memory_mb = std::move(memory_mb);
}

void Log(const std::string& line)
{
  if (s_log)
    s_log(line);
}

static u32 MemoryMB()
{
  return s_memory_mb ? s_memory_mb() : 0;
}

// ---------------------------------------------------------------------------------------------------------------
// settings.ini

static std::mutex s_ini_lock;

static std::string Setting(const char* section, const std::string& key)
{
  std::lock_guard l(s_ini_lock);
  Common::IniFile ini;
  ini.Load(Root() + "settings.ini");
  std::string v;
  ini.GetOrCreateSection(section)->Get(key, &v);
  return v;
}

static void SetSetting(const char* section, const std::string& key, const std::string& value)
{
  std::lock_guard l(s_ini_lock);
  File::CreateFullPath(Root());
  Common::IniFile ini;
  ini.Load(Root() + "settings.ini");
  if (value.empty())
    ini.GetOrCreateSection(section)->Delete(key);
  else
    ini.GetOrCreateSection(section)->Set(key, value);
  ini.Save(Root() + "settings.ini");
}

// ---------------------------------------------------------------------------------------------------------------
// files for the engine

static bool WriteWhole(const std::string& path, const void* data, size_t size)
{
  const std::string part = path + ".part";
  {
    File::IOFile f(part, "wb");
    if (!f.IsOpen() || !f.WriteBytes(data, size) || !f.Close())
    {
      File::Delete(part, File::IfAbsentBehavior::NoConsoleWarning);
      return false;
    }
  }
  File::Delete(path, File::IfAbsentBehavior::NoConsoleWarning);
  return File::Rename(part, path);
}

static std::vector<std::string> Names(const std::string& dir, const std::string& ext)
{
  std::vector<std::string> out;
  if (!File::IsDirectory(dir))
    return out;
  for (const std::string& path : Common::DoFileSearch({dir}, {ext}, false))
    out.push_back(path.substr(path.find_last_of("/\\") + 1));
  return out;
}

static Host MakeHost()
{
  Host h;
  h.load_png = [](const std::string& path, Picture* out) {
    std::string bytes;
    Common::UniqueBuffer<u8> px;
    if (!File::ReadFileToString(path, bytes) ||
        !Common::LoadPNG({reinterpret_cast<const u8*>(bytes.data()), bytes.size()}, &px, &out->w, &out->h))
    {
      return false;
    }
    out->rgba.assign(px.data(), px.data() + px.size());
    return out->rgba.size() == size_t(out->w) * out->h * 4;
  };
  h.write = WriteWhole;
  h.exists = [](const std::string& path) { return File::Exists(path); };
  h.remove = [](const std::string& path) { File::Delete(path, File::IfAbsentBehavior::NoConsoleWarning); };
  h.list = Names;
  h.folder_size = [](const std::string& dir) {
    u64 n = 0;
    for (const std::string& name : Names(dir, ".dds"))
      n += File::GetSize(dir + name);
    return n;
  };
  h.free_space = [](const std::string& dir) {
    ULARGE_INTEGER avail = {};
    return GetDiskFreeSpaceExW(UTF8ToWString(dir).c_str(), &avail, nullptr, nullptr) ? u64(avail.QuadPart) : u64(0);
  };
  return h;
}

// ---------------------------------------------------------------------------------------------------------------
// saving new textures: the video thread only copies the pixels, this thread writes the PNG

struct Shot
{
  std::string path;
  u32 w = 0, h = 0;
  std::vector<u8> rgba;
};
static std::mutex s_shot_lock;
static std::condition_variable s_shot_wake;
static std::deque<Shot> s_shots;
static bool s_shot_stop = false;
static std::thread s_shot_thread;
static std::unordered_set<std::string> s_known;  // video thread: saved, enhanced, or looked at and left
static std::atomic<u32> s_saved{0}, s_waiting{0}, s_save_errors{0};

static void SaveShots()
{
  while (true)
  {
    Shot s;
    {
      std::unique_lock l(s_shot_lock);
      s_shot_wake.wait(l, [] { return s_shot_stop || !s_shots.empty(); });
      if (s_shots.empty())
        return;
      s = std::move(s_shots.front());
      s_shots.pop_front();
    }
    if (Flat(s.rgba.data(), size_t(s.w) * s.h))
      continue;
    if (Common::SavePNG(s.path, s.rgba.data(), Common::ImageByteFormat::RGBA, s.w, s.h, s.w * 4, 1))
      s_saved++, s_waiting++;
    else
      s_save_errors++;
  }
}

static void StopSaving()
{
  {
    std::lock_guard l(s_shot_lock);
    s_shot_stop = true;
  }
  s_shot_wake.notify_all();
  if (s_shot_thread.joinable())
    s_shot_thread.join();
  s_shot_stop = false;
}

static void StartSaving()
{
  StopSaving();
  File::CreateFullPath(s_new);
  s_known.clear();
  for (const std::string& n : Names(s_new, ".png"))
    s_known.insert(n.substr(0, n.size() - 4));
  for (const std::string& n : Names(s_pack, ".dds"))
    s_known.insert(n.substr(0, n.size() - 4));
  s_shot_thread = std::thread(SaveShots);
}

bool WantsCapture(u32 w, u32 h, u32 format)
{
  return s_on && s_shot_thread.joinable() && w <= 1024 && h <= 1024 && Wanted({w, h, format, false});
}

void Capture(const std::string& name, const u8* rgba, u32 w, u32 h, u32 row_pixels)
{
  Name n;
  if (s_known.size() >= kMaxTextures || !ParseName(name, &n) || n.w != w || n.h != h || s_known.count(name))
    return;
  Shot s{s_new + name + ".png", w, h, std::vector<u8>(size_t(w) * h * 4)};
  for (u32 y = 0; y < h; y++)
    std::copy_n(rgba + size_t(y) * row_pixels * 4, size_t(w) * 4, s.rgba.begin() + std::ptrdiff_t(size_t(y) * w * 4));
  {
    std::lock_guard l(s_shot_lock);
    if (s_shots.size() >= 256)
      return;  // the storage is busy: this one is saved the next time the game uses it
    s_shots.push_back(std::move(s));
  }
  s_known.insert(name);
  s_shot_wake.notify_one();
}

// ---------------------------------------------------------------------------------------------------------------
// before a game

static void ReadPack()
{
  const Host h = MakeHost();
  s_ready = u32(Names(s_pack, ".dds").size());
  s_pack_bytes = h.folder_size(s_pack);
  s_pack_on = s_on && s_ready > 0;
  s_prefetch = s_pack_bytes <= kPrefetchUpTo;
}

static bool TestDue()
{
  return (kTestBuild && Setting("Tests", "SelfTest") != kVersion) || Setting("Tests", "Asked") == "1";
}

struct Session
{
  struct Side
  {
    double seconds = 0, speed = 0, fps = 0, worst = 9;
    void Add(double s, double v, double f)
    {
      seconds += s, speed += v * s, fps += f * s;
      worst = std::min(worst, v);
    }
    double Speed() const { return seconds > 0 ? speed / seconds * 100 : 0; }
    double Fps() const { return seconds > 0 ? fps / seconds : 0; }
  };
  Side all, side[2];  // the whole time; the comparison: [0] the game's own textures, [1] enhanced
  double playing = 0, phase_time = 0;
  int phase = -1;  // of the comparison, -1 = not running
  u32 memory_max = 0, used_before = 0;
  std::chrono::steady_clock::time_point last{};
  bool started = false;
};
static Session s_session;
static std::atomic<bool> s_compare_asked{false}, s_comparing{false}, s_test_asked{false};
static std::mutex s_compare_lock;
static std::string s_last_compare;
static bool s_last_compare_ok = false;

void BeginGame(const std::string& id, const std::string& title)
{
  EndGame();
  s_id = id;
  s_title = title;
  s_pack = Root() + "Pack/" + id + "/";
  s_new = Root() + "New/" + id + "/";
  s_on = !id.empty() && Setting("Games", id) == "1";
  s_original = s_refresh = s_comparing = s_compare_asked = false;
  s_used = s_saved = s_save_errors = 0;
  s_session = {};
  {
    std::lock_guard l(s_compare_lock);
    s_last_compare.clear();
  }
  if (id.empty())
  {
    s_ready = s_waiting = 0;
    s_pack_on = false;
    return;
  }
  ReadPack();
  s_waiting = u32(Names(s_new, ".png").size());
  if (!s_on)
    return;
  Log(fmt::format("== {} ({}): AI Enhance is on, {} enhanced textures ({} MB), {} new ones waiting", title, id,
                  s_ready.load(), s_pack_bytes / kMB, s_waiting.load()));
}

static std::thread s_work_thread;
static std::mutex s_work_lock;
static Progress s_progress, s_test_progress;
static std::vector<Check> s_checks;
static Result s_result;
static std::atomic<bool> s_work_running{false}, s_testing{false};
static std::chrono::steady_clock::time_point s_work_start;

bool WorkWaiting()
{
  return s_on && (s_waiting > 0 || TestDue());
}

void StartWork()
{
  FinishWork();
  s_progress.total = s_progress.done = 0;
  s_progress.fraction = s_test_progress.fraction = 0;
  s_progress.cancel = false;
  s_checks.clear();
  s_result = {};
  s_testing = TestDue();
  s_work_running = true;
  s_work_start = std::chrono::steady_clock::now();
  s_work_thread = std::thread([] {
    const Host host = MakeHost();
    File::CreateFullPath(s_pack);
    File::CreateFullPath(s_new);
    bool usable = true;
    if (s_testing)
    {
      std::vector<Check> checks = SelfTest(host, s_pack, &s_test_progress);
      usable = checks.size() > 1 && checks[0].passed && checks[1].passed;  // wrong answers may not become textures
      std::lock_guard l(s_work_lock);
      s_checks = std::move(checks);
    }
    s_testing = false;
    if (usable && !s_progress.cancel)
    {
      Result r = EnhanceFolder(host, s_new, s_pack, kMaxPack, kMinFree, &s_progress);
      std::lock_guard l(s_work_lock);
      s_result = std::move(r);
    }
    s_work_running = false;
  });
}

void SkipWork()
{
  s_progress.cancel = true;
}

Work GetWork()
{
  Work w;
  std::lock_guard l(s_work_lock);
  w.running = s_work_running;
  w.testing = s_testing;
  w.total = s_progress.total;
  w.done = s_progress.done;
  w.fraction = w.testing ? s_test_progress.fraction : s_progress.fraction;
  w.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - s_work_start).count();
  w.title = s_title;
  w.checks = s_checks;
  w.result = s_result;
  return w;
}

void FinishWork()
{
  if (!s_work_thread.joinable())
    return;
  s_work_thread.join();
  const Result& r = s_result;
  if (!s_checks.empty())
  {
    u32 passed = 0;
    for (const Check& c : s_checks)
    {
      Log(fmt::format("  {}  {}: {}", c.passed ? "PASS" : "FAIL", c.name, c.detail));
      passed += c.passed;
    }
    Log(fmt::format("SELF-TEST {}: {} of {} passed", passed == s_checks.size() ? "PASSED" : "FAILED", passed,
                    s_checks.size()));
    SetSetting("Tests", "SelfTest", kVersion);
    SetSetting("Tests", "Asked", "");
    s_test_asked = false;
  }
  if (r.found)
  {
    Log(fmt::format("  {}  Enhancing: {} of {} textures, {} unreadable, {} left{}{}, {:.1f} s (graphics chip {:.1f} s "
                    "for {} pieces, longest {:.0f} ms), {} MB written, memory {} MB{}",
                    r.error.empty() && !r.bad && (r.stopped || r.full || !r.left) ? "PASS" : "FAIL", r.enhanced,
                    r.found, r.bad, r.left, r.stopped ? " (skipped by the player)" : "",
                    r.full ? " (storage limit)" : "", r.seconds, r.gpu_seconds, r.tiles, r.tile_ms_max, r.bytes / kMB,
                    MemoryMB(), r.error.empty() ? "" : ", error: " + r.error));
  }
  ReadPack();
  s_waiting = u32(Names(s_new, ".png").size());
}

// ---------------------------------------------------------------------------------------------------------------
// while a game runs

bool On()
{
  return s_on;
}
bool PackOn()
{
  return s_pack_on;
}
bool ShowingOriginal()
{
  return s_original;
}
void ShowOriginal(bool original)
{
  if (s_original.exchange(original) != original)
    s_refresh = true;
}
bool TakeRefresh()
{
  return s_refresh.exchange(false);
}
std::string PackFolder()
{
  return s_pack;
}
bool Prefetch()
{
  return s_prefetch;
}
void CountUsed()
{
  s_used++;
}

constexpr int kPhases = 6;             // original, enhanced, original, ...
constexpr double kPhaseSeconds = 8;    // each, the first 3 of them not counted (the textures load again)
constexpr double kCompareAfter = 90;   // seconds of play before the automatic comparison

static void FinishCompare()
{
  Session& s = s_session;
  const double before = s.side[0].Speed(), after = s.side[1].Speed();
  const u32 used = s_used - s.used_before;
  // a game that does not hold full speed by itself may go up and down by a few percent between two looks
  const bool ok = used > 0 && after >= before - 4;
  std::string text = fmt::format("original {:.1f}% ({:.1f} fps), enhanced {:.1f}% ({:.1f} fps)", before,
                                 s.side[0].Fps(), after, s.side[1].Fps());
  Log(fmt::format("  {}  Speed in {}: {}, worst second {:.0f}% / {:.0f}%, {} enhanced textures shown, memory {} MB",
                  ok ? "PASS" : "FAIL", s_title, text, s.side[0].worst * 100, s.side[1].worst * 100, used, MemoryMB()));
  OSD::AddMessage(ok ? GvT("AI Enhance Speed Test: Passed") : GvT("AI Enhance Speed Test: Slower Than Normal"), 8000,
                  ok ? OSD::Color::GREEN : OSD::Color::YELLOW);
  SetSetting("Compared", s_id, kVersion);
  {
    std::lock_guard l(s_compare_lock);
    s_last_compare = std::move(text);
    s_last_compare_ok = ok;
  }
  s.phase = -1;
  s_comparing = false;
  ShowOriginal(false);
}

void Tick(bool playing, double speed, double fps)
{
  Session& s = s_session;
  const auto now = std::chrono::steady_clock::now();
  if (!s_on)
    return;
  if (!s.started)
  {
    s.started = true;
    s.last = now;
    return;
  }
  const double dt = std::chrono::duration<double>(now - s.last).count();
  if (dt < 1)
    return;
  s.last = now;
  if (!playing || dt > 5)
    return;
  s.playing += dt;
  if (s.playing < 20)
    return;  // the first loading screens
  s.memory_max = std::max(s.memory_max, MemoryMB());
  if (s.phase < 0)
  {
    s.all.Add(dt, speed, fps);
    static std::string s_compared_id;  // read the file once per game, not every second
    static bool s_compared = false;
    if (s_compared_id != s_id)
      s_compared_id = s_id, s_compared = Setting("Compared", s_id) == kVersion;
    const bool by_itself = kTestBuild && !s_compared && s.playing > kCompareAfter;
    if (!s_pack_on || !(by_itself || s_compare_asked.exchange(false)))
      return;
    s_compared = true;
    s.phase = 0;
    s.phase_time = 0;
    s.side[0] = s.side[1] = {};
    s.used_before = s_used;
    s_comparing = true;
    ShowOriginal(true);
    OSD::AddMessage(GvT("AI Enhance Speed Test: Keep Playing, About 50 Seconds"), 6000);
    return;
  }
  s.phase_time += dt;
  if (s.phase_time > 3)
    s.side[s.phase & 1].Add(dt, speed, fps);
  if (s.phase_time < kPhaseSeconds)
    return;
  s.phase_time = 0;
  if (++s.phase >= kPhases)
    FinishCompare();
  else
    ShowOriginal((s.phase & 1) == 0);
}

void EndGame()
{
  StopSaving();
  if (s_session.playing > 0)
  {
    const Session& s = s_session;
    Log(fmt::format("  INFO  Played {:.0f} s: speed {:.1f}%, worst second {:.0f}%, {:.1f} fps, {} enhanced textures "
                    "shown, {} new ones saved{}, memory up to {} MB",
                    s.playing, s.all.Speed(), s.all.seconds > 0 ? s.all.worst * 100 : 0, s.all.Fps(), s_used.load(),
                    s_saved.load(), s_save_errors ? fmt::format(" ({} could not be saved)", s_save_errors.load()) : "",
                    s.memory_max));
  }
  s_session = {};
}

// ---------------------------------------------------------------------------------------------------------------
// the menu

Status GetStatus()
{
  Status st;
  st.has_game = !s_id.empty();
  st.on = s_on;
  st.comparing = s_comparing;
  st.showing_original = s_original;
  st.ready = s_ready;
  st.waiting = s_waiting;
  st.pack_bytes = s_pack_bytes;
  st.test_next_start = s_test_asked;
  std::lock_guard l(s_compare_lock);
  st.last_compare = s_last_compare;
  st.last_compare_ok = s_last_compare_ok;
  return st;
}

void BeginPlay()
{
  if (s_on && !s_shot_thread.joinable())
    StartSaving();
}

void SetOn(bool on)
{
  if (s_id.empty() || s_on == on)
    return;
  SetSetting("Games", s_id, on ? "1" : "");
  s_on = on;
  Log(fmt::format("== {} ({}): AI Enhance turned {} by the player", s_title, s_id, on ? "on" : "off"));
  if (on)
    BeginPlay();
  else
    StopSaving();
  ReadPack();
  s_original = false;
  s_refresh = true;
}

void RequestTests()
{
  SetSetting("Tests", "Asked", "1");
  s_test_asked = true;
  if (s_pack_on && !s_comparing)
    s_compare_asked = true;
}

void DeletePack()
{
  if (s_id.empty())
    return;
  s_pack_on = false;
  s_refresh = true;
  const bool saving = s_shot_thread.joinable();
  StopSaving();
  File::DeleteDirRecursively(s_pack);
  File::DeleteDirRecursively(s_new);
  SetSetting("Compared", s_id, "");
  s_ready = s_waiting = 0;
  s_pack_bytes = 0;
  Log(fmt::format("== {} ({}): enhanced textures deleted by the player", s_title, s_id));
  if (saving)
    StartSaving();
}
}  // namespace GvEnhance
