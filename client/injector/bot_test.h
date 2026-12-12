#pragma once
// First bot experiment ([Bots] Test=1, off by default): when this machine hosts a match, it adds
// one extra character owned by the host, puts it on the other team and gives it a character.
// The bot does not move yet. Everything is logged to acr-client.log.
namespace acrc {
void bot_test_install();
}
