#pragma once
#include <windows.h>

namespace acrc {
// Sends the configured host names (onlineconfigservice.ubi.com by default) to [Server] Host by
// hooking the game's getaddrinfo / gethostbyname imports and runtime GetProcAddress lookups.
bool install_hostname_redirect(HMODULE game);
}  // namespace acrc
