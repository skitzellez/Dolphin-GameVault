// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
#include <cstddef>
#include <cstdio>
#include <string>
#include <string_view>

#include "Common/CommonTypes.h"

namespace File
{
enum class SeekOrigin
{
  Begin,
  Current,
  End,
};

enum class SharedAccess
{
  Default,
  Read,
};

#ifdef _WIN32
// Game Vault: a game on a drive this app may not open itself (the console remembers a refused consent per app).
// Game Vault, which can, shares the file and passes a token in the link (disctoken=); the frontend sets an opener
// that turns it into a read-only Win32 handle for that one path. Used only when opening the normal way fails.
using SharedFileOpener = void* (*)(const std::string& path);
void SetSharedFileOpener(SharedFileOpener opener);
void* OpenSharedFile(const std::string& path);  // a HANDLE, or nullptr
#endif

// Game Vault: a file on a PC's shared folder or a NAS ("smb://...", Common/GvRemoteFile.cpp), read-only
struct RemoteFile;
size_t ReadRemoteFile(RemoteFile* file, u64 offset, void* data, size_t length);

// simple wrapper for cstdlib file functions to
// hopefully will make error checking easier
// and make forgetting an fclose() harder
class IOFile
{
public:
  IOFile();
  IOFile(std::FILE* file);
  IOFile(const std::string& filename, const char openmode[],
         SharedAccess sh = SharedAccess::Default);

  ~IOFile();

  IOFile(const IOFile&) = delete;
  IOFile& operator=(const IOFile&) = delete;

  IOFile(IOFile&& other) noexcept;
  IOFile& operator=(IOFile&& other) noexcept;

  void Swap(IOFile& other) noexcept;

  bool Open(const std::string& filename, const char openmode[],
            SharedAccess sh = SharedAccess::Default);
  bool Close();

  IOFile Duplicate(const char openmode[]) const;

  // Game Vault: for a disc image that is read by several threads. Duplicates of a file share one position in
  // Windows, so "seek, then read" on two threads gives one of them the other's data. After this call the file and
  // its duplicates each keep their own position and read with it directly. Reading only.
  void KeepOwnPosition();

  template <typename T>
  requires(std::is_trivially_copyable_v<T>)
  bool ReadArray(T* elements, size_t count, size_t* num_read = nullptr)
  {
    size_t read_count = 0;
    if (m_remote)
    {
      const size_t got = ReadRemoteFile(m_remote, m_remote_pos, elements, count * sizeof(T));
      m_remote_pos += got;
      read_count = got / sizeof(T);
      if (read_count != count)
        m_good = false;
    }
    else if (m_own_position)
    {
      const size_t got = ReadAtOwnPosition(elements, count * sizeof(T));
      read_count = got / sizeof(T);
      if (read_count != count)
        m_good = false;
    }
    else if (!IsOpen() || count != (read_count = std::fread(elements, sizeof(T), count, m_file)))
      m_good = false;

    if (num_read)
      *num_read = read_count;

    return m_good;
  }

  template <typename T>
  requires(std::is_trivially_copyable_v<T>)
  bool WriteArray(const T* elements, size_t count)
  {
    if (m_remote || m_own_position || !IsOpen() || count != std::fwrite(elements, sizeof(T), count, m_file))
      m_good = false;

    return m_good;
  }

  template <typename T, std::size_t N>
  bool ReadArray(std::array<T, N>* elements, size_t* num_read = nullptr)
  {
    return ReadArray(elements->data(), elements->size(), num_read);
  }

  template <typename T, std::size_t N>
  bool WriteArray(const std::array<T, N>& elements)
  {
    return WriteArray(elements.data(), elements.size());
  }

  bool ReadBytes(void* data, size_t length) { return ReadArray(static_cast<char*>(data), length); }

  bool WriteBytes(const void* data, size_t length)
  {
    return WriteArray(static_cast<const char*>(data), length);
  }

  bool WriteString(std::string_view str) { return WriteBytes(str.data(), str.size()); }

  bool IsOpen() const { return nullptr != m_file || nullptr != m_remote; }
  // m_good is set to false when a read, write or other function fails
  bool IsGood() const { return m_good; }
  explicit operator bool() const { return IsGood() && IsOpen(); }
  std::FILE* GetHandle() { return m_file; }
  void SetHandle(std::FILE* file);

  bool Seek(s64 offset, SeekOrigin origin);
  u64 Tell() const;
  u64 GetSize() const;
  bool Resize(u64 size);
  bool Flush();

  // clear error state
  void ClearError()
  {
    m_good = true;
    if (m_file)
      std::clearerr(m_file);
  }

private:
  size_t ReadAtOwnPosition(void* data, size_t length);

  std::FILE* m_file;
  bool m_good;
  RemoteFile* m_remote = nullptr;   // Game Vault: a network file instead of m_file
  u64 m_remote_pos = 0;
  bool m_own_position = false;   // Game Vault: see KeepOwnPosition
  u64 m_position = 0;
};

}  // namespace File
