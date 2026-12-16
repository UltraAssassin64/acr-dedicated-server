#include "orbit_api.h"
#include <cstring>
#include <cwchar>
#include <memory>
#include <string>
#include <vector>
#include "../common/log.h"
#include "../common/text.h"
#include "config.h"
#include "iat.h"

namespace acrc::orbit {
namespace {

// ---- save storage -------------------------------------------------------------------------
// <game>\<SaveDir>\<productId>_<saveId>.sav, plus .name holding the save's display name (UTF-8).

struct SaveEntry {
  unsigned id = 0;
  unsigned size = 0;
  std::wstring name;
};

std::wstring save_root() {
  std::wstring d = g_cfg.save_dir;
  if (d.size() < 2 || d[1] != L':') d = g_game_dir + d;
  if (d.back() != L'\\' && d.back() != L'/') d += L'\\';
  return d;
}
std::wstring save_path(unsigned product, unsigned id, const wchar_t* ext) {
  return save_root() + std::to_wstring(product) + L"_" + std::to_wstring(id) + ext;
}

std::string read_small_file(const std::wstring& p) {
  std::string s;
  HANDLE h = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
  if (h == INVALID_HANDLE_VALUE) return s;
  DWORD size = GetFileSize(h, nullptr), got = 0;
  if (size != INVALID_FILE_SIZE && size < (64u << 20)) {
    s.resize(size);
    if (!ReadFile(h, &s[0], size, &got, nullptr)) got = 0;
    s.resize(got);
  }
  CloseHandle(h);
  return s;
}
bool write_file(const std::wstring& p, const void* data, size_t n) {
  HANDLE h = CreateFileW(p.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) return false;
  DWORD w = 0;
  bool ok = WriteFile(h, data, (DWORD)n, &w, nullptr) && w == n;
  CloseHandle(h);
  return ok;
}

// First run after Animus Network: copy its emulator's saves (orbit\saves\<id>.sav, names in
// manifest.ini) so the player keeps their multiplayer progress.
void import_animus_saves(unsigned product) {
  std::wstring src = g_game_dir + L"orbit\\saves\\";
  std::wstring manifest = src + L"manifest.ini";
  if (GetFileAttributesW(manifest.c_str()) == INVALID_FILE_ATTRIBUTES) return;
  int copied = 0;
  for (unsigned id = 0; id < 64; id++) {
    std::wstring from = src + std::to_wstring(id) + L".sav";
    if (GetFileAttributesW(from.c_str()) == INVALID_FILE_ATTRIBUTES) continue;
    std::wstring to = save_path(product, id, L".sav");
    if (GetFileAttributesW(to.c_str()) != INVALID_FILE_ATTRIBUTES) continue;
    if (!CopyFileW(from.c_str(), to.c_str(), TRUE)) continue;
    std::wstring sec = L"save_" + std::to_wstring(id);
    std::string name = narrow(ini_get(manifest, sec.c_str(), L"name", L""));
    write_file(save_path(product, id, L".name"), name.data(), name.size());
    copied++;
  }
  if (copied) CLOG_I("imported %d save(s) from orbit\\saves", copied);
}

std::vector<SaveEntry> list_saves(unsigned product) {
  CreateDirectoryW(save_root().c_str(), nullptr);
  static bool imported = false;
  if (!imported && g_cfg.import_animus_saves) { imported = true; import_animus_saves(product); }
  std::vector<SaveEntry> out;
  std::wstring pattern = save_root() + std::to_wstring(product) + L"_*.sav";
  WIN32_FIND_DATAW fd;
  HANDLE h = FindFirstFileW(pattern.c_str(), &fd);
  if (h == INVALID_HANDLE_VALUE) return out;
  do {
    std::wstring f = fd.cFileName;
    size_t us = f.find(L'_'), dot = f.rfind(L'.');
    if (us == std::wstring::npos || dot == std::wstring::npos || dot <= us + 1) continue;
    SaveEntry e;
    e.id = (unsigned)_wtoi(f.substr(us + 1, dot - us - 1).c_str());
    e.size = fd.nFileSizeLow;
    e.name = widen(read_small_file(save_path(product, e.id, L".name")));
    out.push_back(e);
  } while (FindNextFileW(h, &fd));
  FindClose(h);
  return out;
}

unsigned g_next_request = 1;
std::vector<SaveEntry> g_list;                 // backing data for the last GetSavegameList
std::unique_ptr<SaveEntry*[]> g_list_objects;  // the 4-byte SavegameInfo objects handed to the game
std::wstring g_loc_text;

}  // namespace

// ---- SavegameInfo: 4 bytes, a pointer to our SaveEntry --------------------------------------
class SavegameInfo {
 public:
  const wchar_t* ACR_THISCALL GetName() { return entry_->name.c_str(); }
  unsigned ACR_THISCALL GetSize() { return entry_->size; }
  unsigned ACR_THISCALL GetSavegameId() { return entry_->id; }
 private:
  SaveEntry* entry_;
};
static_assert(sizeof(SavegameInfo) == sizeof(void*), "SavegameInfo must be pointer-sized");

// ---- SavegameReader -------------------------------------------------------------------------
class SavegameReader {
 public:
  SavegameReader(unsigned product, unsigned id) : path_(save_path(product, id, L".sav")) {}
  void ACR_THISCALL Read(unsigned requestId, ISavegameReadListener* l, unsigned offset, void* buffer, unsigned n) {
    DWORD got = 0;
    HANDLE h = CreateFileW(path_.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
      if (SetFilePointer(h, (LONG)offset, nullptr, FILE_BEGIN) != INVALID_SET_FILE_POINTER) ReadFile(h, buffer, n, &got, nullptr);
      CloseHandle(h);
    }
    CLOG_I("SavegameReader::Read %s offset %u: %u of %u bytes", narrow(file_name(path_)).c_str(), offset, (unsigned)got, n);
    if (l) l->Done(requestId, got);
  }
  void ACR_THISCALL Close() {}
 private:
  std::wstring path_;
};

// ---- SavegameWriter: writes go to a .tmp file that Close(true) moves over the save ----------
class SavegameWriter {
 public:
  SavegameWriter(unsigned product, unsigned id)
      : path_(save_path(product, id, L".sav")), name_path_(save_path(product, id, L".name")), tmp_(path_ + L".tmp") {}
  bool ACR_THISCALL SetName(wchar_t* name) {
    std::string n = narrow(name ? name : L"");
    CLOG_I("SavegameWriter::SetName %s", n.c_str());
    return write_file(name_path_, n.data(), n.size());
  }
  void ACR_THISCALL Write(unsigned requestId, ISavegameWriteListener* l, void* data, unsigned n) {
    DWORD w = 0;
    HANDLE h = CreateFileW(tmp_.c_str(), GENERIC_WRITE, 0, nullptr, started_ ? OPEN_ALWAYS : CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
      SetFilePointer(h, 0, nullptr, FILE_END);
      WriteFile(h, data, n, &w, nullptr);
      CloseHandle(h);
      started_ = true;
    }
    CLOG_I("SavegameWriter::Write %u of %u bytes", (unsigned)w, n);
    if (l) l->Done(requestId, w);
  }
  void ACR_THISCALL Close(bool commit) {
    if (started_ && commit) {
      if (!MoveFileExW(tmp_.c_str(), path_.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        CLOG_E("could not save %s (error %lu)", narrow(path_).c_str(), GetLastError());
    } else {
      DeleteFileW(tmp_.c_str());
    }
    CLOG_I("SavegameWriter::Close(%d)", commit ? 1 : 0);
    started_ = false;
  }
 private:
  std::wstring path_, name_path_, tmp_;
  bool started_ = false;
};

// ---- OrbitClient: the game allocates it; we only use the first 4 bytes ------------------------
class OrbitClient {
 public:
  OrbitClient* ACR_THISCALL Construct() {
    impl_ = nullptr;
    CLOG_I("OrbitClient created");
    return this;
  }
  void ACR_THISCALL Destruct() { CLOG_I("OrbitClient destroyed"); }
  void ACR_THISCALL Update() {}
  unsigned ACR_THISCALL GetRequestUniqueId() { return g_next_request++; }
  unsigned ACR_THISCALL GetInstallationErrorNum() { return 0; }
  wchar_t* ACR_THISCALL GetInstallationErrorString(const char*) {
    static wchar_t empty[1] = {0};
    return empty;
  }
  // false = "the launcher did not take over, keep running". true would make the game exit.
  bool ACR_THISCALL StartLauncher(unsigned a, unsigned b, const char* lang, const char* args) {
    CLOG_I("StartLauncher(%u, %u, %s, %s): running without a launcher", a, b, lang ? lang : "", args ? args : "");
    return false;
  }
  // Used by the "switch to single player" menu entry (ACRSP.exe). Any argument that names an .exe
  // is the program; the other two are its arguments and working folder.
  void ACR_THISCALL StartProcess(wchar_t* a, wchar_t* b, wchar_t* c) {
    std::wstring s[3] = {a ? a : L"", b ? b : L"", c ? c : L""};
    CLOG_I("StartProcess('%s', '%s', '%s')", narrow(s[0]).c_str(), narrow(s[1]).c_str(), narrow(s[2]).c_str());
    int exe = 0;
    for (int i = 0; i < 3; i++) {
      std::wstring l = s[i];
      for (auto& ch : l) ch = (wchar_t)towlower(ch);
      if (l.find(L".exe") != std::wstring::npos) { exe = i; break; }
    }
    std::wstring program = s[exe], args, dir;
    for (int i = 0; i < 3; i++) {
      if (i == exe || s[i].empty()) continue;
      DWORD attr = GetFileAttributesW(s[i].c_str());
      if (dir.empty() && attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY)) dir = s[i];
      else args += (args.empty() ? L"" : L" ") + s[i];
    }
    if (program.find(L'\\') == std::wstring::npos && program.find(L'/') == std::wstring::npos) program = g_game_dir + program;
    std::wstring cmd = L"\"" + program + L"\" " + args;
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi = {};
    if (CreateProcessW(program.c_str(), &cmd[0], nullptr, nullptr, FALSE, 0, nullptr,
                       dir.empty() ? g_game_dir.c_str() : dir.c_str(), &si, &pi)) {
      CloseHandle(pi.hThread);
      CloseHandle(pi.hProcess);
    } else {
      CLOG_E("StartProcess failed (error %lu)", GetLastError());
    }
  }
  // Localised launcher strings; the game shows what we return. Echo the id.
  const wchar_t* ACR_THISCALL GetLocText(const wchar_t* id, const char*) {
    g_loc_text = id ? id : L"";
    return g_loc_text.c_str();
  }
  void ACR_THISCALL GetLoginDetails(unsigned requestId, IGetLoginDetailsListener* l) {
    std::string user = g_cfg.username.empty() ? "Player" : g_cfg.username;
    if (g_cfg.username.empty()) CLOG_W("no [Account] Username in acr-client.ini; logging in as 'Player'");
    CLOG_I("GetLoginDetails: account '%s'", user.c_str());
    if (l) l->Done(requestId, user.c_str(), g_cfg.password.c_str(), g_cfg.cd_key.c_str());
  }
  void ACR_THISCALL GetSavegameList(unsigned requestId, IGetSavegameListListener* l, unsigned product) {
    g_list = list_saves(product);
    g_list_objects.reset(new SaveEntry*[g_list.size() + 1]);
    for (size_t i = 0; i < g_list.size(); i++) g_list_objects[i] = &g_list[i];
    CLOG_I("GetSavegameList(product %u): %u save(s)", product, (unsigned)g_list.size());
    if (l) l->Done(requestId, reinterpret_cast<SavegameInfo*>(g_list_objects.get()), (unsigned)g_list.size());
  }
  void ACR_THISCALL GetSavegameReader(unsigned requestId, IGetSavegameReaderListener* l, unsigned product, unsigned id) {
    CLOG_I("GetSavegameReader(product %u, save %u)", product, id);
    // Readers and writers are tiny and the game opens a handful per session; they are kept
    // for the life of the process so a late Close() can never touch freed memory.
    if (GetFileAttributesW(save_path(product, id, L".sav").c_str()) == INVALID_FILE_ATTRIBUTES) {
      CLOG_W("GetSavegameReader: save %u does not exist", id);
      if (l) l->Done(requestId, 1, nullptr);
      return;
    }
    auto* r = new SavegameReader(product, id);
    if (l) l->Done(requestId, 0, r);  // 0 = success (this used to pass the save id, so the game ignored the save)
  }
  void ACR_THISCALL GetSavegameWriter(unsigned requestId, IGetSavegameWriterListener* l, unsigned product, unsigned id, bool open) {
    CLOG_I("GetSavegameWriter(product %u, save %u, open %d)", product, id, open ? 1 : 0);
    CreateDirectoryW(save_root().c_str(), nullptr);
    auto* w = new SavegameWriter(product, id);
    if (l) l->Done(requestId, 0, w);  // 0 = success (a non-zero value made the game skip saving)
  }
  void ACR_THISCALL RemoveSavegame(unsigned requestId, IRemoveSavegameListener* l, unsigned product, unsigned id) {
    bool ok = DeleteFileW(save_path(product, id, L".sav").c_str()) != 0;
    DeleteFileW(save_path(product, id, L".name").c_str());
    CLOG_I("RemoveSavegame(product %u, save %u): %s", product, id, ok ? "removed" : "not found");
    if (l) l->Done(requestId, ok);
  }
 private:
  void* impl_;
};

namespace {
// A non-virtual member function's address as a plain code pointer. MSVC member pointers to these
// classes are 4 bytes; GCC's are {code, this-adjustment} and the first word is the code.
template <typename F>
void* code_of(F f) {
  static_assert(sizeof(F) >= sizeof(void*), "unexpected member pointer size");
  void* p;
  std::memcpy(&p, &f, sizeof p);
  return p;
}

struct Export {
  const char* name;
  void* fn;
};
}  // namespace

int install(HMODULE game) {
  const Export table[] = {
      {"??0OrbitClient@orbitclient@mg@@QAE@XZ", code_of(&OrbitClient::Construct)},
      {"??1OrbitClient@orbitclient@mg@@QAE@XZ", code_of(&OrbitClient::Destruct)},
      {"?Update@OrbitClient@orbitclient@mg@@QAEXXZ", code_of(&OrbitClient::Update)},
      {"?GetRequestUniqueId@OrbitClient@orbitclient@mg@@QAEIXZ", code_of(&OrbitClient::GetRequestUniqueId)},
      {"?GetInstallationErrorNum@OrbitClient@orbitclient@mg@@QAEIXZ", code_of(&OrbitClient::GetInstallationErrorNum)},
      {"?GetInstallationErrorString@OrbitClient@orbitclient@mg@@QAEPAGPBD@Z", code_of(&OrbitClient::GetInstallationErrorString)},
      {"?StartLauncher@OrbitClient@orbitclient@mg@@QAE_NIIPBD0@Z", code_of(&OrbitClient::StartLauncher)},
      {"?StartProcess@OrbitClient@orbitclient@mg@@QAEXPAG00@Z", code_of(&OrbitClient::StartProcess)},
      {"?GetLocText@OrbitClient@orbitclient@mg@@QAEPBGPBGPBD@Z", code_of(&OrbitClient::GetLocText)},
      {"?GetLoginDetails@OrbitClient@orbitclient@mg@@QAEXIPAVIGetLoginDetailsListener@23@@Z", code_of(&OrbitClient::GetLoginDetails)},
      {"?GetSavegameList@OrbitClient@orbitclient@mg@@QAEXIPAVIGetSavegameListListener@23@I@Z", code_of(&OrbitClient::GetSavegameList)},
      {"?GetSavegameReader@OrbitClient@orbitclient@mg@@QAEXIPAVIGetSavegameReaderListener@23@II@Z", code_of(&OrbitClient::GetSavegameReader)},
      {"?GetSavegameWriter@OrbitClient@orbitclient@mg@@QAEXIPAVIGetSavegameWriterListener@23@II_N@Z", code_of(&OrbitClient::GetSavegameWriter)},
      {"?RemoveSavegame@OrbitClient@orbitclient@mg@@QAEXIPAVIRemoveSavegameListener@23@II@Z", code_of(&OrbitClient::RemoveSavegame)},
      {"?GetName@SavegameInfo@orbitclient@mg@@QAEPBGXZ", code_of(&SavegameInfo::GetName)},
      {"?GetSize@SavegameInfo@orbitclient@mg@@QAEIXZ", code_of(&SavegameInfo::GetSize)},
      {"?GetSavegameId@SavegameInfo@orbitclient@mg@@QAEIXZ", code_of(&SavegameInfo::GetSavegameId)},
      {"?Read@SavegameReader@orbitclient@mg@@QAEXIPAVISavegameReadListener@23@IPAXI@Z", code_of(&SavegameReader::Read)},
      {"?Close@SavegameReader@orbitclient@mg@@QAEXXZ", code_of(&SavegameReader::Close)},
      {"?SetName@SavegameWriter@orbitclient@mg@@QAE_NPAG@Z", code_of(&SavegameWriter::SetName)},
      {"?Write@SavegameWriter@orbitclient@mg@@QAEXIPAVISavegameWriteListener@23@PAXI@Z", code_of(&SavegameWriter::Write)},
      {"?Close@SavegameWriter@orbitclient@mg@@QAEX_N@Z", code_of(&SavegameWriter::Close)},
  };
  int n = 0;
  for (const auto& e : table) {
    if (patch_import(game, "ubiorbitapi_r2_loader.dll", e.name, e.fn)) n++;
    else CLOG_W("orbit import not found: %s", e.name);
  }
  CLOG_I("orbit: %d of %u imports redirected", n, (unsigned)(sizeof table / sizeof table[0]));
  return n;
}

}  // namespace acrc::orbit
