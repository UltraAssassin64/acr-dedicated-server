#pragma once
namespace acrc {
// Tells the server where this match's chase breakers are, so its bots can close them behind them. The
// messages between games name a breaker but not its place, and the names change with every match.
void breakers_install();
}  // namespace acrc
