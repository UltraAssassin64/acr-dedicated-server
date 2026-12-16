#pragma once
// Our implementation of the Ubisoft Orbit client API (namespace mg::orbitclient) that ACRMP.exe
// imports from ubiorbitapi_r2_loader.dll. Written from the game's own import table and call
// sites (see docs/CLIENT.md, "How the injector works"):
//
//  * Every OrbitClient / SavegameInfo / SavegameReader / SavegameWriter function is a __thiscall
//    member function. The game owns the OrbitClient object (4 bytes, a pointer to an
//    implementation) and the SavegameInfo array elements (4 bytes each); readers and writers are
//    objects we hand out.
//  * Requests take a request id (from GetRequestUniqueId) and a listener: an interface with a
//    single virtual function, slot 0. The game sets a "pending" flag, makes the request, then calls
//    Update() + Sleep(1) until the listener clears it. Answering inside the request is fine.
#include <windows.h>

#if defined(_MSC_VER)
#define ACR_THISCALL __thiscall
#else
#define ACR_THISCALL __attribute__((thiscall))
#endif

namespace acrc::orbit {

class SavegameInfo;
class SavegameReader;
class SavegameWriter;

// Listener interfaces: one virtual function each, called with the request id first.
struct IGetLoginDetailsListener {
  virtual void ACR_THISCALL Done(unsigned requestId, const char* accountId, const wchar_t* password, const char* cdKey) = 0;
};
struct IGetSavegameListListener {
  // list points to `count` consecutive 4-byte SavegameInfo objects.
  virtual void ACR_THISCALL Done(unsigned requestId, SavegameInfo* list, unsigned count) = 0;
};
// Reader and writer listeners take a status, 0 = success (ACRMP.exe @13e6b70 / @13e6bb0 store it and the
// save code @13a115a / @1387940 only reads or writes when it is 0; any other value = "no save").
struct IGetSavegameReaderListener {
  virtual void ACR_THISCALL Done(unsigned requestId, unsigned status, SavegameReader* reader) = 0;
};
struct ISavegameReadListener {
  virtual void ACR_THISCALL Done(unsigned requestId, unsigned bytesRead) = 0;
};
struct IGetSavegameWriterListener {
  virtual void ACR_THISCALL Done(unsigned requestId, unsigned status, SavegameWriter* writer) = 0;
};
struct ISavegameWriteListener {
  virtual void ACR_THISCALL Done(unsigned requestId, unsigned bytesWritten) = 0;
};
struct IRemoveSavegameListener {
  virtual void ACR_THISCALL Done(unsigned requestId, bool removed) = 0;
};

// Redirects ACRMP's 22 ubiorbitapi_r2_loader.dll imports to this implementation.
// Returns the number of imports redirected.
int install(HMODULE game);

}  // namespace acrc::orbit
