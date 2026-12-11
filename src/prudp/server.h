#pragma once
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>
#include "prudp/connection.h"

namespace acr::prudp {

class Handler {
 public:
  virtual ~Handler() = default;
  // CONNECT payload (already decrypted). Return the plain response payload, or nullopt to refuse.
  virtual std::optional<std::vector<uint8_t>> on_connect(Connection& c, const std::vector<uint8_t>& payload) = 0;
  // One complete, reassembled RMC message.
  virtual void on_message(const ConnectionPtr& c, const std::vector<uint8_t>& msg) = 0;
  virtual void on_disconnect(const ConnectionPtr& c) = 0;
};

class Server {
 public:
  static constexpr uint8_t kServerVport = 0x31;
  static constexpr uint32_t kServerSignature = 0x00bc614e;  // value observed on the wire

  Server(std::string name, std::string access_key, bool secure_mode, Handler* h)
      : name_(std::move(name)), key_(std::move(access_key)), secure_(secure_mode), handler_(h) {}
  bool start(const std::string& ip, uint16_t port);
  void poll();  // non-blocking: receive, process, retransmit, expire
  void send_message(const ConnectionPtr& c, const std::vector<uint8_t>& plain);
  intptr_t fd() const { return sock_.fd(); }
  const std::string& name() const { return name_; }
  std::vector<ConnectionPtr> connections() const;
  void set_packet_logging(bool on) { log_packets_ = on; }

 private:
  void handle(const net::Endpoint& from, const uint8_t* data, size_t len);
  void send_raw(const Connection& c, const Packet& p);
  void send_ack(const Connection& c, const Packet& in);
  void deliver(const ConnectionPtr& c, const Packet& p);
  void pump(Connection& c);  // send queued packets while the window allows
  void drop(const std::pair<net::Endpoint, uint8_t>& key);

  std::string name_, key_;
  bool secure_;
  Handler* handler_;
  net::UdpSocket sock_;
  std::map<std::pair<net::Endpoint, uint8_t>, ConnectionPtr> conns_;
  bool log_packets_ = false;
};

}  // namespace acr::prudp
