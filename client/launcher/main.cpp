// acr-launcher: installs the open-source client files for an Assassin's Creed Revelations
// community server and starts the multiplayer game.
//
//   acr-launcher                        first run: asks for a server and an account; then updates and plays
//   acr-launcher setup <server> [--user NAME] [--password PASS] [--get-game-files]
//   acr-launcher update                 re-check the server's client files
//   acr-launcher play [game arguments]  update, check ACRMP.exe, start the game
//   acr-launcher verify                 show what is installed and whether ACRMP.exe is a known build
//   acr-launcher uninstall              remove our files and put back the ones we replaced
//   acr-launcher hash <file>            print a file's SHA-256 (for server operators)
//   --game <folder>                     game folder (default: the folder acr-launcher.exe is in)
//
// It never downloads Ubisoft files on its own. A server may list the multiplayer executable as a
// "game_file" when its operator has the right to share it; the launcher fetches that only with
// --get-game-files or after asking.
#include <windows.h>
#include <cstdio>
#include <cwchar>
#include <iostream>
#include <string>
#include <vector>
#include "../common/log.h"
#include "../common/text.h"
#include "../common/version.h"
#include "crypto/sha256.h"
#include "install.h"

using namespace acrc;

namespace {

// SHA-256 of ACRMP.exe builds known to work with acr-dedicated-server. A server's manifest can
// add others (acrmp_sha256 lines).
const char* kKnownAcrmp[] = {
    "a3e6d2bf77387bba3e79658c3df9f37f40636234121575da93bc427aac4b6be6",  // v1.03, as installed by the Animus Network launcher
};

std::string prompt(const char* q, bool secret = false) {
  std::printf("%s", q);
  std::fflush(stdout);
  HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
  DWORD mode = 0;
  bool console = GetConsoleMode(in, &mode);
  if (secret && console) SetConsoleMode(in, mode & ~ENABLE_ECHO_INPUT);
  std::wstring w;
  if (console) {
    wchar_t buf[512];
    DWORD got = 0;
    if (ReadConsoleW(in, buf, 511, &got, nullptr)) w.assign(buf, got);
  } else {
    std::getline(std::wcin, w);
  }
  if (secret && console) { SetConsoleMode(in, mode); std::printf("\n"); }
  while (!w.empty() && (w.back() == L'\r' || w.back() == L'\n')) w.pop_back();
  return narrow(w);
}

bool yes(const char* q) {
  std::string a = prompt(q);
  return !a.empty() && (a[0] == 'y' || a[0] == 'Y');
}

int fail(const std::string& err) {
  std::printf("error: %s\n", err.c_str());
  CLOG_E("%s", err.c_str());
  return 1;
}

// "http://host:8080/x" -> "host"
std::string host_of(const std::string& url) {
  size_t a = url.find("://");
  a = a == std::string::npos ? 0 : a + 3;
  size_t b = url.find_first_of(":/?#", a);
  return url.substr(a, b == std::string::npos ? std::string::npos : b - a);
}

std::string direct_host(const Installer& inst) {
  return narrow(ini_get(inst.state_file(), L"Launcher", L"DirectHost"));
}

bool known_acrmp(const std::string& sha, const dist::Manifest* m) {
  for (auto* k : kKnownAcrmp) if (sha == k) return true;
  return m && m->accepts_acrmp(sha);
}

// Checks ACRMP.exe; offers the server's copy when the player has none and the operator hosts one.
bool check_acrmp(Installer& inst, const dist::Manifest* m, bool get_game_files, bool interactive, std::string& err) {
  std::string sha = inst.file_sha256("ACRMP.exe");
  if (sha.empty()) {
    bool offered = false;
    if (m) for (auto& f : m->files) if (f.game_file && _stricmp(f.path.c_str(), "ACRMP.exe") == 0) offered = true;
    if (offered && (get_game_files || (interactive && yes("ACRMP.exe is missing. This server offers a copy. Download it? [y/N] ")))) {
      std::printf("Only use files you have the right to. Downloading from the server operator...\n");
      if (!inst.fetch_game_files(*m, err)) return false;
      sha = inst.file_sha256("ACRMP.exe");
    } else {
      err = "ACRMP.exe is not in the game folder. The store version no longer ships it; copy your own "
            "ACRMP.exe (v1.03) into the folder, see docs/CLIENT.md.";
      return false;
    }
  }
  if (known_acrmp(sha, m)) {
    std::printf("  ACRMP.exe: known build\n");
    return true;
  }
  std::printf("  ACRMP.exe: unknown build (sha256 %s).\n  The injector was written for v1.03; other builds may not work.\n", sha.c_str());
  return true;
}

int cmd_setup(Installer& inst, const std::string& server, std::string user, std::string pass, bool get_game_files, bool interactive) {
  std::string url = Installer::normalize_server_url(server);
  std::printf("Server manifest: %s\n", url.c_str());
  inst.set_manifest_url(url);
  WritePrivateProfileStringW(L"Launcher", L"DirectHost", nullptr, inst.state_file().c_str());
  dist::Manifest m;
  std::string err;
  if (!inst.fetch_manifest(m, err)) {
    // A server that publishes no client files (for example one started just for testing):
    // point the injector already in the game folder at its host and go on.
    if (err.rfind("HTTP 404", 0) != 0) return fail(err);
    if (inst.file_sha256("dinput8.dll").empty()) return fail("the server publishes no client files and dinput8.dll is not in the game folder");
    std::printf("The server publishes no client files; using the injector already in the game folder.\n");
    m = dist::Manifest{};
    m.server_host = host_of(url);
    inst.set_manifest_url("");
    WritePrivateProfileStringW(L"Launcher", L"DirectHost", widen(m.server_host).c_str(), inst.state_file().c_str());
  } else {
    std::printf("Server: %s\n", m.name.empty() ? "(unnamed)" : m.name.c_str());
    if (!inst.sync_files(m, err)) return fail(err);
  }
  if (user.empty() && interactive && !inst.has_account()) {
    std::printf("\nYour account on this server is created the first time you log in:\n");
    user = prompt("  user name: ");
    pass = prompt("  password (do not reuse a real password): ", true);
  }
  inst.write_client_config(m, user, widen(pass));
  if (!check_acrmp(inst, &m, get_game_files, interactive, err)) std::printf("warning: %s\n", err.c_str());
  std::printf("Done. Start the game with: acr-launcher play\n");
  return 0;
}

int cmd_update(Installer& inst, dist::Manifest* out) {
  dist::Manifest m;
  std::string err;
  if (inst.manifest_url().empty() && !direct_host(inst).empty()) {
    m.server_host = direct_host(inst);  // set up without client files: nothing to download
    inst.write_client_config(m, "", L"");
    if (out) *out = m;
    return 0;
  }
  if (!inst.fetch_manifest(m, err)) return fail(err);
  if (!inst.sync_files(m, err)) return fail(err);
  inst.write_client_config(m, "", L"");
  if (out) *out = m;
  return 0;
}

int cmd_play(Installer& inst, const std::wstring& args, bool interactive) {
  dist::Manifest m;
  bool have_manifest = cmd_update(inst, &m) == 0;
  if (!have_manifest) std::printf("Could not update from the server; starting with the files already installed.\n");
  std::string err;
  if (!check_acrmp(inst, have_manifest ? &m : nullptr, false, interactive, err)) return fail(err);
  if (inst.file_sha256("dinput8.dll").empty()) return fail("dinput8.dll (the injector) is missing; run setup again");
  if (!inst.launch(args, err)) return fail(err);
  std::printf("Game started.\n");
  return 0;
}

int cmd_verify(Installer& inst) {
  std::printf("Game folder: %s\n", narrow(inst.game_dir()).c_str());
  std::printf("Server manifest: %s\n", inst.manifest_url().empty() ? "(none)" : inst.manifest_url().c_str());
  std::string acr = inst.file_sha256("ACRMP.exe");
  std::printf("ACRMP.exe: %s %s\n", acr.empty() ? "missing" : acr.c_str(), acr.empty() ? "" : (known_acrmp(acr, nullptr) ? "(known)" : "(unknown build)"));
  dist::Manifest m;
  std::string err;
  if (!inst.fetch_manifest(m, err)) { std::printf("Server: %s\n", err.c_str()); return 1; }
  int bad = 0;
  for (auto& f : m.files) {
    std::string sha = inst.file_sha256(f.path);
    const char* state = sha == f.sha256 ? "ok" : sha.empty() ? "missing" : "different";
    if (sha != f.sha256) bad++;
    std::printf("  %-28s %s%s\n", f.path.c_str(), state, f.game_file ? " (game file, optional)" : "");
  }
  return bad ? 1 : 0;
}

int cmd_hash(const std::wstring& path) {
  std::string data;
  if (!read_file(path, data)) return fail("cannot read " + narrow(path));
  std::printf("%s  %u bytes  %s\n", crypto::sha256_hex(reinterpret_cast<const uint8_t*>(data.data()), data.size()).c_str(),
              (unsigned)data.size(), narrow(path).c_str());
  return 0;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
  SetConsoleOutputCP(CP_UTF8);
  std::vector<std::wstring> args(argv + 1, argv + argc);
  std::wstring game = module_dir(nullptr);
  std::string user, pass;
  bool get_game_files = false;
  std::vector<std::wstring> pos;
  std::wstring passthrough;
  for (size_t i = 0; i < args.size(); i++) {
    const std::wstring& a = args[i];
    if (a == L"--game" && i + 1 < args.size()) game = args[++i];
    else if (a == L"--user" && i + 1 < args.size()) user = narrow(args[++i]);
    else if (a == L"--password" && i + 1 < args.size()) pass = narrow(args[++i]);
    else if (a == L"--get-game-files") get_game_files = true;
    else if (a == L"--") { for (size_t j = i + 1; j < args.size(); j++) passthrough += (passthrough.empty() ? L"" : L" ") + args[j]; break; }
    else if (a == L"-h" || a == L"--help" || a == L"/?") { pos = {L"help"}; break; }
    else pos.push_back(a);
  }
  Installer inst(game);
  log_open(inst.game_dir() + L"acr-launcher.log", "acr-launcher " ACR_CLIENT_VERSION);
  std::printf("acr-launcher %s (open source, MIT)\n", ACR_CLIENT_VERSION);

  std::wstring cmd = pos.empty() ? L"" : pos[0];
  if (cmd == L"help") {
    std::printf("usage: acr-launcher [setup <server> | update | play [-- args] | verify | uninstall | hash <file>]\n"
                "       options: --game <folder> --user <name> --password <pass> --get-game-files\n");
    return 0;
  }
  if (cmd == L"hash") return pos.size() > 1 ? cmd_hash(pos[1]) : fail("usage: acr-launcher hash <file>");
  if (!inst.looks_like_game_folder())
    return fail(narrow(inst.game_dir()) + " is not an Assassin's Creed Revelations folder (use --game <folder>)");

  if (cmd == L"setup") {
    if (pos.size() < 2) return fail("usage: acr-launcher setup <server address or manifest URL>");
    return cmd_setup(inst, narrow(pos[1]), user, pass, get_game_files, true);
  }
  if (cmd == L"update") return cmd_update(inst, nullptr);
  if (cmd == L"play") return cmd_play(inst, passthrough, true);
  if (cmd == L"verify") return cmd_verify(inst);
  if (cmd == L"uninstall") {
    std::string err;
    return inst.uninstall(err) ? 0 : fail(err);
  }
  if (!cmd.empty()) return fail("unknown command " + narrow(cmd) + " (try --help)");

  // Double-clicked: set up on first run, then play.
  int rc = 0;
  if (inst.manifest_url().empty() && direct_host(inst).empty()) {
    std::string server = prompt("Server address (for example 203.0.113.5 or https://example.org/acr/client/): ");
    if (server.empty()) return fail("no server given");
    rc = cmd_setup(inst, server, user, pass, get_game_files, true);
  }
  if (rc == 0) rc = cmd_play(inst, passthrough, true);
  if (rc != 0) prompt("Press Enter to close.");
  return rc;
}
