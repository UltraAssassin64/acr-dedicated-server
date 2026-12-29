#pragma once

namespace acrc {
// Host side: PunkBuster never kicks a bot (a server-run network player, which cannot answer PunkBuster's
// checks). Real players are still checked. [Bots] PbSkipBots=1 (default). Our server / offline only.
bool pb_bots_install();
}  // namespace acrc
