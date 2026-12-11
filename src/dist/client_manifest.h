#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace acr::dist {

// The client file manifest: a small text file a server (or any static web host) publishes so the
// Windows launcher can install and update the client files for that server.
//
//   format = 1
//   name = Example community server
//   server_host = 203.0.113.5          # where the injector sends onlineconfigservice.ubi.com
//   acrmp_sha256 = <hex>               # accepted ACRMP.exe builds (repeatable)
//   file = dinput8.dll <sha256> <size> [url]
//   game_file = ACRMP.exe <sha256> <size> <url>
//
// "file" entries are our own files (injector, configs) and are installed into the game folder.
// "game_file" entries are files only the operator may have the right to share (for example the
// multiplayer executable); the launcher downloads them only when the player asks for it.
// URLs are optional for "file"; a relative URL or a missing one is resolved against the manifest's
// own URL directory.
struct ManifestFile {
  std::string path;     // relative to the game folder, '/' separated
  std::string sha256;   // lower-case hex
  uint64_t size = 0;
  std::string url;      // may be empty or relative
  bool game_file = false;
};

struct Manifest {
  int format = 1;
  std::string name;
  std::string server_host;
  std::vector<std::string> acrmp_sha256;
  std::vector<ManifestFile> files;

  // Returns false and sets err on the first malformed line.
  bool parse(const std::string& text, std::string& err);
  std::string serialize() const;
  bool accepts_acrmp(const std::string& sha) const;
};

// True if p is a plain relative path inside the game folder: no drive, no root, no "..",
// no empty segments, and printable characters only.
bool is_safe_relative_path(const std::string& p);
// Our own client files may not replace the game's executables or data archives.
bool is_protected_game_path(const std::string& p);
// Resolve url against base (the manifest URL). Absolute http(s) URLs are returned unchanged.
std::string resolve_url(const std::string& base, const std::string& url);

}  // namespace acr::dist
