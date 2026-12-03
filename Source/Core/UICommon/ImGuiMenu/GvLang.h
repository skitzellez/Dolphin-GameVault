// Copyright 2026 Dolphin for Game Vault
// SPDX-License-Identifier: GPL-2.0-or-later
//
// Game Vault: the Xbox menu in the language the player chose in Game Vault (en, pt = Portuguese (Brazil), es, fr,
// de, it; Game Vault writes it to vault\language.txt in the shared folder and main.cpp hands the code over here).
// The words come from Sys/GameVault/lang/<code>.txt: "English<TAB>translation" lines, made from Dolphin's own
// translations (Languages/po) plus Game Vault's for the menu lines Dolphin never had
// (Tools/GameVault/make_menu_lang.py). A line not in the file stays English.
//   ImGui::Button(GvT("Cancel"))   "Label##id": the part before ## is translated, the id kept
#pragma once

#include <cstring>
#include <fstream>
#include <mutex>
#include <string>
#include <unordered_map>

#include "Common/FileUtil.h"
#include "Common/GvBuiltinSys.h"

namespace GvLang
{
inline std::string& Code()
{
  static std::string code = "en";
  return code;
}

// main.cpp, once at start, from Game Vault's vault\language.txt
inline void SetCode(const std::string& code)
{
  if (code.size() >= 2)
    Code() = code.substr(0, 2);
}

inline const std::unordered_map<std::string, std::string>& Table()
{
  static std::unordered_map<std::string, std::string> table;
  static std::once_flag once;
  std::call_once(once, [] {
    if (Code() == "en")
      return;
    std::ifstream f(GvSysPath("GameVault/lang/" + Code() + ".txt"), std::ios::binary);
    std::string line;
    while (std::getline(f, line))
    {
      if (!line.empty() && line.back() == '\r')
        line.pop_back();
      const size_t tab = line.find('\t');
      if (tab == std::string::npos || tab == 0 || tab + 1 >= line.size())
        continue;
      // "\n" in the file stands for a line break
      auto unescape = [](std::string s) {
        for (size_t at = 0; (at = s.find("\\n", at)) != std::string::npos;)
          s.replace(at, 2, "\n"), at++;
        return s;
      };
      table.emplace(unescape(line.substr(0, tab)), unescape(line.substr(tab + 1)));
    }
  });
  return table;
}
}  // namespace GvLang

// the translation of an English menu line (the same pointer every frame: looked up once per literal)
inline const char* GvT(const char* english)
{
  if (!english || GvLang::Code() == "en")
    return english;
  static std::unordered_map<const char*, std::string> done;
  static std::mutex m;
  std::lock_guard<std::mutex> lock(m);
  if (auto it = done.find(english); it != done.end())
    return it->second.c_str();
  std::string text = english, id;
  if (size_t hash = text.find("##"); hash != std::string::npos)
    id = text.substr(hash), text.resize(hash);
  const auto& table = GvLang::Table();
  auto hit = table.find(text);
  std::string out = (hit != table.end() ? hit->second : text) + id;
  return done.emplace(english, std::move(out)).first->second.c_str();
}
