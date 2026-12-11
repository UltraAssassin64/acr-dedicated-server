#pragma once
// Research probe: logs calls to a few ACRMP.exe v1.03 functions so we can see how players,
// characters and NPCs are created in a real match. Off by default ([Debug] Probe=1 turns it on).
// Each hook checks the original bytes first and is skipped if they differ.
namespace acrc {
void probe_install();
}
