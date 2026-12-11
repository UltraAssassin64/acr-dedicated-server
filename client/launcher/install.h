#pragma once
#include <string>
#include <vector>
#include "crypto/sha256.h"
#include "dist/client_manifest.h"

namespace acrc {
namespace dist = ::acr::dist;
namespace crypto = ::acr::crypto;

// Everything the launcher does to a game folder. State lives in <game>\acr-launcher.ini:
//   [Launcher] ManifestUrl=...      the server's manifest
//   [Installed] <path>=<sha256>     files we put there (removed again by uninstall)
//   [Backups]   <path>=<backup>     files we replaced (restored by uninstall)
class Installer {
 public:
  explicit Installer(std::wstring game_dir);

  const std::wstring& game_dir() const { return game_; }
  std::wstring state_file() const { return game_ + L"acr-launcher.ini"; }
  std::wstring client_ini() const { return game_ + L"acr-client.ini"; }
  bool looks_like_game_folder() const;

  std::string manifest_url() const;
  void set_manifest_url(const std::string& url);
  // "1.2.3.4", "host:8080", "http://host" -> http://host/acr/client/manifest.txt; full URLs unchanged.
  static std::string normalize_server_url(const std::string& in);

  bool fetch_manifest(dist::Manifest& m, std::string& err) const;
  // Downloads and installs every "file" entry whose local copy is missing or different.
  bool sync_files(const dist::Manifest& m, std::string& err);
  // Downloads the operator-hosted "game_file" entries (only when the player asked for them).
  bool fetch_game_files(const dist::Manifest& m, std::string& err);
  // Writes [Server] Host (and the account when given) into acr-client.ini, keeping other keys.
  void write_client_config(const dist::Manifest& m, const std::string& user, const std::wstring& password);
  bool has_account() const;

  // SHA-256 of a file in the game folder, "" if missing.
  std::string file_sha256(const std::string& rel) const;
  bool uninstall(std::string& err);
  bool launch(const std::wstring& extra_args, std::string& err) const;

 private:
  bool install_file(const std::string& rel, const std::string& data, std::string& err);
  std::wstring full(const std::string& rel) const;
  std::wstring game_;
};

bool read_file(const std::wstring& path, std::string& out);
bool write_file_atomic(const std::wstring& path, const std::string& data);

}  // namespace acrc
