#include "bots/link.h"

#include <algorithm>

#include "bots/peer.h"

namespace acr::bots {
namespace {

void put32(std::vector<uint8_t>& b, uint32_t v) {
  for (int i = 0; i < 4; i++) b.push_back(uint8_t(v >> (8 * i)));
}
uint32_t rd32(const std::vector<uint8_t>& b, size_t o) {
  return o + 4 <= b.size() ? uint32_t(b[o]) | uint32_t(b[o + 1]) << 8 | uint32_t(b[o + 2]) << 16 | uint32_t(b[o + 3]) << 24 : 0;
}

}  // namespace

std::vector<std::vector<uint8_t>> pack_messages(const std::vector<std::vector<uint8_t>>& msgs) {
  const size_t kMaxBundle = 900;  // leaves room for the headers
  std::vector<std::vector<uint8_t>> out, part;
  size_t size = 0;
  auto flush = [&] {
    if (!part.empty()) out.push_back(do_bundle(part));
    part.clear();
    size = 0;
  };
  for (auto& m : msgs) {
    if (size + m.size() + 4 > kMaxBundle) flush();
    part.push_back(m);
    size += m.size() + 4;
  }
  flush();
  return out;
}

void PlayerLink::send_packet(prudp::Packet& p) {
  p.src = p.dst = kGameVport;
  auto wire = p.encode("");
  if ((p.flags & prudp::F_RELIABLE) && !(p.flags & prudp::F_ACK)) pending_[p.seq] = Pending{wire, now_, 0};
  send_(wire);
}

void PlayerLink::ack(const prudp::Packet& in, const std::vector<uint8_t>& payload) {
  prudp::Packet a;
  a.type = in.type;
  a.flags = prudp::F_ACK | prudp::F_HAS_SIZE;
  a.session = self_.session;
  a.signature = signature_;
  a.seq = in.seq;
  a.fragment = in.fragment;
  a.payload = payload;
  send_packet(a);
}

void PlayerLink::open() {
  asked_ = now_;
  prudp::Packet s;
  s.type = prudp::SYN;
  s.flags = prudp::F_NEED_ACK | prudp::F_HAS_SIZE;
  send_packet(s);
}

void PlayerLink::receive(const std::vector<prudp::Packet>& packets, uint64_t now) {
  now_ = heard_ = now;
  for (auto& p : packets) {
    if (state_ == State::Gone) return;
    on_packet(p);
  }
}

void PlayerLink::on_packet(const prudp::Packet& p) {
  if (p.type == prudp::USER && p.src == kProbeVport) {
    if (p.payload.size() < 9 || p.payload[0] != 0) return;
    pid_ = rd32(p.payload, 1);
    prudp::Packet r;  // our pid and its nonce
    r.type = prudp::USER;
    r.payload = {1};
    put32(r.payload, self_.pid);
    r.payload.insert(r.payload.end(), p.payload.begin() + 5, p.payload.begin() + 9);
    put32(r.payload, 0);
    r.src = r.dst = kProbeVport;
    send_(r.encode(""));
    return;
  }
  if (p.src != kGameVport) return;
  switch (p.type) {
    case prudp::SYN:
      if (p.flags & prudp::F_ACK) {
        if (state_ != State::Syn) return;
        signature_ = p.conn_signature;
        prudp::Packet c;
        c.type = prudp::CONNECT;
        c.flags = prudp::F_RELIABLE | prudp::F_NEED_ACK | prudp::F_HAS_SIZE;
        c.session = self_.session;
        c.signature = signature_;
        c.conn_signature = self_.signature;
        c.seq = out_++;
        std::vector<uint8_t> who;  // as the host's: length, own station, the other one
        put32(who, 8);
        put32(who, self_.station);
        put32(who, station_);
        c.payload = raw_payload(who);
        state_ = State::Connect;
        send_packet(c);
      } else {
        prudp::Packet a;
        a.type = prudp::SYN;
        a.flags = prudp::F_ACK | prudp::F_HAS_SIZE;
        a.seq = p.seq;
        a.conn_signature = self_.signature;
        send_packet(a);
        if (state_ == State::Wait) {
          state_ = State::Syn;
          open();
        }
      }
      return;
    case prudp::CONNECT:
      if (p.flags & prudp::F_ACK) {
        pending_.erase(p.seq);
        if (state_ == State::Connect) state_ = State::Up;
        return;
      }
      if (!signature_) signature_ = p.conn_signature;
      {
        std::vector<uint8_t> who;
        if (inflate_payload(p.payload, who) && who.size() >= 12 && rd32(who, 4)) station_ = rd32(who, 4);
      }
      ack(p, {0});
      break;
    case prudp::DATA:
      if (p.flags & prudp::F_ACK) {
        pending_.erase(p.seq);
        return;
      }
      if (!(p.flags & prudp::F_RELIABLE)) {
        std::vector<uint8_t> data;
        if (p.fragment == 0 && inflate_payload(p.payload, data)) data_(data);
        return;
      }
      ack(p);
      break;
    case prudp::PING:
      if (p.flags & prudp::F_NEED_ACK) ack(p);
      return;
    case prudp::DISCONNECT:
      if (!(p.flags & prudp::F_ACK)) ack(p);
      state_ = State::Gone;
      return;
    default:
      return;
  }
  // Reliable packets in order; CONNECT takes a sequence number too.
  if (int16_t(p.seq - in_) >= 0) early_[p.seq] = p;
  for (auto it = early_.find(in_); it != early_.end(); it = early_.find(in_)) {
    prudp::Packet q = std::move(it->second);
    early_.erase(it);
    in_++;
    std::vector<uint8_t> data;
    if (q.type != prudp::DATA || !inflate_payload(q.payload, data)) continue;
    partial_.insert(partial_.end(), data.begin(), data.end());
    if (q.fragment != 0) continue;
    data.swap(partial_);
    partial_.clear();
    data_(data);
  }
}

void PlayerLink::tick(uint64_t now) {
  now_ = now;
  if (state_ == State::Gone) return;
  if (now - heard_ > 15000) {
    state_ = State::Gone;
    return;
  }
  if (state_ == State::Syn && now - asked_ >= 500) open();
  for (auto& e : pending_) {
    Pending& p = e.second;
    if (now - p.last < 300) continue;
    if (++p.tries > 40) {
      state_ = State::Gone;
      return;
    }
    p.last = now;
    send_(p.wire);
  }
  if (up() && now - pinged_ >= 3000) {
    pinged_ = now;
    prudp::Packet p;
    p.type = prudp::PING;
    p.flags = prudp::F_NEED_ACK | prudp::F_HAS_SIZE;
    p.session = self_.session;
    p.signature = signature_;
    p.seq = ping_out_++;
    send_packet(p);
  }
}

void PlayerLink::send_data(const std::vector<uint8_t>& data, bool reliable) {
  size_t n = reliable ? (std::max)(size_t(1), (data.size() + kMaxChunk - 1) / kMaxChunk) : 1;
  for (size_t i = 0; i < n; i++) {
    prudp::Packet p;
    p.type = prudp::DATA;
    p.flags = reliable ? prudp::F_RELIABLE | prudp::F_NEED_ACK | prudp::F_HAS_SIZE : prudp::F_HAS_SIZE;
    p.session = self_.session;
    p.signature = signature_;
    p.seq = reliable ? out_++ : loose_out_++;
    p.fragment = uint8_t(i + 1 == n ? 0 : i + 1);
    p.payload = n == 1 ? raw_payload(data)
                       : raw_payload({data.begin() + i * kMaxChunk, data.begin() + (std::min)(data.size(), (i + 1) * kMaxChunk)});
    send_packet(p);
  }
}

void PlayerLink::send(const std::vector<std::vector<uint8_t>>& msgs, bool reliable) {
  if (!up()) return;
  for (auto& b : pack_messages(msgs)) send_data(do_frame(b), reliable);
}

void PlayerLink::close() {
  if (signature_ && state_ != State::Gone) {
    prudp::Packet p;
    p.type = prudp::DISCONNECT;
    p.flags = prudp::F_RELIABLE | prudp::F_NEED_ACK | prudp::F_HAS_SIZE;
    p.session = self_.session;
    p.signature = signature_;
    p.seq = out_++;
    p.payload = {0, 1};
    send_packet(p);
  }
  state_ = State::Gone;
}

}  // namespace acr::bots
