// Copyright (c) 2026 Skitzelles - part of Dolphin for Game Vault. Licensed like the rest of Dolphin
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

struct WindowSystemInfo;

namespace GvEnhance
{
// the AI Enhance tab of the in-game menu
void DrawTab();
bool TabOffered();
// the full-screen progress before a game starts; returns when the textures are done or the player skipped it
void RunScreen(const WindowSystemInfo& wsi);
}  // namespace GvEnhance
