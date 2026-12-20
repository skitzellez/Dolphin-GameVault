// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Common/IOFile.h"

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <string>

#ifdef _WIN32
#include <Windows.h>
#include <cstring>
#include <fcntl.h>
#include <io.h>

#include "Common/CommonFuncs.h"
#include "Common/StringUtil.h"
#else
#include <unistd.h>
#endif

#ifdef ANDROID
#include <algorithm>

#include "jni/AndroidCommon/AndroidCommon.h"
#endif

#include "Common/CommonTypes.h"
#include "Common/FileUtil.h"
#include "Common/GvRemoteFile.h"

namespace File
{
#ifdef _WIN32
static SharedFileOpener s_shared_file_opener = nullptr;

void SetSharedFileOpener(SharedFileOpener opener)
{
  s_shared_file_opener = opener;
}

void* OpenSharedFile(const std::string& path)
{
  return s_shared_file_opener ? s_shared_file_opener(path) : nullptr;
}
#endif

IOFile::IOFile() : m_file(nullptr), m_good(true)
{
}

IOFile::IOFile(std::FILE* file) : m_file(file), m_good(true)
{
}

IOFile::IOFile(const std::string& filename, const char openmode[], SharedAccess sh)
    : m_file(nullptr), m_good(true)
{
  Open(filename, openmode, sh);
}

IOFile::~IOFile()
{
  Close();
}

IOFile::IOFile(IOFile&& other) noexcept : m_file(nullptr), m_good(true)
{
  Swap(other);
}

IOFile& IOFile::operator=(IOFile&& other) noexcept
{
  Swap(other);
  return *this;
}

void IOFile::Swap(IOFile& other) noexcept
{
  std::swap(m_file, other.m_file);
  std::swap(m_good, other.m_good);
  std::swap(m_remote, other.m_remote);
  std::swap(m_remote_pos, other.m_remote_pos);
  std::swap(m_own_position, other.m_own_position);
  std::swap(m_position, other.m_position);
}

bool IOFile::Open(const std::string& filename, const char openmode[],
                  [[maybe_unused]] SharedAccess sh)
{
  Close();

  // Game Vault: a network game (smb://...), read-only
  if (IsRemotePath(filename))
  {
    m_remote = openmode[0] == 'r' && !std::strchr(openmode, '+') ? OpenRemoteFile(filename) : nullptr;
    m_remote_pos = 0;
    m_good = m_remote != nullptr;
    return m_good;
  }

#ifdef _WIN32
  if (sh == SharedAccess::Default)
  {
    m_good = _tfopen_s(&m_file, UTF8ToTStr(filename).c_str(), UTF8ToTStr(openmode).c_str()) == 0;
  }
  else if (sh == SharedAccess::Read)
  {
    m_file = _tfsopen(UTF8ToTStr(filename).c_str(), UTF8ToTStr(openmode).c_str(), SH_DENYWR);
    m_good = m_file != nullptr;
  }
  // Game Vault: the game file shared through the link, for reading only
  if (!m_good && openmode[0] == 'r' && !std::strchr(openmode, '+'))
  {
    if (void* handle = OpenSharedFile(filename))
    {
      const int fd = _open_osfhandle(reinterpret_cast<intptr_t>(handle), _O_RDONLY | _O_BINARY);
      if (fd == -1)
        CloseHandle(handle);
      else if (!(m_file = _fdopen(fd, "rb")))
        _close(fd);
      m_good = m_file != nullptr;
    }
  }
#else
#ifdef ANDROID
  if (IsPathAndroidContent(filename))
    m_file = fdopen(OpenAndroidContent(filename, OpenModeToAndroid(openmode)), openmode);
  else
#endif
    m_file = std::fopen(filename.c_str(), openmode);

  m_good = m_file != nullptr;
#endif

  return m_good;
}

bool IOFile::Close()
{
  if (m_remote)
  {
    ReleaseRemoteFile(m_remote);
    m_remote = nullptr;
    m_remote_pos = 0;
    return m_good;
  }
  m_own_position = false;
  m_position = 0;
  if (!IsOpen() || 0 != std::fclose(m_file))
    m_good = false;

  m_file = nullptr;
  return m_good;
}

IOFile IOFile::Duplicate(const char openmode[]) const
{
  if (m_remote)
  {
    IOFile copy;
    copy.m_remote = AddRefRemoteFile(m_remote);
    copy.m_remote_pos = m_remote_pos;
    return copy;
  }
#ifdef _WIN32
  IOFile copy(_fdopen(_dup(_fileno(m_file)), openmode));
  copy.m_own_position = m_own_position && copy.m_file;
  copy.m_position = m_position;
  return copy;
#else   // _WIN32
  return IOFile(fdopen(dup(fileno(m_file)), openmode));
#endif  // _WIN32
}

void IOFile::KeepOwnPosition()
{
#ifdef _WIN32
  if (m_remote || !m_file || m_own_position)
    return;
  m_position = Tell();
  m_own_position = true;
#endif
}

size_t IOFile::ReadAtOwnPosition(void* data, size_t length)
{
  size_t done = 0;
#ifdef _WIN32
  const HANDLE handle = reinterpret_cast<HANDLE>(_get_osfhandle(_fileno(m_file)));
  while (done < length)
  {
    OVERLAPPED at{};
    at.Offset = static_cast<DWORD>(m_position);
    at.OffsetHigh = static_cast<DWORD>(m_position >> 32);
    const DWORD want = static_cast<DWORD>(std::min<size_t>(length - done, 0x10000000));
    DWORD got = 0;
    if (!ReadFile(handle, static_cast<u8*>(data) + done, want, &got, &at) || got == 0)
      break;
    done += got;
    m_position += got;
  }
#endif
  return done;
}

void IOFile::SetHandle(std::FILE* file)
{
  Close();
  ClearError();
  m_file = file;
}

u64 IOFile::GetSize() const
{
  if (m_remote)
    return RemoteFileSize(m_remote);
#ifdef _WIN32
  if (m_own_position)
  {
    LARGE_INTEGER size{};
    GetFileSizeEx(reinterpret_cast<HANDLE>(_get_osfhandle(_fileno(m_file))), &size);
    return static_cast<u64>(size.QuadPart);
  }
#endif
  if (IsOpen())
    return File::GetSize(m_file);
  else
    return 0;
}

bool IOFile::Seek(s64 offset, SeekOrigin origin)
{
  int fseek_origin;
  switch (origin)
  {
  case SeekOrigin::Begin:
    fseek_origin = SEEK_SET;
    break;
  case SeekOrigin::Current:
    fseek_origin = SEEK_CUR;
    break;
  case SeekOrigin::End:
    fseek_origin = SEEK_END;
    break;
  default:
    return false;
  }

  if (m_remote)
  {
    const s64 base = origin == SeekOrigin::Begin ? 0 :
                     origin == SeekOrigin::Current ? static_cast<s64>(m_remote_pos) :
                                                     static_cast<s64>(RemoteFileSize(m_remote));
    if (base + offset < 0)
      m_good = false;
    else
      m_remote_pos = static_cast<u64>(base + offset);
    return m_good;
  }
  if (m_own_position)
  {
    const s64 base = origin == SeekOrigin::Begin ? 0 :
                     origin == SeekOrigin::Current ? static_cast<s64>(m_position) :
                                                     static_cast<s64>(GetSize());
    if (base + offset < 0)
      m_good = false;
    else
      m_position = static_cast<u64>(base + offset);
    return m_good;
  }
  if (!IsOpen() || 0 != fseeko(m_file, offset, fseek_origin))
    m_good = false;

  return m_good;
}

u64 IOFile::Tell() const
{
  if (m_remote)
    return m_remote_pos;
  if (m_own_position)
    return m_position;
  if (IsOpen())
    return ftello(m_file);
  else
    return UINT64_MAX;
}

bool IOFile::Flush()
{
  if (m_remote)
    return m_good;
  if (!IsOpen() || 0 != std::fflush(m_file))
    m_good = false;

  return m_good;
}

bool IOFile::Resize(u64 size)
{
#ifdef _WIN32
  if (m_remote || m_own_position || !IsOpen() || 0 != _chsize_s(_fileno(m_file), size))
#else
  // TODO: handle 64bit and growing
  if (!IsOpen() || 0 != ftruncate(fileno(m_file), size))
#endif
    m_good = false;

  return m_good;
}

}  // namespace File
