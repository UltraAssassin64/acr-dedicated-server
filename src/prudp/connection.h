#pragma once
#include <array>
#include <deque>
#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>
#include "net/socket.h"
#include "prudp/packet.h"

namespace acr::prudp {

using Clock = std::chrono::steady_clock;

struct Outgoing {
  uint16_t seq;
  bool reliable_stream;
  uint8_t fragment;  // the client echoes this byte in its ACK, which tells the two streams apart
  std::vector<uint8_t> bytes;
  Clock::time_point last_sent;
  int tries = 0;
};

// One PRUDP virtual connection. The client may open several from the same UDP port
// (e.g. the "Tracking" login uses a different vport), so connections are keyed by
// endpoint + client vport.
struct Connection {
  net::Endpoint endpoint;
  uint8_t client_vport = 0;
  uint8_t session = 0;
  uint32_t client_sig = 0;
  bool connected = false;

  uint16_t expected_seq = 2;
  std::map<uint16_t, Packet> pending_in;   // out-of-order reliable packets
  std::vector<uint8_t> frag_buf;

  uint16_t out_seq_single = 1;  // server messages that fit one packet (flags NEED_ACK|HAS_SIZE)
  uint16_t out_seq_frag = 1;    // fragmented messages (flags RELIABLE|NEED_ACK|HAS_SIZE)
  std::vector<Outgoing> unacked;  // sent, waiting for an ACK
  std::deque<Outgoing> queued;    // encoded but held back by the send window
  Clock::time_point last_recv = Clock::now();

  // Filled in by services after authentication.
  uint32_t pid = 0;
  std::string username;
  std::array<uint8_t, 16> session_key{};
  std::vector<std::string> station_urls;
  uint32_t call_id_out = 1;  // for server -> client RMC requests (notifications)

  std::string id() const;
};

using ConnectionPtr = std::shared_ptr<Connection>;

}  // namespace acr::prudp
