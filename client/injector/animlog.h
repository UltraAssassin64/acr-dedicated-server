#pragma once
#include <string>

namespace acrc {
// Animation log (console `animlog`, ini [Debug] AnimLog): what every player's body in the match is playing, how
// far into it, and where the body is, many times a second. The game moves a body by its animation, so this shows
// how fast a player really moves (or doesn't) during a stun, a knife hit, a climb, a kill and so on; the server's
// bots use that to move the same way. Only for offline play or our own server.
//
// Lines (times are GetTickCount, as in netlog and peerlog):
//   A <action> f<flags> g<group>:<animation>=<seconds>,...   once per action: the animations it can use
//   P <time> <player> <action> f<flags> n<node>              an action starts
//   S <time> <player>[*] <x y z> <right x y> <forward x y> | <layer>.<part>.<n> <action> k<kind> t<time in>/<loop>
//     T<total time>/<total> i<index> w<weights> ...          a sample; * = this PC's own player
//   H <time> <context>.<slot>=<bytes> ...                    high profile flag, when it changes (first byte)
std::string animlog_start(const char* path);
std::string animlog_stop();
std::string animlog_status();
}  // namespace acrc
