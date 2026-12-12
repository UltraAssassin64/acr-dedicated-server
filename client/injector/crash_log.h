#pragma once
// Logs access violations and similar faults inside the game (address, registers, likely callers)
// to acr-client.log. Used while testing bots; on with [Bots] Test=1 or [Debug] Probe=1.
namespace acrc {
void crash_log_install();
}
