// A stand-in for ACRMP.exe: imports the same Orbit/Uplay/WinSock/DirectInput functions and calls
// them the way the game does (thiscall, listeners with one virtual function), then checks results.
// Run under Wine or Windows in a folder holding our dinput8.dll and acr-client.ini.
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <unknwn.h>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <string>

#define IMP(var, sym) extern "C" void* var __asm__("\"__imp_" sym "\"")
IMP(i_ctor, "??0OrbitClient@orbitclient@mg@@QAE@XZ");
IMP(i_update, "?Update@OrbitClient@orbitclient@mg@@QAEXXZ");
IMP(i_reqid, "?GetRequestUniqueId@OrbitClient@orbitclient@mg@@QAEIXZ");
IMP(i_errnum, "?GetInstallationErrorNum@OrbitClient@orbitclient@mg@@QAEIXZ");
IMP(i_launcher, "?StartLauncher@OrbitClient@orbitclient@mg@@QAE_NIIPBD0@Z");
IMP(i_loctext, "?GetLocText@OrbitClient@orbitclient@mg@@QAEPBGPBGPBD@Z");
IMP(i_login, "?GetLoginDetails@OrbitClient@orbitclient@mg@@QAEXIPAVIGetLoginDetailsListener@23@@Z");
IMP(i_list, "?GetSavegameList@OrbitClient@orbitclient@mg@@QAEXIPAVIGetSavegameListListener@23@I@Z");
IMP(i_reader, "?GetSavegameReader@OrbitClient@orbitclient@mg@@QAEXIPAVIGetSavegameReaderListener@23@II@Z");
IMP(i_writer, "?GetSavegameWriter@OrbitClient@orbitclient@mg@@QAEXIPAVIGetSavegameWriterListener@23@II_N@Z");
IMP(i_remove, "?RemoveSavegame@OrbitClient@orbitclient@mg@@QAEXIPAVIRemoveSavegameListener@23@II@Z");
IMP(i_name, "?GetName@SavegameInfo@orbitclient@mg@@QAEPBGXZ");
IMP(i_size, "?GetSize@SavegameInfo@orbitclient@mg@@QAEIXZ");
IMP(i_id, "?GetSavegameId@SavegameInfo@orbitclient@mg@@QAEIXZ");
IMP(i_read, "?Read@SavegameReader@orbitclient@mg@@QAEXIPAVISavegameReadListener@23@IPAXI@Z");
IMP(i_rclose, "?Close@SavegameReader@orbitclient@mg@@QAEXXZ");
IMP(i_setname, "?SetName@SavegameWriter@orbitclient@mg@@QAE_NPAG@Z");
IMP(i_write, "?Write@SavegameWriter@orbitclient@mg@@QAEXIPAVISavegameWriteListener@23@PAXI@Z");
IMP(i_wclose, "?Close@SavegameWriter@orbitclient@mg@@QAEX_N@Z");
IMP(i_dtor, "??1OrbitClient@orbitclient@mg@@QAE@XZ");
extern "C" int __cdecl UPLAY_Init();
extern "C" int __cdecl UPLAY_ACH_Write(unsigned);
extern "C" int __cdecl UPLAY_Quit();
extern "C" HRESULT WINAPI DirectInput8Create(HINSTANCE, DWORD, REFIID, LPVOID*, IUnknown*);

#define TC __attribute__((thiscall))
template <typename R, typename... A>
R call(void* imp, void* self, A... a) {
  return reinterpret_cast<R(TC*)(void*, A...)>(imp)(self, a...);
}

static int g_fail = 0;
#define CHECK(x) do { if (!(x)) { std::printf("FAIL line %d: %s\n", __LINE__, #x); g_fail++; } } while (0)

struct Pending { bool busy = true; };
struct LoginL : Pending { virtual void TC Done(unsigned, const char* a, const wchar_t* p, const char* k) { acct = a; pw = p; key = k; busy = false; } std::string acct, key; std::wstring pw; };
struct ListL : Pending { virtual void TC Done(unsigned, void* l, unsigned n) { list = (char*)l; count = n; busy = false; } char* list = nullptr; unsigned count = 0; };
// Like ACRMP.exe: the reader/writer listener gets a status (0 = success) and the object.
struct ObjL : Pending { virtual void TC Done(unsigned, unsigned st, void* o) { status = st; obj = o; busy = false; } unsigned status = 99; void* obj = nullptr; };
struct NL : Pending { virtual void TC Done(unsigned, unsigned n) { bytes = n; busy = false; } unsigned bytes = 0; };
struct BL : Pending { virtual void TC Done(unsigned, bool ok) { result = ok; busy = false; } bool result = false; };

int main() {
  // Orbit, as ACRMP.exe uses it: the game owns a 4-byte OrbitClient.
  alignas(8) char client[16] = {};
  void* self = call<void*>(i_ctor, client);
  CHECK(self == client);
  CHECK(call<unsigned>(i_errnum, client) == 0);
  CHECK(call<bool>(i_launcher, client, 40u, 0u, "en-US", "") == false);
  unsigned r1 = call<unsigned>(i_reqid, client), r2 = call<unsigned>(i_reqid, client);
  CHECK(r2 == r1 + 1);
  CHECK(std::wcscmp(call<const wchar_t*>(i_loctext, client, L"some_id", "en-US"), L"some_id") == 0);

  LoginL login;
  call<void>(i_login, client, 7u, (void*)&login);
  CHECK(!login.busy && login.acct == "TestUser" && login.pw == L"TestPass" && login.key == "AAAA-AAAA-AAAA-AAAA");

  // Saves: the Animus save gets imported, then write / list / read / remove.
  ListL list;
  call<void>(i_list, client, 1u, (void*)&list, 40u);
  CHECK(!list.busy && list.count == 1);
  if (list.count == 1) {
    CHECK(call<unsigned>(i_id, list.list) == 1);
    CHECK(call<unsigned>(i_size, list.list) == 5);
    CHECK(std::wcscmp(call<const wchar_t*>(i_name, list.list), L"AC2[-1]-tm_old") == 0);
  }
  ObjL w;
  call<void>(i_writer, client, 2u, (void*)&w, 40u, 2u, true);
  CHECK(!w.busy && w.status == 0 && w.obj);
  wchar_t nm[] = L"AC2[-1]-tm_new";
  CHECK(call<bool>(i_setname, w.obj, nm));
  NL wr;
  char data[] = "hello save";
  call<void>(i_write, w.obj, 3u, (void*)&wr, (void*)data, 10u);
  CHECK(wr.bytes == 10);
  call<void>(i_wclose, w.obj, true);
  ListL list2;
  call<void>(i_list, client, 4u, (void*)&list2, 40u);
  CHECK(list2.count == 2);
  ObjL rd;
  call<void>(i_reader, client, 5u, (void*)&rd, 40u, 2u);
  CHECK(!rd.busy && rd.status == 0 && rd.obj);
  char buf[32] = {};
  NL rn;
  call<void>(i_read, rd.obj, 6u, (void*)&rn, 6u, (void*)buf, 32u);
  CHECK(rn.bytes == 4 && std::memcmp(buf, "save", 4) == 0);
  call<void>(i_rclose, rd.obj);
  BL rm;
  call<void>(i_remove, client, 8u, (void*)&rm, 40u, 2u);
  CHECK(!rm.busy && rm.result);
  call<void>(i_update, client);
  call<void>(i_dtor, client);

  CHECK(UPLAY_Init() != 0);
  CHECK(UPLAY_ACH_Write(3) != 0);
  CHECK(UPLAY_Quit() != 0);

  // Hostname redirect through the game's own WinSock imports. ACR_MOCK_EXPECT names the address the
  // injector should hand out (127.0.0.1 when its offline mode started the built-in server).
  char expect[64] = "127.0.0.5";
  GetEnvironmentVariableA("ACR_MOCK_EXPECT", expect, sizeof expect);
  WSADATA wd;
  WSAStartup(MAKEWORD(2, 2), &wd);
  addrinfo hints = {};
  hints.ai_family = AF_INET;
  addrinfo* res = nullptr;
  int rc = getaddrinfo("onlineconfigservice.ubi.com", "80", &hints, &res);
  CHECK(rc == 0 && res);
  if (rc == 0 && res) {
    auto* sin = reinterpret_cast<sockaddr_in*>(res->ai_addr);
    CHECK(sin->sin_addr.s_addr == inet_addr(expect));
    freeaddrinfo(res);
  }
  hostent* he = gethostbyname("ONLINECONFIGSERVICE.ubi.com");
  CHECK(he && *reinterpret_cast<unsigned long*>(he->h_addr_list[0]) == inet_addr(expect));
  auto dyn = reinterpret_cast<int(WSAAPI*)(PCSTR, PCSTR, const ADDRINFOA*, PADDRINFOA*)>(
      reinterpret_cast<void*>(GetProcAddress(GetModuleHandleA("ws2_32.dll"), "getaddrinfo")));
  res = nullptr;
  CHECK(dyn && dyn("onlineconfigservice.ubi.com", "80", &hints, &res) == 0 && res &&
        reinterpret_cast<sockaddr_in*>(res->ai_addr)->sin_addr.s_addr == inet_addr(expect));
  if (res) freeaddrinfo(res);

  // Offline mode: the built-in server must answer the online config request like a real server.
  char http[8] = "";
  GetEnvironmentVariableA("ACR_MOCK_HTTP", http, sizeof http);
  if (http[0] == '1') {
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in a = {};
    a.sin_family = AF_INET;
    a.sin_port = htons(80);
    a.sin_addr.s_addr = inet_addr(expect);
    bool connected = connect(s, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0;
    CHECK(connected);
    std::string reply;
    if (connected) {
      const char req[] = "GET /OnlineConfigService.svc/GetOnlineConfig?onlineConfigID=31ba374e5cb44188b8372a39ebd93c4b&target=client HTTP/1.1\r\n"
                         "Host: onlineconfigservice.ubi.com\r\nConnection: close\r\n\r\n";
      send(s, req, (int)sizeof req - 1, 0);
      char buf[4096];
      int n;
      while ((n = recv(s, buf, sizeof buf, 0)) > 0) reply.append(buf, (size_t)n);
    }
    closesocket(s);
    CHECK(reply.find("SandboxUrl") != std::string::npos);
    std::printf("online config reply: %zu bytes\n", reply.size());
  }

  // Research console ([Debug] Console=1): basic commands answer and bad addresses don't crash.
  char con[8] = "";
  GetEnvironmentVariableA("ACR_MOCK_CONSOLE", con, sizeof con);
  if (con[0] == '1') {
    std::string reply;
    for (int attempt = 0; attempt < 50 && reply.empty(); ++attempt) {
      SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
      sockaddr_in a = {};
      a.sin_family = AF_INET;
      a.sin_port = htons(27999);
      a.sin_addr.s_addr = inet_addr("127.0.0.1");
      if (connect(s, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0) {
        const char cmds[] = "base\nd 0 1\nalloc 10\nwd $ 1234abcd\nd $ 1\nd [[$]] 1\nscan 1234abcd 4\nquit\n";
        send(s, cmds, (int)sizeof cmds - 1, 0);
        char buf[4096];
        int n;
        while ((n = recv(s, buf, sizeof buf, 0)) > 0) reply.append(buf, (size_t)n);
      } else {
        Sleep(100);
      }
      closesocket(s);
    }
    std::printf("console reply:\n%s\n", reply.c_str());
    CHECK(reply.find("base=") != std::string::npos);
    CHECK(reply.find("not readable") != std::string::npos);
    CHECK(reply.find("+000 1234abcd") != std::string::npos);
    CHECK(reply.find("error: bad address") != std::string::npos || reply.find("fault") != std::string::npos);
    CHECK(reply.find(" found") != std::string::npos && reply.find("\n0 found") == std::string::npos);
  }

  // DirectInput still reaches the system dinput8.dll.
  void* di = nullptr;
  static const GUID IID_IDirectInput8W = {0xbf798031, 0x483a, 0x4da2, {0xaa, 0x99, 0x5d, 0x64, 0xed, 0x36, 0x97, 0x00}};
  HRESULT hr = DirectInput8Create(GetModuleHandleW(nullptr), 0x0800, IID_IDirectInput8W, &di, nullptr);
  CHECK(SUCCEEDED(hr) && di);

  if (g_fail) { std::printf("%d check(s) failed\n", g_fail); return 1; }
  std::printf("mock game: all checks passed\n");
  return 0;
}
