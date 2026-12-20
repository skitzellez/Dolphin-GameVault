// Copyright (c) 2026 Skitzelles - part of Dolphin for Game Vault. Licensed like the rest of Dolphin
// SPDX-License-Identifier: GPL-2.0-or-later
//
// What the player sees of AI Enhance: the tab in the in-game menu, and the progress screen before a game.

#include "UICommon/ImGuiMenu/GvEnhanceMenu.h"

#include <algorithm>
#include <cmath>
#include <chrono>
#include <string>

#include <fmt/format.h>
#include <imgui.h>

#include <gamingdeviceinformation.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.UI.Core.h>

#include "Common/GvTestKeys.h"
#include "Common/Logging/Log.h"
#include "Common/WindowSystemInfo.h"

#include "Core/CoreTiming.h"
#include "Core/System.h"

#include "InputCommon/ControllerInterface/ControllerInterface.h"

#include "UICommon/ImGuiMenu/GvLang.h"

#include "VideoCommon/GvEnhance/Feature.h"
#include "VideoCommon/Present.h"
#include "VideoCommon/VideoBackendBase.h"
#include "VideoCommon/VideoConfig.h"

namespace GvEnhance
{
constexpr ImVec4 kGreen{0.36f, 0.85f, 0.45f, 1}, kAmber{1, 0.72f, 0.25f, 1}, kDim{0.66f, 0.71f, 0.80f, 1};

// a GvT() line with its numbers filled in
template <typename... A>
static std::string T(const char* text, const A&... a)
{
  try
  {
    return fmt::format(fmt::runtime(text), a...);
  }
  catch (const fmt::format_error&)
  {
    return text;
  }
}

// the self-test's lines (Engine.cpp): GvT("Graphics") GvT("AI Model") GvT("Speed") GvT("Compression") GvT("Storage")

// Tested on Xbox Series X and Series S: on an Xbox One the tab shows only for a player who used it already (the
// testers), so that it can be turned off and its textures deleted
bool TabOffered()
{
  static const bool series = [] {
    GAMING_DEVICE_MODEL_INFORMATION info = {};
    return SUCCEEDED(GetGamingDeviceModelInformation(&info)) &&
           (info.deviceId == GAMING_DEVICE_DEVICE_ID_XBOX_SERIES_X ||
            info.deviceId == GAMING_DEVICE_DEVICE_ID_XBOX_SERIES_X_DEVKIT ||
            info.deviceId == GAMING_DEVICE_DEVICE_ID_XBOX_SERIES_S);
  }();
  if (kTestBuild || series)
    return true;
  const Status st = GetStatus();
  return st.on || st.ready;
}

void DrawTab()
{
  const Status st = GetStatus();
  ImGui::Spacing();
  if (!st.has_game)
  {
    ImGui::TextWrapped("%s", GvT("AI Enhance works with GameCube and Wii discs."));
    return;
  }
  // a new feature, off by default: the player turns it on knowing that
  ImGui::TextColored(kAmber, "%s", GvT("New Feature: Use at Your Own Risk"));
  ImGui::PushStyleColor(ImGuiCol_Text, kDim);
  ImGui::TextWrapped("%s", GvT("AI Enhance is still being tested. It may slow down or close some games. You can turn "
                               "it off here at any time."));
  ImGui::PopStyleColor();
  ImGui::Spacing();
  bool on = st.on;
  if (ImGui::Checkbox(GvT("Enhance This Game"), &on))
    SetOn(on);
  ImGui::Spacing();
  ImGui::PushStyleColor(ImGuiCol_Text, kDim);
  ImGui::TextWrapped("%s", GvT("An AI on your console redraws this game's textures four times larger. Play as "
                               "usual: new textures are enhanced the next time the game starts."));
  ImGui::PopStyleColor();
  if (!on && !st.ready)
    return;

  ImGui::Spacing();
  ImGui::Separator();
  ImGui::Spacing();
  ImGui::TextUnformatted(T(GvT("Enhanced Textures: {} ({} MB)"), st.ready, (st.pack_bytes + 524288) >> 20).c_str());
  ImGui::TextUnformatted(T(GvT("Waiting for the Next Start: {}"), st.waiting).c_str());
  ImGui::TextUnformatted(st.place == Place::Drive ? T(GvT("Saved On: Drive {}"), fmt::format("{}:", st.letter)).c_str() :
                         st.place == Place::Dev   ? GvT("Saved On: Dev Storage") :
                                                    GvT("Saved On: App Storage"));
  if (st.no_room)
  {
    ImGui::PushStyleColor(ImGuiCol_Text, kAmber);
    ImGui::TextWrapped("%s", GvT("Not enough storage. Plug in a USB drive that has a Game Vault folder."));
    ImGui::PopStyleColor();
  }
  if (!st.last_compare.empty())
  {
    ImGui::TextUnformatted(GvT("Speed Test:"));
    ImGui::SameLine();
    ImGui::TextColored(st.last_compare_ok ? kGreen : kAmber, "%s",
                       st.last_compare_ok ? GvT("Passed") : GvT("Slower Than Normal"));
  }
  ImGui::Spacing();

  if (on && st.ready)
  {
    bool original = st.showing_original;
    ImGui::BeginDisabled(st.comparing);
    if (ImGui::Checkbox(GvT("Show Original Textures"), &original))
      ShowOriginal(original);
    ImGui::EndDisabled();
    ImGui::Spacing();
  }
  if (on)
  {
    ImGui::BeginDisabled(st.test_next_start || st.comparing);
    if (ImGui::Button(GvT("Run Tests")))
      RequestTests();
    ImGui::EndDisabled();
    if (st.comparing)
    {
      ImGui::SameLine();
      ImGui::TextColored(kDim, "%s", GvT("Testing Speed..."));
    }
    else if (st.test_next_start)
    {
      ImGui::SameLine();
      ImGui::TextColored(kDim, "%s", GvT("Finishes the Next Time This Game Starts"));
    }
  }
  if (st.ready || st.waiting)
  {
    // two presses: the second within 4 seconds
    static double asked = -10;
    const bool sure = ImGui::GetTime() - asked < 4;
    if (ImGui::Button(sure ? GvT("Press Again to Delete###gvdelete") : GvT("Delete Enhanced Textures###gvdelete")))
    {
      if (sure)
        DeletePack();
      asked = sure ? -10 : ImGui::GetTime();
    }
  }
  ImGui::Spacing();
  ImGui::PushStyleColor(ImGuiCol_Text, kDim);
  ImGui::TextWrapped("%s", GvT("AI model: Real-ESRGAN by Xintao Wang and contributors (BSD 3-Clause)"));
  ImGui::PopStyleColor();
}

static bool Pressed(const char* name)
{
  bool hit = GvTest::Pressed(name);
  for (const std::string& id : g_controller_interface.GetAllDeviceStrings())
  {
    if (id.rfind("WGInput/", 0) != 0)
      continue;
    ciface::Core::DeviceQualifier q;
    q.FromString(id);
    const auto dev = g_controller_interface.FindDevice(q);
    const auto* in = dev ? dev->FindInput(name) : nullptr;
    hit |= in && in->GetState() > 0.5;
  }
  return hit;
}

// the large font has no Japanese letters; a title that needs them gets the menu's own
static ImFont* FontFor(const std::string& s, float size)
{
  const bool plain = std::all_of(s.begin(), s.end(), [](char c) { return static_cast<unsigned char>(c) < 0xc4; });
  const auto& fonts = ImGui::GetIO().Fonts->Fonts;
  return plain && fonts.Size > 2 ? fonts[size > 48 ? 2 : 1] : ImGui::GetFont();
}

static void Centered(const std::string& s, float y, float size, ImU32 color)
{
  ImFont* font = FontFor(s, size);
  const float w = font->CalcTextSizeA(size, FLT_MAX, 0, s.c_str()).x;
  ImGui::GetWindowDrawList()->AddText(font, size, ImVec2(std::floor((ImGui::GetIO().DisplaySize.x - w) / 2), std::floor(y)), color, s.c_str());
}

// u = one pixel of a 1920x1080 screen
static void Draw(const Work& w, float u)
{
  const ImVec2 screen = ImGui::GetIO().DisplaySize;
  ImGui::SetNextWindowPos(ImVec2(0, 0));
  ImGui::SetNextWindowSize(screen);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.f);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.f);
  if (ImGui::Begin("GvEnhance", nullptr,
                   ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                       ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoBackground))
  {
    auto* dl = ImGui::GetWindowDrawList();
    const ImU32 top = IM_COL32(10, 20, 44, 255), bottom = IM_COL32(4, 7, 16, 255), blue = IM_COL32(58, 150, 255, 255),
                white = IM_COL32(245, 248, 255, 255), dim = IM_COL32(150, 166, 196, 255);
    dl->AddRectFilledMultiColor(ImVec2(0, 0), screen, top, top, bottom, bottom);
    const float y = screen.y / 2;
    const bool results = !w.running && !w.checks.empty();
    const ImU32 red = IM_COL32(255, 96, 84, 255);
    const float up = results ? 300 * u : 190 * u;
    Centered(GvT("AI Enhance"), y - up, 64 * u, white);
    Centered(w.title, y - up + 82 * u, 34 * u, dim);
    if (results)
    {
      const float left = screen.x / 2 - 560 * u;
      float row = y - 130 * u;
      u32 passed = 0;
      for (const Check& c : w.checks)
      {
        passed += c.passed;
        dl->AddText(FontFor("", 34), 34 * u, ImVec2(left, row), c.passed ? IM_COL32(92, 217, 115, 255) : IM_COL32(255, 96, 84, 255),
                    c.passed ? GvT("Passed") : GvT("Failed"));
        dl->AddText(FontFor("", 34), 34 * u, ImVec2(left + 170 * u, row), white, GvT(c.name));
        dl->AddText(FontFor("", 34), 24 * u, ImVec2(left + 420 * u, row + 7 * u), dim, c.detail.c_str());
        row += 58 * u;
      }
      Centered(T(GvT("Self-Test: {} of {} Passed"), passed, w.checks.size()), row + 26 * u, 38 * u,
               passed == w.checks.size() ? IM_COL32(92, 217, 115, 255) : IM_COL32(255, 96, 84, 255));
      if (w.no_room)
        Centered(GvT("Not enough storage. Plug in a USB drive that has a Game Vault folder."), row + 92 * u, 30 * u, white);
      Centered(GvT("Press A to Play"), screen.y - 130 * u, 32 * u, white);
    }
    else if (!w.running && w.no_room)
    {
      Centered(GvT("Not Enough Storage"), y - 40 * u, 38 * u, red);
      Centered(GvT("Not enough storage. Plug in a USB drive that has a Game Vault folder."), y + 24 * u, 30 * u, white);
      Centered(GvT("Press A to Play"), screen.y - 130 * u, 32 * u, white);
    }
    else
    {
      const float half = 480 * u, bar = y + 20 * u;
      Centered(w.moving  ? std::string(GvT("Moving Textures to Your Drive")) :
               w.testing ? std::string(GvT("Testing Your Console")) :
                           T(GvT("Enhancing Textures: {} of {}"), w.done, w.total),
               bar - 66 * u, 38 * u, white);
      const ImVec2 a(screen.x / 2 - half, bar), b(screen.x / 2 + half, bar + 18 * u);
      dl->AddRectFilled(a, b, IM_COL32(255, 255, 255, 34), 9 * u);
      const float f = std::clamp(w.fraction, 0.f, 1.f);
      if (f > 0.01f)
        dl->AddRectFilled(a, ImVec2(a.x + std::max(18 * u, (b.x - a.x) * f), b.y), blue, 9 * u);
      if (!w.testing && !w.moving && w.fraction > 0.08f && w.running)
      {
        static double s_at = 0;  // seconds the enhancing itself took so far, without the test before it
        static float s_from = 0;
        static u32 s_total = 0;
        if (s_total != w.total || w.fraction < s_from)
          s_total = w.total, s_from = w.fraction, s_at = w.seconds;
        if (w.fraction - s_from > 0.04f)
        {
          const int left = int((w.seconds - s_at) / (w.fraction - s_from) * (1 - w.fraction)) + 1;
          Centered(left < 60 ? T(GvT("About {} Seconds Left"), left) : T(GvT("About {} Minutes Left"), (left + 59) / 60),
                   bar + 44 * u, 30 * u, dim);
        }
      }
      Centered(GvT("Press B to Skip and Continue Next Time"), screen.y - 130 * u, 32 * u, white);
    }
  }
  ImGui::End();
  ImGui::PopStyleVar(2);
}

void RunScreen(const WindowSystemInfo& wsi)
{
  // the picture on screen, as the game list screen sets it up; the game then starts its own
  const bool started_here = !g_video_backend || !g_video_backend->Initialized();
  if (started_here)
  {
    VideoBackendBase::PopulateBackendInfo(wsi);
    WindowSystemInfo prepared(wsi);
    g_video_backend->PrepareWindow(prepared);
    VideoBackendBase::PopulateBackendInfo(wsi);
    g_screen_only = true;
    const bool ready = g_video_backend->Initialize(wsi);
    g_screen_only = false;
    if (!ready)
    {
      Log("  FAIL  no picture for the progress screen; the textures wait for the next start");
      return;
    }
  }
  StartWork();
  auto results_since = std::chrono::steady_clock::time_point{};
  while (true)
  {
    winrt::Windows::UI::Core::CoreWindow::GetForCurrentThread().Dispatcher().ProcessEvents(
        winrt::Windows::UI::Core::CoreProcessEventsOption::ProcessAllIfPresent);
    g_controller_interface.UpdateInput();
    const Work w = GetWork();
    const auto now = std::chrono::steady_clock::now();
    if (!w.running)
    {
      // the test's results stay for 12 seconds, "not enough storage" for 6, or until A
      if (w.checks.empty() && !w.no_room)
        break;
      if (results_since == std::chrono::steady_clock::time_point{})
        results_since = now;
      if (now - results_since > std::chrono::seconds(w.checks.empty() ? 6 : 12) || Pressed("Button A"))
        break;
    }
    else if (Pressed("Button B"))
    {
      SkipWork();
    }
    Draw(w, ImGui::GetIO().DisplaySize.y / 1080.f);
    g_presenter->Present();
  }
  FinishWork();
  if (started_here)
  {
    g_video_backend->Shutdown();
    // the video parts signed up with the emulated clock; the game's start does that again
    Core::System::GetInstance().GetCoreTiming().UnregisterAllEvents();
  }
}
}  // namespace GvEnhance
