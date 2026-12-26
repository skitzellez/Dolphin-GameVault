// Copyright 2026 Dolphin for Game Vault (Skitzelles)
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/GameVaultAutoPad.h"

#if WINRT_XBOX

#include <algorithm>
#include <fstream>
#include <unordered_map>

#include <fmt/format.h>

#include "Common/Config/Config.h"
#include "Common/FileUtil.h"
#include "Common/IniFile.h"
#include "Common/Logging/Log.h"
#include "Core/Config/MainSettings.h"
#include "Core/Config/WiimoteSettings.h"
#include "Core/ConfigManager.h"
#include "Core/HW/GCPad.h"
#include "Core/HW/GCPadEmu.h"
#include "Core/HW/SI/SI.h"
#include "Core/HW/SI/SI_Device.h"
#include "Core/HW/Wiimote.h"
#include "Core/HW/WiimoteEmu/WiimoteEmu.h"
#include "Core/Movie.h"
#include "Core/NetPlayProto.h"
#include "Core/System.h"
#include "InputCommon/ControllerEmu/Control/Control.h"
#include "InputCommon/ControllerEmu/ControlGroup/ControlGroup.h"
#include "InputCommon/ControllerEmu/ControllerEmu.h"
#include "InputCommon/ControllerInterface/ControllerInterface.h"
#include "InputCommon/InputConfig.h"

namespace GameVault
{
// "<ID6> <pick>" lines; a game missing under its own ID takes the pick of another region of it (same first 3)
static char LookUp(const std::string& id)
{
  static std::unordered_map<std::string, char> by_id, by_game;
  static bool loaded = false;
  if (!loaded)
  {
    loaded = true;
    std::ifstream f(File::GetSysDirectory() + "GameVault/wii-controls.txt");
    std::string line;
    while (std::getline(f, line))
    {
      if (line.size() < 8 || line[0] == '#')
        continue;
      by_id[line.substr(0, 6)] = line[7];
      by_game.emplace(line.substr(0, 3), line[7]);
    }
    NOTICE_LOG_FMT(CORE, "Game Vault auto controller: {} games in the list", by_id.size());
  }
  if (auto it = by_id.find(id.substr(0, 6)); it != by_id.end())
    return it->second;
  if (auto it = by_game.find(id.substr(0, 3)); id.size() >= 3 && it != by_game.end())
    return it->second;
  return 0;
}

static void Note(const std::string& line)
{
  NOTICE_LOG_FMT(CORE, "Game Vault auto controller: {}", line);
  File::WriteStringToFile(File::GetUserPath(D_LOGS_IDX) + "gv-autopad.txt",
                          "Game Vault auto controller: " + line + "\n");
}

static int XboxPads()
{
  int pads = 0;
  for (const auto& name : g_controller_interface.GetAllDeviceStrings())
    if (name.starts_with("WGInput/"))
      pads++;
  return std::clamp(pads, 1, 4);  // the pads may not be listed yet this early: player 1 always gets one
}

// GameCube ports 2-4 are "None" with no buttons set until the player sets them by hand, so a second controller did
// nothing. Gives such a port the Xbox layout of its own pad and plugs it in, for this run only. A port whose pad is
// not connected reads as unplugged (GCPad::GetInput), so a pad switched on later joins by itself.
// Returns the ports set up, for the log.
static std::string PlugInExtraPorts()
{
  auto& si = Core::System::GetInstance().GetSerialInterface();
  std::string done;
  for (int i = 1; i < 4; i++)
  {
    const auto& port = Config::GetInfoForSIDevice(i);
    const auto type = Config::Get(port);
    const bool off = type == SerialInterface::SIDEVICE_NONE;
    if (!off && type != SerialInterface::SIDEVICE_GC_CONTROLLER)
      continue;  // a GBA, bongos, keyboard...: the player's own choice
    if (off && Config::GetActiveLayerForConfig(port) != Config::LayerType::Base)
      continue;  // the game's own settings switch this port off

    auto* pad = Pad::GetConfig()->GetController(i);
    const bool mapped =
        !Pad::GetGroup(i, PadGroup::Buttons)->controls[0]->control_ref->GetExpression().empty();
    // a port that was off may still name player 1's pad: one pad would then play for both
    const bool same_as_first =
        pad->GetDefaultDevice() == Pad::GetConfig()->GetController(0)->GetDefaultDevice();
    if (!mapped || (off && same_as_first))
    {
      pad->LoadDefaults(g_controller_interface);
      pad->UpdateReferences(g_controller_interface);
    }
    if (off)
    {
      Config::SetCurrent(port, SerialInterface::SIDEVICE_GC_CONTROLLER);
      si.ChangeDevice(SerialInterface::SIDEVICE_GC_CONTROLLER, i);  // a Wii title starts after the ports were made
    }
    done += fmt::format(" {}{}", i + 1, off ? "" : " (was on)");
  }
  return done;
}

void AutoPadGameCube(Core::System& system)
{
  if (system.IsWii() || system.IsTriforce() || NetPlay::IsNetPlayRunning() ||
      system.GetMovie().IsMovieActive())
    return;
  if (File::Exists(File::GetUserPath(D_CONFIG_IDX) + "gv-autopad-off.txt"))
  {
    Note("off (Config/gv-autopad-off.txt)");
    return;
  }
  Note(fmt::format("GameCube game, ports ready for more controllers:{} ({} pad(s) now)", PlugInExtraPorts(),
                   XboxPads()));
}

void AutoPad(const std::string& game_id)
{
  if (game_id.size() < 4 || game_id == "00000000")
  {
    Note("no game id (\"" + game_id + "\")");
    return;
  }
  if (File::Exists(File::GetUserPath(D_CONFIG_IDX) + "gv-autopad-off.txt"))
  {
    Note("off (Config/gv-autopad-off.txt)");
    return;
  }
  // the player switched the Wii Remote off to play with a GameCube controller (Wii Remote port 1 = None)
  if (Config::GetBase(Config::GetInfoForWiimoteSource(0)) == WiimoteSource::None)
  {
    Note("Wii Remote 1 is set to None by the player, left as set");
    return;
  }
  // a game input profile from the game's settings wins
  if (SConfig::GetInstance().LoadGameIni().GetOrCreateSection("Controls")->Exists("WiimoteProfile1"))
  {
    Note("the game's settings name a Wii Remote profile, left as set");
    return;
  }
  const char pick = LookUp(game_id);
  if (!pick)
  {
    Note(fmt::format("{} not in the list ({}GameVault/wii-controls.txt), left as set", game_id, File::GetSysDirectory()));
    return;
  }

  const int pads = XboxPads();
  std::string done;
  if (pick == 'G')
  {
    // GameCube controller: the Wii Remotes are switched off so no press counts twice
    for (int i = 0; i < 4; i++)
      Config::SetCurrent(Config::GetInfoForWiimoteSource(i), WiimoteSource::None);
    Config::SetCurrent(Config::GetInfoForSIDevice(0), SerialInterface::SIDEVICE_GC_CONTROLLER);
    done = "GameCube controller";
    if (!NetPlay::IsNetPlayRunning())
      done += ", ports ready for more controllers:" + PlugInExtraPorts();
  }
  else
  {
    // Wii Remote kinds: the GameCube ports are switched off so no press counts twice
    for (int i = 0; i < 4; i++)
      Config::SetCurrent(Config::GetInfoForSIDevice(i), SerialInterface::SIDEVICE_NONE);
    const auto lock = ControllerEmu::EmulatedController::GetStateLock();
    for (int i = 0; i < pads; i++)
    {
      auto* remote = static_cast<WiimoteEmu::Wiimote*>(Wiimote::GetConfig()->GetController(i));
      done += fmt::format("{}player {}: {}", i ? "; " : "", i + 1, remote->GvAutoSetup(pick, g_controller_interface));
      Config::SetCurrent(Config::GetInfoForWiimoteSource(i), WiimoteSource::Emulated);
    }
  }
  Note(fmt::format("{} -> {} ({} pad(s))", game_id, done, pads));
}
}  // namespace GameVault

#else

namespace GameVault
{
void AutoPad(const std::string&)
{
}
void AutoPadGameCube(Core::System&)
{
}
}  // namespace GameVault

#endif
