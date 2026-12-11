#include "install.h"
#include <windows.h>
#include <cstdio>
#include "../common/log.h"
#include "../common/text.h"
#include "crypto/sha256.h"
#include "http.h"

namespace acrc {

static const wchar_t* kState = L"Launcher";

bool read_file(const std::wstring& path, std::string& out) {
  out.clear();
  HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
  if (h == INVALID_HANDLE_VALUE) return false;
  LARGE_INTEGER size;
  bool ok = GetFileSizeEx(h, &size) && size.QuadPart < (512ll << 20);
  if (ok) {
    out.resize((size_t)size.QuadPart);
    DWORD got = 0;
    ok = out.empty() || (ReadFile(h, &out[0], (DWORD)out.size(), &got, nullptr) && got == out.size());
  }
  CloseHandle(h);
  return ok;
}

bool write_file_atomic(const std::wstring& path, const std::string& data) {
  std::wstring tmp = path + L".acr-tmp";
  HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) return false;
  DWORD w = 0;
  bool ok = data.empty() || (WriteFile(h, data.data(), (DWORD)data.size(), &w, nullptr) && w == data.size());
  CloseHandle(h);
  if (ok) ok = MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
  if (!ok) DeleteFileW(tmp.c_str());
  return ok;
}

static bool exists(const std::wstring& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }

static void make_parent_dirs(const std::wstring& path) {
  for (size_t i = 3; i < path.size(); i++)
    if (path[i] == L'\\') CreateDirectoryW(path.substr(0, i).c_str(), nullptr);
}

Installer::Installer(std::wstring game_dir) : game_(std::move(game_dir)) {
  if (!game_.empty() && game_.back() != L'\\' && game_.back() != L'/') game_ += L'\\';
}

std::wstring Installer::full(const std::string& rel) const {
  std::wstring w = widen(rel);
  for (auto& c : w) if (c == L'/') c = L'\\';
  return game_ + w;
}

bool Installer::looks_like_game_folder() const {
  return exists(game_ + L"ACRMP.exe") || exists(game_ + L"ACRSP.exe") || exists(game_ + L"AssassinsCreedRevelations.exe");
}

std::string Installer::manifest_url() const { return narrow(ini_get(state_file(), kState, L"ManifestUrl")); }
void Installer::set_manifest_url(const std::string& url) {
  WritePrivateProfileStringW(kState, L"ManifestUrl", widen(url).c_str(), state_file().c_str());
}

std::string Installer::normalize_server_url(const std::string& in) {
  std::string u = in;
  while (!u.empty() && (u.back() == ' ' || u.back() == '\r' || u.back() == '\n')) u.pop_back();
  size_t a = u.find_first_not_of(' ');
  u = a == std::string::npos ? "" : u.substr(a);
  if (u.find("://") == std::string::npos) u = "http://" + u;
  size_t path = u.find('/', u.find("://") + 3);
  if (path == std::string::npos || path == u.size() - 1) {
    if (path == std::string::npos) u += '/';
    u += "acr/client/manifest.txt";
  } else if (u.back() == '/') {
    u += "manifest.txt";
  }
  return u;
}

bool Installer::fetch_manifest(dist::Manifest& m, std::string& err) const {
  std::string url = manifest_url();
  if (url.empty()) { err = "no server set up yet (run: acr-launcher setup <server>)"; return false; }
  std::string body;
  if (!http_get(url, body, err, 1 << 20)) return false;
  if (!m.parse(body, err)) { err = "bad manifest from " + url + ": " + err; return false; }
  return true;
}

std::string Installer::file_sha256(const std::string& rel) const {
  std::string data;
  if (!read_file(full(rel), data)) return "";
  return crypto::sha256_hex(reinterpret_cast<const uint8_t*>(data.data()), data.size());
}

bool Installer::install_file(const std::string& rel, const std::string& data, std::string& err) {
  std::wstring path = full(rel);
  std::wstring key = widen(rel);
  std::wstring st = state_file();
  bool ours = !ini_get(st, L"Installed", key.c_str()).empty();
  if (exists(path) && !ours && ini_get(st, L"Backups", key.c_str()).empty()) {
    // Somebody else's file (for example Animus Network's dinput8.dll): keep it for uninstall.
    std::wstring backup = path + L".acr-backup";
    if (!CopyFileW(path.c_str(), backup.c_str(), FALSE)) { err = "could not back up " + rel; return false; }
    WritePrivateProfileStringW(L"Backups", key.c_str(), (key + L".acr-backup").c_str(), st.c_str());
    std::printf("    kept the old %s as %s.acr-backup\n", rel.c_str(), rel.c_str());
  }
  make_parent_dirs(path);
  if (!write_file_atomic(path, data)) {
    err = "could not write " + rel + " (is the game running?)";
    return false;
  }
  WritePrivateProfileStringW(L"Installed", key.c_str(),
                             widen(crypto::sha256_hex(reinterpret_cast<const uint8_t*>(data.data()), data.size())).c_str(), st.c_str());
  return true;
}

static bool download_verified(const std::string& base, const dist::ManifestFile& f, std::string& data, std::string& err) {
  std::string url = dist::resolve_url(base, f.url.empty() ? f.path : f.url);
  std::printf("  downloading %s\n", f.path.c_str());
  if (!http_get(url, data, err, f.size + 1)) return false;
  std::string sha = crypto::sha256_hex(reinterpret_cast<const uint8_t*>(data.data()), data.size());
  if (data.size() != f.size || sha != f.sha256) {
    err = f.path + " does not match the manifest (size " + std::to_string(data.size()) + ", sha256 " + sha + ")";
    return false;
  }
  return true;
}

bool Installer::sync_files(const dist::Manifest& m, std::string& err) {
  std::string base = manifest_url();
  int updated = 0;
  for (const auto& f : m.files) {
    if (f.game_file) continue;
    if (_stricmp(f.path.c_str(), "acr-client.ini") == 0 || _stricmp(f.path.c_str(), "acr-launcher.ini") == 0) {
      std::printf("  skipping %s: the launcher writes this file itself\n", f.path.c_str());
      continue;
    }
    if (file_sha256(f.path) == f.sha256) {
      // Already the right file; just remember it is ours.
      if (ini_get(state_file(), L"Installed", widen(f.path).c_str()).empty() && ini_get(state_file(), L"Backups", widen(f.path).c_str()).empty())
        WritePrivateProfileStringW(L"Installed", widen(f.path).c_str(), widen(f.sha256).c_str(), state_file().c_str());
      continue;
    }
    std::string data;
    if (!download_verified(base, f, data, err)) return false;
    if (!install_file(f.path, data, err)) return false;
    updated++;
  }
  std::printf("  client files: %d updated, %d up to date\n", updated, (int)m.files.size() - updated);
  CLOG_I("sync: %d file(s) updated", updated);
  return true;
}

bool Installer::fetch_game_files(const dist::Manifest& m, std::string& err) {
  std::string base = manifest_url();
  for (const auto& f : m.files) {
    if (!f.game_file || file_sha256(f.path) == f.sha256) continue;
    std::string data;
    if (!download_verified(base, f, data, err)) return false;
    if (!install_file(f.path, data, err)) return false;
  }
  return true;
}

void Installer::write_client_config(const dist::Manifest& m, const std::string& user, const std::wstring& password) {
  std::wstring ini = client_ini();
  if (!m.server_host.empty()) WritePrivateProfileStringW(L"Server", L"Host", widen(m.server_host).c_str(), ini.c_str());
  if (!user.empty()) {
    WritePrivateProfileStringW(L"Account", L"Username", widen(user).c_str(), ini.c_str());
    WritePrivateProfileStringW(L"Account", L"Password", password.c_str(), ini.c_str());
  }
  if (ini_get(ini, L"Account", L"CdKey").empty())
    WritePrivateProfileStringW(L"Account", L"CdKey", L"AAAA-AAAA-AAAA-AAAA", ini.c_str());
}

bool Installer::has_account() const { return !ini_get(client_ini(), L"Account", L"Username").empty(); }

bool Installer::uninstall(std::string& err) {
  std::wstring st = state_file();
  wchar_t keys[16384];
  DWORD n = GetPrivateProfileStringW(L"Installed", nullptr, L"", keys, 16384, st.c_str());
  for (const wchar_t* k = keys; k < keys + n && *k; k += wcslen(k) + 1) {
    std::string rel = narrow(k);
    std::wstring backup = ini_get(st, L"Backups", k);
    if (!backup.empty()) {
      std::wstring b = game_ + backup;
      if (!MoveFileExW(b.c_str(), full(rel).c_str(), MOVEFILE_REPLACE_EXISTING)) { err = "could not restore " + rel; return false; }
      std::printf("  restored %s\n", rel.c_str());
    } else {
      DeleteFileW(full(rel).c_str());
      std::printf("  removed %s\n", rel.c_str());
    }
  }
  DeleteFileW(st.c_str());
  std::printf("  acr-client.ini and your saves in acr-saves were left in place.\n");
  return true;
}

bool Installer::launch(const std::wstring& extra_args, std::string& err) const {
  std::wstring exe = game_ + L"ACRMP.exe";
  std::wstring cmd = L"\"" + exe + L"\"" + (extra_args.empty() ? L"" : L" " + extra_args);
  STARTUPINFOW si{};
  si.cb = sizeof si;
  PROCESS_INFORMATION pi{};
  if (!CreateProcessW(exe.c_str(), &cmd[0], nullptr, nullptr, FALSE, 0, nullptr, game_.c_str(), &si, &pi)) {
    err = "could not start ACRMP.exe (error " + std::to_string(GetLastError()) + ")";
    return false;
  }
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  return true;
}

}  // namespace acrc
