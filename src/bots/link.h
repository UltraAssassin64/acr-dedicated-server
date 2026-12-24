#pragma once
// A bot's connection to another player's game. In a match every game talks to every other one directly;
// the bot's own link to the host lives in Peer, which also has the join sequence. Other games start with
// a NAT probe, then both sides open their direction (SYN, CONNECT), exactly like host and joiner do.
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>
#include "net/socket.h"
#include "prudp/packet.h"

namespace acr::bots {

constexpr uint8_t kGameVport = 0x11;   // the match, port 1
constexpr uint8_t kProbeVport = 0x51;  // NAT probes

// PRUDP payload = compression byte (0 raw, else zlib) + data; no encryption between games.
bool inflate_payload(const std::vector<uint8_t>& p, std::vector<uint8_t>& out);
std::vector<uint8_t> raw_payload(const std::vector<uint8_t>& data);
// The messages as bundles that each fit one packet: the game ignores packets over about 1000 bytes.
std::vector<std::vector<uint8_t>> pack_messages(const std::vector<std::vector<uint8_t>>& msgs);
constexpr size_t kMaxChunk = 960;

class PlayerLink {
 public:
  struct Self {
    uint32_t pid = 0, station = 0, signature = 0;
    uint8_t session = 0;
  };
  using Send = std::function<void(const std::vector<uint8_t>& wire)>;
  using Data = std::function<void(const std::vector<uint8_t>& data)>;
  PlayerLink(Self self, Send send, Data data) : self_(self), send_(std::move(send)), data_(std::move(data)) {}

  void on_data(Data data) { data_ = std::move(data); }
  void receive(const std::vector<prudp::Packet>& packets, uint64_t now);
  void tick(uint64_t now);  // resends, pings, timeouts
  void send(const std::vector<std::vector<uint8_t>>& msgs, bool reliable = true);
  void close();             // says goodbye; the link is gone at once
  bool up() const { return state_ == State::Up; }
  bool gone() const { return state_ == State::Gone; }
  uint32_t pid() const { return pid_; }          // the other player's, from its probe
  uint32_t station() const { return station_; }  // from its CONNECT, 0 = unknown
  bool introduced = false;  // Peer: the bot's objects were announced here

 private:
  enum class State { Wait, Syn, Connect, Up, Gone };
  struct Pending {
    std::vector<uint8_t> wire;
    uint64_t last = 0;
    int tries = 0;
  };
  void on_packet(const prudp::Packet& p);
  void send_packet(prudp::Packet& p);
  void send_data(const std::vector<uint8_t>& data, bool reliable);
  void ack(const prudp::Packet& p, const std::vector<uint8_t>& payload = {});
  void open();
  Self self_;
  Send send_;
  Data data_;
  State state_ = State::Wait;
  uint32_t signature_ = 0, pid_ = 0, station_ = 0;
  uint16_t out_ = 1, loose_out_ = 0, ping_out_ = 1, in_ = 1;
  std::map<uint16_t, prudp::Packet> early_;
  std::map<uint16_t, Pending> pending_;
  std::vector<uint8_t> partial_;
  uint64_t now_ = 0, heard_ = 0, asked_ = 0, pinged_ = 0;
};

}  // namespace acr::bots
