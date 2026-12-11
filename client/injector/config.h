#pragma once
#include <string>
#include <vector>

namespace acrc {

// Settings from acr-client.ini in the game folder. See acr-client.ini.example.
struct InjectorConfig {
  // [Server]
  std::string host = "127.0.0.1";                                   // where redirected hosts go
  std::vector<std::string> redirect_hosts = {"onlineconfigservice.ubi.com"};
  // [Account]
  std::string username;
  std::wstring password;
  std::string cd_key = "AAAA-AAAA-AAAA-AAAA";
  // [Game]
  std::vector<std::wstring> executables = {L"ACRMP.exe"};           // processes the injector acts in
  unsigned product_id = 40;                                         // Uplay/Orbit product id of ACR
  std::wstring save_dir = L"acr-saves";                             // relative to the game folder
  bool import_animus_saves = true;                                  // copy orbit\saves on first run
  // [Fixes]
  bool cpu_affinity = true;                                         // keep the game off CPU 0
  // [Log]
  bool log = true;
  std::wstring log_file = L"acr-client.log";

  bool load(const std::wstring& path);
};

extern InjectorConfig g_cfg;
extern std::wstring g_game_dir;  // with trailing backslash

}  // namespace acrc
