// Copyright 2026 Dolphin for Game Vault (Skitzelles)
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <string>

namespace Core
{
class System;
}

namespace GameVault
{
// Picks the controller a Wii game is played with (Classic Controller, GameCube controller, Wii Remote + Nunchuk or
// Wii Remote alone) from Sys/GameVault/wii-controls.txt and sets every connected Xbox pad up for it, for this run
// only. Called each time a Wii title starts, after the controller settings are loaded. Xbox builds only.
void AutoPad(const std::string& game_id);

// GameCube games: every further Xbox pad gets its own GameCube port (2-4), for this run only. Called at boot after
// the controller settings are loaded and before the ports are made. Xbox builds only.
void AutoPadGameCube(Core::System& system);
}  // namespace GameVault
