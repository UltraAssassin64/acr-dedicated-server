#pragma once
#include <string>

namespace acrc {
// Offline mode: when [Server] Host does not answer (or [Offline] Mode=always), the injector runs
// the community server (acr_core) inside the game process on 127.0.0.1 and sends the game there.
// Nothing runs when Mode=off or when the configured server answers.
void offline_begin();                    // called once from init; decides in the background
const std::string& redirect_target();    // waits for the decision, then returns where to send the game
bool offline_active();
void offline_stop();                     // ask the built-in server to stop (process exit)
}  // namespace acrc
