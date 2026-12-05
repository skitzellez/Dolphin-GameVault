// Copyright (c) 2026 Skitzelles - part of Dolphin for Game Vault (github.com/skitzellez/Dolphin-GameVault), GPL-2.0+.
//
// Dolphin for Game Vault: a GameCube / Wii game played straight from a PC's shared folder or a NAS ("smb://server/
// share/path", Game Vault's network games) with no copy on the console first. File::IOFile and File::FileInfo hand
// such paths here, so every disc format (.iso, .rvz, .ciso, .gcz, .wbfs, .wia) reads from the share.

#pragma once

#include <cstddef>
#include <string>

#include "Common/CommonTypes.h"

namespace File
{
struct RemoteFile;

// "smb://..." (any letter case)
bool IsRemotePath(const std::string& path);

// Game Vault's one-time sign-in file (netcred= in the link): read into memory, wiped and deleted at once
void SetRemoteCredFile(const std::string& path);

// Size of a file on the share; false when it is not there or the share can't be reached
bool RemoteStat(const std::string& path, u64* size);

RemoteFile* OpenRemoteFile(const std::string& path);   // nullptr when it can't be opened
RemoteFile* AddRefRemoteFile(RemoteFile* file);       // the same file for another IOFile (Duplicate)
void ReleaseRemoteFile(RemoteFile* file);
u64 RemoteFileSize(RemoteFile* file);
// Reads up to length bytes at offset; returns how many were read
size_t ReadRemoteFile(RemoteFile* file, u64 offset, void* data, size_t length);
}  // namespace File
