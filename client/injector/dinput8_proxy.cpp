// Forwards the real dinput8.dll exports to the copy in the system folder.
#include <windows.h>
#include <unknwn.h>
#include <string>

namespace {
HMODULE real() {
  static HMODULE mod = [] {
    wchar_t dir[MAX_PATH];
    UINT n = GetSystemDirectoryW(dir, MAX_PATH);  // SysWOW64 for a 32-bit process on 64-bit Windows
    std::wstring p(dir, n);
    p += L"\\dinput8.dll";
    return LoadLibraryW(p.c_str());
  }();
  return mod;
}
template <typename T>
T fn(const char* name) {
  HMODULE m = real();
  return m ? reinterpret_cast<T>(reinterpret_cast<void*>(GetProcAddress(m, name))) : nullptr;
}
}  // namespace

extern "C" {
HRESULT WINAPI Proxy_DirectInput8Create(HINSTANCE inst, DWORD ver, REFIID riid, LPVOID* out, IUnknown* outer) {
  using F = HRESULT(WINAPI*)(HINSTANCE, DWORD, REFIID, LPVOID*, IUnknown*);
  static F f = fn<F>("DirectInput8Create");
  return f ? f(inst, ver, riid, out, outer) : E_FAIL;
}
HRESULT WINAPI Proxy_DllCanUnloadNow() {
  using F = HRESULT(WINAPI*)();
  static F f = fn<F>("DllCanUnloadNow");
  return f ? f() : S_FALSE;
}
HRESULT WINAPI Proxy_DllGetClassObject(REFCLSID clsid, REFIID riid, LPVOID* out) {
  using F = HRESULT(WINAPI*)(REFCLSID, REFIID, LPVOID*);
  static F f = fn<F>("DllGetClassObject");
  return f ? f(clsid, riid, out) : CLASS_E_CLASSNOTAVAILABLE;
}
HRESULT WINAPI Proxy_DllRegisterServer() {
  using F = HRESULT(WINAPI*)();
  static F f = fn<F>("DllRegisterServer");
  return f ? f() : E_FAIL;
}
HRESULT WINAPI Proxy_DllUnregisterServer() {
  using F = HRESULT(WINAPI*)();
  static F f = fn<F>("DllUnregisterServer");
  return f ? f() : E_FAIL;
}
}
