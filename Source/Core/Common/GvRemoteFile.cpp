// Copyright (c) 2026 Skitzelles - part of Dolphin for Game Vault (github.com/skitzellez/Dolphin-GameVault), GPL-2.0+.
//
// Network games for Dolphin for Game Vault (see GvRemoteFile.h). Apps on the Xbox can't open \\PC\share paths, so
// this speaks SMB2/3 itself through libsmb2 (LGPL-2.1, linked in: Dolphin's self-update layer can't add a DLL; the
// same library Game Vault, RPCS3 and Xenia for Game Vault use). One connection per share for the whole game (libsmb2
// contexts are not thread-safe: one lock), reads in 1 MB pieces kept in a 64 MB cache shared by every open of a file
// (Dolphin's disc readers open the image several times and read it in small parts), and a dropped connection (a PC
// that slept, Wi-Fi that blinked) opened again once by itself.

#include "Common/GvRemoteFile.h"

#ifdef _WIN32

#include <winsock2.h>
#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

#include <fmt/format.h>

#include "Common/Logging/Log.h"

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "C:/Users/GamerDad/XboxEmu/Dolphin/smb2/smb2_static.lib")   // Dolphin\build_smb2_static.bat

extern "C" {
struct smb2_context;
struct smb2fh;
struct smb2_stat_64
{
  uint32_t smb2_type;
  uint32_t smb2_nlink;
  uint64_t smb2_ino;
  uint64_t smb2_size;
  uint64_t times[8];
};
struct smb2_context* smb2_init_context(void);
void smb2_destroy_context(struct smb2_context* smb2);
void smb2_set_timeout(struct smb2_context* smb2, int seconds);
void smb2_set_security_mode(struct smb2_context* smb2, uint16_t security_mode);
void smb2_set_password(struct smb2_context* smb2, const char* password);
void smb2_set_domain(struct smb2_context* smb2, const char* domain);
int smb2_connect_share(struct smb2_context* smb2, const char* server, const char* share, const char* user);
const char* smb2_get_error(struct smb2_context* smb2);
struct smb2fh* smb2_open(struct smb2_context* smb2, const char* path, int flags);
int smb2_close(struct smb2_context* smb2, struct smb2fh* fh);
uint32_t smb2_get_max_read_size(struct smb2_context* smb2);
int smb2_pread(struct smb2_context* smb2, struct smb2fh* fh, uint8_t* buf, uint32_t count, uint64_t offset);
int smb2_stat(struct smb2_context* smb2, const char* path, struct smb2_stat_64* st);
}

namespace File
{
namespace
{
constexpr uint16_t SIGNING_ENABLED = 0x0001;   // SMB2_NEGOTIATE_SIGNING_ENABLED
constexpr int O_READONLY = 0;                  // O_RDONLY
constexpr u64 PIECE = 1 << 20;
constexpr u64 CACHE_BYTES = 64ull << 20;

void Wipe(std::string& s)
{
  volatile char* p = s.data();
  for (size_t i = 0; i < s.size(); i++)
    p[i] = 0;
  s.clear();
}

struct Cred
{
  std::string server, share, user, password;
};
std::mutex s_cred_lock;
std::vector<Cred> s_creds;

// "smb://server/share/a/b" -> server, share, "a\b"
bool SplitUrl(const std::string& url, std::string* server, std::string* share, std::string* rel)
{
  if (!IsRemotePath(url))
    return false;
  std::string rest = url.substr(6);
  std::replace(rest.begin(), rest.end(), '\\', '/');
  const size_t a = rest.find('/');
  if (a == std::string::npos || a == 0)
    return false;
  const size_t b = rest.find('/', a + 1);
  *server = rest.substr(0, a);
  *share = rest.substr(a + 1, b == std::string::npos ? std::string::npos : b - a - 1);
  *rel = b == std::string::npos ? std::string() : rest.substr(b + 1);
  std::replace(rel->begin(), rel->end(), '/', '\\');
  return !share->empty();
}

// One connection to a share
class Share
{
public:
  Share(std::string server, std::string share) : m_server(std::move(server)), m_share(std::move(share)) {}
  ~Share() { Drop(); }

  std::mutex lock;
  u64 generation = 0;   // a new connection: every handle of the old one is gone

  smb2_context* Ctx()
  {
    if (!m_ctx)
      Connect();
    return m_ctx;
  }

  bool Connect()
  {
    Drop();
    Cred c{m_server, m_share, "Guest", ""};
    {
      std::lock_guard lg(s_cred_lock);
      for (const Cred& k : s_creds)
        if (!_stricmp(k.server.c_str(), m_server.c_str()) && !_stricmp(k.share.c_str(), m_share.c_str()))
          c = k;
    }
    std::string user = c.user.empty() ? "Guest" : c.user, domain;
    if (const size_t slash = user.find('\\'); slash != std::string::npos)   // DOMAIN\user
    {
      domain = user.substr(0, slash);
      user = user.substr(slash + 1);
    }
    m_ctx = smb2_init_context();
    if (!m_ctx)
      return false;
    smb2_set_timeout(m_ctx, 15);
    smb2_set_security_mode(m_ctx, SIGNING_ENABLED);
    if (!domain.empty())
      smb2_set_domain(m_ctx, domain.c_str());
    smb2_set_password(m_ctx, c.password.c_str());
    Wipe(c.password);
    if (smb2_connect_share(m_ctx, m_server.c_str(), m_share.c_str(), user.c_str()) < 0)
    {
      ERROR_LOG_FMT(COMMON, "Game Vault network game: {}\\{}: {}", m_server, m_share, smb2_get_error(m_ctx));
      smb2_destroy_context(m_ctx);
      m_ctx = nullptr;
      return false;
    }
    m_max_read = std::max<u32>(64 * 1024, std::min<u32>(smb2_get_max_read_size(m_ctx), 1u << 20));
    generation++;
    NOTICE_LOG_FMT(COMMON, "Game Vault network game: connected to {}\\{}", m_server, m_share);
    return true;
  }

  void Drop()
  {
    if (m_ctx)
      smb2_destroy_context(m_ctx);   // closes every handle of it
    m_ctx = nullptr;
  }

  u32 MaxRead() const { return m_max_read; }

private:
  std::string m_server, m_share;
  smb2_context* m_ctx = nullptr;
  u32 m_max_read = 64 * 1024;
};

std::mutex s_shares_lock;
std::map<std::string, std::unique_ptr<Share>> s_shares;

Share* GetShare(const std::string& server, const std::string& share)
{
  static bool wsa = [] {
    WSADATA d;
    return WSAStartup(MAKEWORD(2, 2), &d) == 0;
  }();
  (void)wsa;
  std::string key = server + "\\" + share;
  std::transform(key.begin(), key.end(), key.begin(), [](unsigned char ch) { return (char)tolower(ch); });
  std::lock_guard lg(s_shares_lock);
  auto& s = s_shares[key];
  if (!s)
    s = std::make_unique<Share>(server, share);
  return s.get();
}

// the piece cache, shared by every open file
struct Piece
{
  std::shared_ptr<const std::vector<u8>> data;
  u64 used = 0;
};
std::mutex s_cache_lock;
std::unordered_map<std::string, Piece> s_pieces;
u64 s_cached = 0, s_clock = 0, s_hits = 0, s_misses = 0, s_read_us = 0, s_read_bytes = 0;

std::string PieceKey(const std::string& url, u64 piece)
{
  return url + "#" + std::to_string(piece);
}
}  // namespace

struct RemoteFile
{
  std::string url, rel;
  Share* share = nullptr;
  smb2fh* fh = nullptr;
  u64 gen = 0;
  u64 size = 0;
  std::atomic<int> refs{1};
};

bool IsRemotePath(const std::string& path)
{
  return path.size() > 6 && !_strnicmp(path.c_str(), "smb://", 6);
}

void SetRemoteCredFile(const std::string& path)
{
  std::FILE* fp = _wfopen(std::wstring(path.begin(), path.end()).c_str(), L"rb");
  if (!fp)
    return;
  std::string text;
  char buf[4096];
  for (size_t n; (n = std::fread(buf, 1, sizeof(buf), fp)) > 0;)
    text.append(buf, n);
  std::fclose(fp);
  if (std::FILE* w = _wfopen(std::wstring(path.begin(), path.end()).c_str(), L"wb"))
  {
    std::string blank(text.size(), ' ');
    std::fwrite(blank.data(), 1, blank.size(), w);
    std::fclose(w);
  }
  DeleteFileW(std::wstring(path.begin(), path.end()).c_str());
  // one line per share: server \t share \t user \t password
  std::lock_guard lg(s_cred_lock);
  size_t at = 0;
  while (at < text.size())
  {
    size_t end = text.find('\n', at);
    if (end == std::string::npos)
      end = text.size();
    std::string line = text.substr(at, end - at);
    at = end + 1;
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n'))
      line.pop_back();
    std::vector<std::string> f;
    size_t pos = 0;
    for (int i = 0; i < 3; i++)
    {
      const size_t tab = line.find('\t', pos);
      if (tab == std::string::npos)
        break;
      f.push_back(line.substr(pos, tab - pos));
      pos = tab + 1;
    }
    f.push_back(line.substr(pos));
    if (f.size() == 4)
      s_creds.push_back({f[0], f[1], f[2], f[3]});
    for (auto& s : f)
      Wipe(s);
    Wipe(line);
  }
  Wipe(text);
  NOTICE_LOG_FMT(COMMON, "Game Vault network game: sign-in for {} share(s) read", s_creds.size());
}

bool RemoteStat(const std::string& path, u64* size)
{
  std::string server, share, rel;
  if (!SplitUrl(path, &server, &share, &rel))
    return false;
  Share* s = GetShare(server, share);
  std::lock_guard lg(s->lock);
  for (int attempt = 0; attempt < 2; attempt++)
  {
    smb2_context* ctx = attempt ? (s->Connect() ? s->Ctx() : nullptr) : s->Ctx();
    if (!ctx)
      continue;
    smb2_stat_64 st{};
    if (smb2_stat(ctx, rel.c_str(), &st) == 0)
    {
      if (size)
        *size = st.smb2_size;
      return st.smb2_type != 1;   // not a folder
    }
  }
  return false;
}

RemoteFile* OpenRemoteFile(const std::string& path)
{
  u64 size = 0;
  if (!RemoteStat(path, &size))
  {
    ERROR_LOG_FMT(COMMON, "Game Vault network game: {} could not be opened", path);
    return nullptr;
  }
  std::string server, share, rel;
  SplitUrl(path, &server, &share, &rel);
  auto* f = new RemoteFile;
  f->url = path;
  f->rel = rel;
  f->share = GetShare(server, share);
  f->size = size;
  return f;
}

RemoteFile* AddRefRemoteFile(RemoteFile* file)
{
  if (file)
    file->refs++;
  return file;
}

void ReleaseRemoteFile(RemoteFile* file)
{
  if (!file || --file->refs > 0)
    return;
  {
    std::lock_guard lg(file->share->lock);
    if (file->fh && file->gen == file->share->generation && file->share->Ctx())
      smb2_close(file->share->Ctx(), file->fh);
  }
  delete file;
}

u64 RemoteFileSize(RemoteFile* file)
{
  return file ? file->size : 0;
}

namespace
{
// one piece from the share, through the file's handle (opened again on a new connection)
std::shared_ptr<const std::vector<u8>> FetchPiece(RemoteFile* f, u64 piece)
{
  const u64 at = piece * PIECE;
  const size_t len = static_cast<size_t>(std::min<u64>(PIECE, f->size - at));
  auto data = std::make_shared<std::vector<u8>>(len);
  Share* s = f->share;
  std::lock_guard lg(s->lock);
  for (int attempt = 0; attempt < 2; attempt++)
  {
    if (attempt)
    {
      WARN_LOG_FMT(COMMON, "Game Vault network game: read of {} at {:#x} failed, connecting again", f->url, at);
      if (!s->Connect())
        return nullptr;
    }
    smb2_context* ctx = s->Ctx();
    if (!ctx)
      continue;
    if (!f->fh || f->gen != s->generation)
    {
      f->fh = smb2_open(ctx, f->rel.c_str(), O_READONLY);
      f->gen = s->generation;
      if (!f->fh)
      {
        ERROR_LOG_FMT(COMMON, "Game Vault network game: {}: {}", f->url, smb2_get_error(ctx));
        continue;
      }
    }
    LARGE_INTEGER t0, t1, freq;
    QueryPerformanceCounter(&t0);
    size_t done = 0;
    while (done < len)
    {
      const u32 n = static_cast<u32>(std::min<size_t>(len - done, s->MaxRead()));
      const int got = smb2_pread(ctx, f->fh, data->data() + done, n, at + done);
      if (got <= 0)
        break;
      done += static_cast<size_t>(got);
    }
    QueryPerformanceCounter(&t1);
    QueryPerformanceFrequency(&freq);
    if (done == len)
    {
      std::lock_guard cl(s_cache_lock);
      s_read_us += static_cast<u64>((t1.QuadPart - t0.QuadPart) * 1000000 / std::max<LONGLONG>(freq.QuadPart, 1));
      s_read_bytes += done;
      return data;
    }
  }
  return nullptr;
}
}  // namespace

size_t ReadRemoteFile(RemoteFile* f, u64 offset, void* out, size_t length)
{
  if (!f || offset >= f->size)
    return 0;
  length = static_cast<size_t>(std::min<u64>(length, f->size - offset));
  size_t done = 0;
  while (done < length)
  {
    const u64 at = offset + done;
    const u64 piece = at / PIECE;
    std::shared_ptr<const std::vector<u8>> data;
    {
      std::lock_guard cl(s_cache_lock);
      auto it = s_pieces.find(PieceKey(f->url, piece));
      if (it != s_pieces.end())
      {
        it->second.used = ++s_clock;
        data = it->second.data;
        s_hits++;
      }
    }
    if (!data)
    {
      data = FetchPiece(f, piece);
      if (!data)
        break;
      std::lock_guard cl(s_cache_lock);
      Piece& p = s_pieces[PieceKey(f->url, piece)];
      if (p.data)
        s_cached -= p.data->size();
      p.data = data;
      p.used = ++s_clock;
      s_cached += data->size();
      while (s_cached > CACHE_BYTES && s_pieces.size() > 1)
      {
        auto oldest = s_pieces.begin();
        for (auto i = s_pieces.begin(); i != s_pieces.end(); ++i)
          if (i->second.used < oldest->second.used)
            oldest = i;
        s_cached -= oldest->second.data->size();
        s_pieces.erase(oldest);
      }
      if (++s_misses % 128 == 0)
        NOTICE_LOG_FMT(COMMON,
                       "Game Vault network game: {} pieces read, {} reads from the cache, {} MB kept, {:.1f} MB/s while "
                       "reading",
                       s_misses, s_hits, s_cached >> 20,
                       s_read_us ? s_read_bytes / 1.048576 / s_read_us : 0.0);
    }
    const size_t in = static_cast<size_t>(at - piece * PIECE);
    const size_t n = std::min<size_t>(length - done, data->size() - in);
    if (!n)
      break;
    std::memcpy(static_cast<u8*>(out) + done, data->data() + in, n);
    done += n;
  }
  return done;
}
}  // namespace File

#else   // not Windows: no network games

namespace File
{
bool IsRemotePath(const std::string&)
{
  return false;
}
void SetRemoteCredFile(const std::string&)
{
}
bool RemoteStat(const std::string&, u64*)
{
  return false;
}
RemoteFile* OpenRemoteFile(const std::string&)
{
  return nullptr;
}
RemoteFile* AddRefRemoteFile(RemoteFile* f)
{
  return f;
}
void ReleaseRemoteFile(RemoteFile*)
{
}
u64 RemoteFileSize(RemoteFile*)
{
  return 0;
}
size_t ReadRemoteFile(RemoteFile*, u64, void*, size_t)
{
  return 0;
}
}  // namespace File

#endif
