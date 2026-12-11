#pragma once
#include <string>

namespace acrc {
// Offline mode: when [Server] Host does not answer (or [Offline] Mode=always), the injector runs
// the community server (acr_core) inside the game process on 127.0.0.1 and sends the game there.
// Nothing runs when Mode=off or when the configured server answers.
void offline_begin();                    // called once from init; decides in the background
const std::string& redirect_target();    // waits for the decision, then returns where to send the game
bool offline_active();
// Port the built-in server serves the online config on. Port 80 is often taken on Windows (IIS,
// http.sys), so it uses this one and the connect hook moves the game's 127.0.0.1:80 there.
constexpr unsigned short kOfflineHttpPort = 21080;
void offline_stop();                     // ask the built-in server to stop (process exit)
}  // namespace acrc
