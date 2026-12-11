#include "http.h"
#include <windows.h>
#include <winhttp.h>
#include <cstdio>
#include "../common/text.h"
#include "../common/version.h"

namespace acrc {
namespace {
struct Handle {
  HINTERNET h = nullptr;
  ~Handle() { if (h) WinHttpCloseHandle(h); }
};
std::string last_error(const char* what) {
  return std::string(what) + " failed (error " + std::to_string(GetLastError()) + ")";
}
}  // namespace

bool http_get(const std::string& url, std::string& body, std::string& err, uint64_t max_bytes) {
  body.clear();
  std::wstring wurl = widen(url);
  URL_COMPONENTS uc{};
  uc.dwStructSize = sizeof uc;
  wchar_t host[256], path[2048];
  uc.lpszHostName = host;
  uc.dwHostNameLength = 256;
  uc.lpszUrlPath = path;
  uc.dwUrlPathLength = 2048;
  wchar_t extra[2048];
  uc.lpszExtraInfo = extra;
  uc.dwExtraInfoLength = 2048;
  if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &uc)) { err = "bad URL: " + url; return false; }
  if (uc.nScheme != INTERNET_SCHEME_HTTP && uc.nScheme != INTERNET_SCHEME_HTTPS) { err = "only http and https URLs are supported"; return false; }
  Handle session, conn, req;
  session.h = WinHttpOpen(L"acr-launcher/" ACR_CLIENT_VERSION_W, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
                          WINHTTP_NO_PROXY_BYPASS, 0);
  if (!session.h) { err = last_error("WinHttpOpen"); return false; }
  WinHttpSetTimeouts(session.h, 10000, 10000, 15000, 30000);
  conn.h = WinHttpConnect(session.h, host, uc.nPort, 0);
  if (!conn.h) { err = last_error("connect"); return false; }
  std::wstring object = std::wstring(path) + extra;
  req.h = WinHttpOpenRequest(conn.h, L"GET", object.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                             uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0);
  if (!req.h) { err = last_error("WinHttpOpenRequest"); return false; }
  if (!WinHttpSendRequest(req.h, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
      !WinHttpReceiveResponse(req.h, nullptr)) {
    err = "could not reach " + narrow(host) + " (error " + std::to_string(GetLastError()) + ")";
    return false;
  }
  DWORD status = 0, len = sizeof status;
  WinHttpQueryHeaders(req.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &len,
                      WINHTTP_NO_HEADER_INDEX);
  if (status != 200) { err = "HTTP " + std::to_string(status) + " for " + url; return false; }
  DWORD total = 0;
  len = sizeof total;
  WinHttpQueryHeaders(req.h, WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &total, &len,
                      WINHTTP_NO_HEADER_INDEX);
  bool progress = total > (2u << 20);
  for (;;) {
    DWORD avail = 0;
    if (!WinHttpQueryDataAvailable(req.h, &avail)) { err = last_error("download"); return false; }
    if (avail == 0) break;
    size_t off = body.size();
    if (off + avail > max_bytes) { err = "download too large: " + url; return false; }
    body.resize(off + avail);
    DWORD got = 0;
    if (!WinHttpReadData(req.h, &body[off], avail, &got)) { err = last_error("download"); return false; }
    body.resize(off + got);
    if (progress) std::printf("\r    %u / %u KB", (unsigned)(body.size() >> 10), (unsigned)(total >> 10));
  }
  if (progress) std::printf("\n");
  return true;
}

}  // namespace acrc
