#pragma once
#include <string>

namespace acrc {
// Peer packet log (console `peerlog`): every UDP datagram the game sends or receives (sendto / recvfrom, with the
// peer address and the calling site), plus the plaintext of every PRUDP payload at the game's RC4 encrypt (before)
// and decrypt (after), and each RC4 key when an encryption object first uses it. For mapping the in-match
// peer-to-peer protocol (station join, objects, data sets). Only for offline play or our own server.
// peerlog_start: path to append to. Returns a one-line status.
std::string peerlog_start(const char* path);
std::string peerlog_stop();
std::string peerlog_status();
}  // namespace acrc
