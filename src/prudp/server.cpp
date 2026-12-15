#include "prudp/server.h"
#include "core/log.h"
#include <algorithm>

namespace acr::prudp {

// The game drops any packet over about 1000 bytes without acknowledging it (real-game test 2:
// only the fragments that didn't compress, ~1010 bytes on the wire, were never acked). The
// original server's largest packet was 989 bytes, so cap the plain chunk at 960: even when
// it doesn't compress the packet is 1 + 960 payload + 14 header = 975 bytes.
static constexpr size_t kFragmentPlain = 960;
static constexpr size_t kMaxPacket = 989;
// The game only buffers a few packets ahead of the next one it expects; anything further
// ahead is dropped without an ACK. The original server kept about 8-14 fragments in flight
// (session2 capture, 24.4 transfer), so we send at most kWindow unacked packets per stream
// and release more as ACKs come in. Sending the 210 KB settings file in one burst made the
// client fall behind and our old 8-try limit dropped it (first real-game test, 2026-12-11).
static constexpr size_t kWindow = 8;
static constexpr int kResendMs = 500;
static constexpr int kMaxTries = 40;  // ~20 s without an ACK for one packet
static constexpr int kIdleTimeoutS = 60;

bool Server::start(const std::string& ip, uint16_t port) {
  if (!sock_.bind(ip, port)) {
    LOGE("[%s] cannot bind UDP %s:%u", name_.c_str(), ip.c_str(), port);
    return false;
  }
  LOGI("[%s] PRUDP listening on UDP %s:%u", name_.c_str(), ip.c_str(), port);
  return true;
}

std::vector<ConnectionPtr> Server::connections() const {
  std::vector<ConnectionPtr> v;
  for (auto& kv : conns_) v.push_back(kv.second);
  return v;
}

void Server::send_raw(const Connection& c, const Packet& p) {
  auto bytes = p.encode(key_);
  sock_.send(c.endpoint, bytes.data(), bytes.size());
  if (log_packets_) LOGD("[%s] -> %s %s fl=%u seq=%u len=%zu", name_.c_str(), c.id().c_str(), p.type_name(), p.flags, p.seq, bytes.size());
}

void Server::send_ack(const Connection& c, const Packet& in) {
  Packet a;
  a.src = kServerVport;
  a.dst = c.client_vport;
  a.type = in.type;
  a.flags = F_ACK;  // captures: acks never carry RELIABLE, even for reliable data
  a.session = c.session;
  a.signature = c.client_sig;
  a.seq = in.seq;
  if (in.type == DISCONNECT) a.flags |= F_HAS_SIZE;
  send_raw(c, a);
}

void Server::drop(const std::pair<net::Endpoint, uint8_t>& key) {
  auto it = conns_.find(key);
  if (it == conns_.end()) return;
  auto c = it->second;
  conns_.erase(it);
  if (c->connected) handler_->on_disconnect(c);
  LOGI("[%s] connection %s closed", name_.c_str(), c->id().c_str());
}

static size_t in_flight(const Connection& c, bool reliable_stream) {
  size_t n = 0;
  for (auto& o : c.unacked) n += (o.reliable_stream == reliable_stream);
  return n;
}

void Server::pump(Connection& c) {
  // Streams are independent; release from the queue in order, per stream.
  size_t flight[2] = {in_flight(c, false), in_flight(c, true)};
  for (auto it = c.queued.begin(); it != c.queued.end();) {
    size_t& f = flight[it->reliable_stream ? 1 : 0];
    if (f >= kWindow) { ++it; continue; }
    sock_.send(c.endpoint, it->bytes.data(), it->bytes.size());
    it->last_sent = Clock::now();
    c.unacked.push_back(std::move(*it));
    it = c.queued.erase(it);
    f++;
  }
}

void Server::poll() {
  uint8_t buf[2048];
  net::Endpoint from;
  for (int i = 0; i < 256; i++) {
    int n = sock_.recv(buf, sizeof buf, from);
    if (n <= 0) break;
    handle(from, buf, (size_t)n);
  }
  auto now = Clock::now();
  std::vector<std::pair<net::Endpoint, uint8_t>> dead;
  for (auto& kv : conns_) {
    auto& c = *kv.second;
    for (auto& o : c.unacked) {
      if (now - o.last_sent > std::chrono::milliseconds(kResendMs)) {
        if (++o.tries > kMaxTries) {
          LOGW("[%s] %s stopped acknowledging (seq %u); dropping", name_.c_str(), c.id().c_str(), o.seq);
          dead.push_back(kv.first);
          break;
        }
        sock_.send(c.endpoint, o.bytes.data(), o.bytes.size());
        o.last_sent = now;
      }
    }
    if (now - c.last_recv > std::chrono::seconds(kIdleTimeoutS)) dead.push_back(kv.first);
  }
  for (auto& k : dead) drop(k);
}

void Server::handle(const net::Endpoint& from, const uint8_t* data, size_t len) {
  bool ok = false;
  auto pk = Packet::decode(data, len, key_, &ok);
  if (!pk) { LOGD("[%s] malformed packet from %s", name_.c_str(), from.str().c_str()); return; }
  if (!ok) { LOGW("[%s] bad checksum from %s (wrong access key?)", name_.c_str(), from.str().c_str()); return; }
  Packet& p = *pk;
  auto key = std::make_pair(from, p.src);
  if (log_packets_) LOGD("[%s] <- %s/v%02x %s fl=%u seq=%u", name_.c_str(), from.str().c_str(), p.src, p.type_name(), p.flags, p.seq);

  if (p.type == SYN) {
    auto c = std::make_shared<Connection>();
    c->endpoint = from;
    c->client_vport = p.src;
    conns_[key] = c;
    Packet r;
    r.src = kServerVport;
    r.dst = p.src;
    r.type = SYN;
    r.flags = F_ACK;
    r.conn_signature = kServerSignature;
    send_raw(*c, r);
    return;
  }

  auto it = conns_.find(key);
  if (it == conns_.end()) return;
  auto c = it->second;
  c->last_recv = Clock::now();

  if (p.flags & F_ACK) {
    if (p.type != DATA) return;
    // The client acks both server streams with plain ACK packets (flags 1) and echoes the
    // fragment byte: non-zero means a fragment of the reliable stream. A zero byte is either a
    // single-packet message or the last fragment; prefer the single stream, then the oldest.
    auto& u = c->unacked;
    auto match = [&](bool want_rel) {
      return std::find_if(u.begin(), u.end(), [&](const Outgoing& o) {
        return o.seq == p.seq && o.fragment == p.fragment && o.reliable_stream == want_rel;
      });
    };
    auto m = p.fragment != 0 ? match(true) : match(false);
    if (m == u.end() && p.fragment == 0) m = match(true);
    if (m != u.end()) {
      u.erase(m);
      pump(*c);
    }
    return;
  }

  switch (p.type) {
    case CONNECT: {
      if (c->connected) { send_ack(*c, p); return; }  // duplicate; our ack was lost
      c->session = p.session;
      c->client_sig = p.conn_signature;
      auto plain = decode_payload(p.payload);
      std::optional<std::vector<uint8_t>> resp = std::vector<uint8_t>{};
      if (plain) resp = handler_->on_connect(*c, *plain);
      if (!resp) {
        LOGW("[%s] refused CONNECT from %s", name_.c_str(), c->id().c_str());
        conns_.erase(it);
        return;
      }
      c->connected = true;
      Packet r;
      r.src = kServerVport;
      r.dst = c->client_vport;
      r.type = CONNECT;
      r.flags = F_ACK;
      r.session = c->session;
      r.signature = c->client_sig;
      r.seq = p.seq;
      r.conn_signature = secure_ ? 0 : kServerSignature;
      r.payload = encode_payload(*resp);
      send_raw(*c, r);
      c->expected_seq = (uint16_t)(p.seq + 1);
      LOGI("[%s] connection %s established (session %02x)", name_.c_str(), c->id().c_str(), c->session);
      return;
    }
    case DATA: {
      if (p.flags & F_NEED_ACK) send_ack(*c, p);
      if (!c->connected) return;
      if (p.payload.empty()) return;
      if ((uint16_t)(p.seq - c->expected_seq) > 0x8000) return;  // duplicate of something processed
      c->pending_in[p.seq] = p;
      while (true) {
        auto f = c->pending_in.find(c->expected_seq);
        if (f == c->pending_in.end()) break;
        Packet q = std::move(f->second);
        c->pending_in.erase(f);
        c->expected_seq++;
        deliver(c, q);
      }
      return;
    }
    case PING:
      if (p.flags & F_NEED_ACK) send_ack(*c, p);
      return;
    case DISCONNECT:
      send_ack(*c, p);
      send_ack(*c, p);
      drop(key);
      return;
    default:
      return;
  }
}

void Server::deliver(const ConnectionPtr& c, const Packet& p) {
  auto plain = decode_payload(p.payload);
  if (!plain) { LOGW("[%s] undecodable payload from %s", name_.c_str(), c->id().c_str()); return; }
  c->frag_buf.insert(c->frag_buf.end(), plain->begin(), plain->end());
  if (p.fragment != 0) return;  // more fragments follow; 0 marks the last
  std::vector<uint8_t> msg;
  msg.swap(c->frag_buf);
  handler_->on_message(c, msg);
}

void Server::send_message(const ConnectionPtr& cp, const std::vector<uint8_t>& plain) {
  Connection& c = *cp;
  size_t nfrag = plain.empty() ? 1 : (plain.size() + kFragmentPlain - 1) / kFragmentPlain;
  bool fragmented = nfrag > 1;
  for (size_t i = 0; i < nfrag; i++) {
    size_t off = i * kFragmentPlain;
    size_t n = std::min(kFragmentPlain, plain.size() - off);
    std::vector<uint8_t> chunk(plain.begin() + off, plain.begin() + off + n);
    Packet p;
    p.src = kServerVport;
    p.dst = c.client_vport;
    p.type = DATA;
    p.flags = F_NEED_ACK | F_HAS_SIZE | (fragmented ? F_RELIABLE : 0);
    p.session = c.session;
    p.signature = c.client_sig;
    p.seq = fragmented ? c.out_seq_frag++ : c.out_seq_single++;
    // Fragment ids count 1,2,3... within a message and 0 marks the last (as in the captures).
    // Skip 0 when wrapping so a message over 255 fragments is not cut short.
    p.fragment = (uint8_t)((i + 1 == nfrag) ? 0 : (i % 255) + 1);
    p.payload = encode_payload(chunk, chunk.size() > 128);
    auto bytes = p.encode(key_);
    if (bytes.size() > kMaxPacket)
      LOGW("[%s] packet of %zu bytes to %s may be dropped by the game", name_.c_str(), bytes.size(), c.id().c_str());
    c.queued.push_back({p.seq, fragmented, p.fragment, std::move(bytes), Clock::now(), 0});
  }
  pump(c);
}

}  // namespace acr::prudp
