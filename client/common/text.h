#pragma once
// UTF-8 <-> UTF-16 helpers and INI access shared by the injector and the launcher.
#include <windows.h>
#include <string>

namespace acrc {
inline std::string narrow(const std::wstring& w) {
  if (w.empty()) return {};
  int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
  std::string s((size_t)n, '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &s[0], n, nullptr, nullptr);
  return s;
}
inline std::wstring widen(const std::string& s) {
  if (s.empty()) return {};
  int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
  std::wstring w((size_t)n, L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
  return w;
}
inline std::wstring ini_get(const std::wstring& file, const wchar_t* sec, const wchar_t* key, const wchar_t* def = L"") {
  wchar_t buf[1024];
  GetPrivateProfileStringW(sec, key, def, buf, 1024, file.c_str());
  return buf;
}
inline bool ini_get_bool(const std::wstring& file, const wchar_t* sec, const wchar_t* key, bool def) {
  std::wstring v = ini_get(file, sec, key, def ? L"true" : L"false");
  return v == L"1" || _wcsicmp(v.c_str(), L"true") == 0 || _wcsicmp(v.c_str(), L"yes") == 0;
}
// Directory of the given module (or of the exe when mod is null), with a trailing backslash.
inline std::wstring module_dir(HMODULE mod) {
  wchar_t buf[MAX_PATH];
  DWORD n = GetModuleFileNameW(mod, buf, MAX_PATH);
  std::wstring p(buf, n);
  size_t s = p.find_last_of(L"\\/");
  return s == std::wstring::npos ? L".\\" : p.substr(0, s + 1);
}
inline std::wstring file_name(const std::wstring& path) {
  size_t s = path.find_last_of(L"\\/");
  return s == std::wstring::npos ? path : path.substr(s + 1);
}
}  // namespace acrc
