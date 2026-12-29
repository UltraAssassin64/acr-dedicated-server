#include "bots/peer.h"
#include <zlib.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <random>
#include "core/log.h"
#include "bots/learned.h"
#include "bots/nav.h"
#include "bots/navgraph.h"

namespace acr::bots {

// ---------------------------------------------------------------------------------------------
// Templates from the two-PC capture (the Deck joining a private Wanted match hosted by the main
// PC). They were byte-identical across two separate joins with different characters, apart from
// the joiner's name / pid string (spliced in below) and the station index in the chatter.
// ---------------------------------------------------------------------------------------------
static const char kTplName[] = "FNTwink";
static const char kTplPidHex[] = "2523";
static const uint32_t kTplPid = 0x2523, kTplCard = 0x20097ce4;

static const char kNsmCreate[] =
    "010001c1000c8d4c8cc00040000001c01193951dda5b9ac009b06464a0001c8f8124155e142be000001fee526e394000001fe000000000"
    "0000000ce00000004000000000000000000000000000000000000000400000000000000000000007e00000000000000000000000000000"
    "00";
static const char kChatterCreate[] = "010001c8c9400000000000004070010000";
static const char kChatterDs2[] = "c8c9400000000000004070014000";
static const char kNsmDs2A[] =
    "a60c8c94000391f02482abc2857c000003fdca4dc728000003fc00000000000000019c0000000800000000000000000000000000000000"
    "000000080000000000000000000000fc000000000000000000000000000000";
static const char kNsmDs2Name[] = "c1000c8d4c8cc00040000001c01193951dda5b9ac008";
static const char kPlayerCreate[] =
    "01c000000000400000000018000043f8000000000006000000000000fe0000000000018000000000000000000000000000008000000000"
    "000000006000000000201800000006000000000001d80000000008000180600000000c0180e008c9ca8eed2dcd6000800646a646601fff"
    "fffbfe0000000000000001bfff800036c00030000000000000000c0000000300000000c0000000003a10100c005ff02c00000003000000"
    "0080000000400000002000000010000000080000000700c000000000000000000000000000000000000036fff000000000000000000000"
    "000000000000";
static const char kSoundCreate[] = "01000100";
static const char kPlayerDs1[] = "c000000000400000000000";
static const char kPlayerDs2First[] = "88000000000000000089ff029ffc";
static const char kPlayerDs2Second[] = "8468404030017fc080";
static const char kPlayerDs2Third[] = "9408";
static const char kPlayerDs2Fourth[] =
    "840f83c0000000000000000000000000000000000000000000000000000000000000224743c01948c3c000000000000000002abc2857c0"
    "00003fdca4dc728000003fc0";
static const size_t kGamerCardWeaponBit = 274;  // in kPlayerDs2Fourth, 3 bytes, low byte first
static const char kStationTail[] = "01000001000001000000000000000000000000000000000000";
// Skin pick (RMC 102 on NetGameInfo) after the player handle and the character byte.
static const char kSkinTail[] =
    "3d000f00000000000000000000000000000000000000000000000000000000891d0f0065230f000000000000000000aaf0a15f000000ff72"
    "9371ca000000ff00";
static const uint8_t kOutcomeOk[] = {0x01, 0x00, 0x06, 0x00};

enum : uint8_t {
  kJoinRequest = 0, kJoinResponse = 1, kUpdate = 2, kDelete = 4, kAction = 5, kCallOutcome = 8, kRmcCall = 10,
  kRmcResponse = 11, kFetch = 13, kBundle = 15, kMigration = 17, kCreateDuplica = 18, kCreatePromote = 19,
  kGetParticipants = 20, kParticipants = 21, kEos = 0xff,
};
enum : uint32_t { kClsIdGen = 5, kClsClock = 18, kClsNsm = 19, kClsPlayer = 23, kClsGameInfo = 25, kClsSpawn = 26, kClsSound = 28, kClsNpc = 24, kClsMatch = 32,
                  kClsCrowd = 43, kClsCloud = 29, kClsAbilities = 30,
                  kClsChatter = 35 };
static constexpr uint8_t kVport = 0x11;      // DO stream, port 1
static constexpr uint8_t kNatVport = 0x51;   // NAT probe stream

std::vector<uint8_t> unhex(const char* h) {
  std::vector<uint8_t> v;
  auto nib = [](char c) { return (uint8_t)(c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10); };
  for (; h[0] && h[1]; h += 2) v.push_back((uint8_t)(nib(h[0]) << 4 | nib(h[1])));
  return v;
}

static uint16_t rd16(const std::vector<uint8_t>& b, size_t o) {
  return o + 2 <= b.size() ? (uint16_t)(b[o] | b[o + 1] << 8) : 0;
}
static uint32_t rd32(const std::vector<uint8_t>& b, size_t o) {
  return o + 4 <= b.size() ? (uint32_t)b[o] | (uint32_t)b[o + 1] << 8 | (uint32_t)b[o + 2] << 16 | (uint32_t)b[o + 3] << 24
                           : 0;
}
static void put16(std::vector<uint8_t>& b, uint16_t v) {
  b.push_back((uint8_t)v);
  b.push_back((uint8_t)(v >> 8));
}
static void put32(std::vector<uint8_t>& b, uint32_t v) {
  for (int i = 0; i < 4; i++) b.push_back((uint8_t)(v >> (8 * i)));
}
static void put64(std::vector<uint8_t>& b, uint64_t v) {
  for (int i = 0; i < 8; i++) b.push_back((uint8_t)(v >> (8 * i)));
}
static void put_qstring(std::vector<uint8_t>& b, const std::string& s) {
  put16(b, (uint16_t)(s.size() + 1));
  b.insert(b.end(), s.begin(), s.end());
  b.push_back(0);
}

std::vector<uint8_t> do_frame(const std::vector<uint8_t>& msg) {
  std::vector<uint8_t> f;
  put32(f, (uint32_t)msg.size());
  f.insert(f.end(), msg.begin(), msg.end());
  f.push_back(prudp::checksum("", f.data(), f.size()));
  return f;
}

std::vector<std::vector<uint8_t>> do_unframe(const std::vector<uint8_t>& d) {
  std::vector<std::vector<uint8_t>> out;
  size_t o = 0;
  while (o + 4 <= d.size()) {
    uint32_t n = rd32(d, o);
    if (n == 0 || o + 4 + n > d.size()) break;
    out.emplace_back(d.begin() + o + 4, d.begin() + o + 4 + n);
    o += 4 + n + 1;  // + checksum byte
  }
  return out;
}

std::vector<uint8_t> do_bundle(const std::vector<std::vector<uint8_t>>& msgs) {
  std::vector<uint8_t> b{kBundle};
  for (auto& m : msgs) {
    put32(b, (uint32_t)m.size());
    b.insert(b.end(), m.begin(), m.end());
  }
  put32(b, 0);
  return b;
}

std::vector<prudp::Packet> split_datagram(const uint8_t* d, size_t len, bool* all_ok) {
  std::vector<prudp::Packet> out;
  if (all_ok) *all_ok = true;
  size_t o = 0;
  while (o + 11 <= len) {
    const uint8_t* p = d + o;
    uint8_t type = p[2] & 7, flags = p[2] >> 3;
    size_t q = 10 + ((type == prudp::SYN || type == prudp::CONNECT) ? 4 : 0) + (type == prudp::DATA ? 1 : 0);
    size_t total = len - o;
    if (flags & prudp::F_HAS_SIZE) {
      if (o + q + 2 > len) break;
      total = q + 2 + (size_t)(p[q] | p[q + 1] << 8) + 1;
      if (o + total > len) break;
    }
    bool ok = false;
    auto pk = prudp::Packet::decode(p, total, "", &ok);
    if (!pk) break;
    if (!ok && all_ok) *all_ok = false;
    out.push_back(std::move(*pk));
    o += total;
  }
  return out;
}

// ---- bit-packed strings ----
static std::vector<bool> to_bits(const std::vector<uint8_t>& b) {
  std::vector<bool> v;
  v.reserve(b.size() * 8);
  for (uint8_t x : b)
    for (int i = 7; i >= 0; i--) v.push_back((x >> i) & 1);
  return v;
}
static std::vector<uint8_t> from_bits(const std::vector<bool>& v) {
  std::vector<uint8_t> b((v.size() + 7) / 8, 0);
  for (size_t i = 0; i < v.size(); i++)
    if (v[i]) b[i / 8] |= (uint8_t)(0x80 >> (i % 8));
  return b;
}
static std::vector<bool> string_bits(const std::string& s) {
  std::vector<uint8_t> b;
  put16(b, (uint16_t)s.size());
  b.insert(b.end(), s.begin(), s.end());
  return to_bits(b);
}

bool splice_bit_string(std::vector<uint8_t>& blob, const std::string& from, const std::string& to) {
  auto bits = to_bits(blob);
  auto pat = string_bits(from);
  auto it = std::search(bits.begin(), bits.end(), pat.begin(), pat.end());
  if (it == bits.end()) return false;
  auto rep = string_bits(to);
  size_t at = (size_t)(it - bits.begin());
  bits.erase(bits.begin() + at, bits.begin() + at + pat.size());
  bits.insert(bits.begin() + at, rep.begin(), rep.end());
  // Same number of padding bits as before: the length changes by whole bytes.
  blob = from_bits(bits);
  return true;
}

static void set_bits(std::vector<uint8_t>& b, size_t first_bit, int count, uint32_t value) {
  for (int i = 0; i < count; i++) {
    size_t bit = first_bit + i;
    if (bit / 8 >= b.size()) return;
    bool on = (value >> (count - 1 - i)) & 1;
    uint8_t mask = (uint8_t)(0x80 >> (bit % 8));
    b[bit / 8] = (uint8_t)(on ? (b[bit / 8] | mask) : (b[bit / 8] & ~mask));
  }
}

// {u16 length, u8 count, count x {u8 character, 61 bytes of look (weapon...), u8 n, n x u32 player,
// u8 left}}. The length, the characters and the handles all have to fit, so a wrong offset can't pass.
bool read_skins_used(const std::vector<uint8_t>& blob, std::vector<SkinUse>& out) {
  const size_t kLook = 61, bits = blob.size() * 8;
  for (size_t at = 0; at + 24 <= bits; at++) {
    auto byte = [&](size_t i) {
      size_t bit = at + 8 * i, k = bit / 8, s = bit % 8;
      return uint8_t(s ? blob[k] << s | blob[k + 1] >> (8 - s) : blob[k]);
    };
    size_t len = byte(0) | byte(1) << 8, n = byte(2), p = 3, end = 2 + len;
    if (n < 1 || n > 8 || at + 8 * end > bits) continue;
    std::vector<SkinUse> v;
    for (; v.size() < n && p + kLook + 2 <= end; p++) {
      SkinUse u;
      u.skin = byte(p);
      size_t players = byte(p + 1 + kLook);
      p += 2 + kLook;
      if (u.skin < 0x33 || u.skin > 0x49 || players > 8 || p + 4 * players + 1 > end) break;
      for (size_t i = 0; i < players; i++, p += 4)
        u.players.push_back(uint32_t(byte(p)) | uint32_t(byte(p + 1)) << 8 | uint32_t(byte(p + 2)) << 16 |
                            uint32_t(byte(p + 3)) << 24);
      if (std::any_of(u.players.begin(), u.players.end(), [](uint32_t h) { return h >> 22 != kClsPlayer; })) break;
      u.left = byte(p);
      v.push_back(u);
    }
    if (v.size() != n || p != end) continue;
    out = v;
    return true;
  }
  return false;
}

// {u16 length, u8 count, count x {u8 team, u32 its first player, u8 how many more may join, u8 n, n x u32 player}},
// also at any bit offset.
bool read_teams(const std::vector<uint8_t>& blob, std::vector<Team>& out) {
  const size_t bits = blob.size() * 8;
  for (size_t at = 0; at + 24 <= bits; at++) {
    auto byte = [&](size_t i) {
      size_t bit = at + 8 * i, k = bit / 8, s = bit % 8;
      return uint8_t(s ? blob[k] << s | blob[k + 1] >> (8 - s) : blob[k]);
    };
    auto word = [&](size_t i) { return uint32_t(byte(i)) | uint32_t(byte(i + 1)) << 8 | uint32_t(byte(i + 2)) << 16 | uint32_t(byte(i + 3)) << 24; };
    size_t len = byte(0) | byte(1) << 8, n = byte(2), p = 3, end = 2 + len;
    if (n < 1 || n > 4 || at + 8 * end > bits) continue;
    std::vector<Team> v;
    for (; v.size() < n && p + 7 <= end;) {
      Team t;
      t.id = byte(p);
      size_t players = byte(p + 6);
      t.leader = word(p + 1);
      if (t.id > 3 || word(p + 1) >> 22 != kClsPlayer || players > 8 || p + 7 + 4 * players > end) break;
      p += 7;
      for (size_t i = 0; i < players; i++, p += 4) t.players.push_back(word(p));
      if (std::any_of(t.players.begin(), t.players.end(), [](uint32_t h) { return h >> 22 != kClsPlayer; })) break;
      v.push_back(t);
    }
    if (v.size() != n || p != end) continue;
    out = v;
    return true;
  }
  return false;
}

uint8_t smaller_team(const std::vector<Team>& teams, uint32_t host_player) {
  size_t size[2] = {0, 0};
  uint8_t host = 0;
  for (auto& t : teams) {
    if (t.id > 1) continue;
    size[t.id] = t.players.size();
    if (std::find(t.players.begin(), t.players.end(), host_player) != t.players.end()) host = t.id;
  }
  return size[0] == size[1] ? uint8_t(1 - host) : uint8_t(size[1] < size[0]);
}

int read_game_phase(const std::vector<uint8_t>& d) {
  // Alone in the update, or behind the contracts.
  int v = -1;
  if (d.size() == 2 && d[0] == 0x90) v = d[1];
  else if (d.size() > 4 && (d[0] & 0xc0) == 0xc0 && ((d[d.size() - 2] & 0x3f) == 0x2c)) v = d.back();
  return v >= 0 && v % 4 == 0 && v / 4 >= 2 && v / 4 <= 6 ? v / 4 : 0;
}

int64_t read_round_start(const std::vector<uint8_t>& d) {
  // 6 bits say which member it is, so the time's first two bits are in the same byte: 9c, 9d, 9e or 9f.
  if (d.size() < 5 || (d[0] & 0xfc) != 0x9c) return -1;
  uint32_t v = 0;
  for (int i = 0; i < 4; i++) v |= uint32_t(uint8_t(d[i] << 6 | d[i + 1] >> 2)) << (8 * i);
  return v;
}

static std::string pid_hex(uint32_t pid) {
  char s[16];
  std::snprintf(s, sizeof s, "%X", pid);
  return s;
}

// Weapon object id of each character: the one it comes with, from the game settings (warehouse.xml, where a
// character's own weapons are numbered <character><kind><variant>), the same as in every recorded pick.
uint32_t character_weapon(uint8_t skin) {
  switch (skin) {
    case 0x33: return 0x0f1cc1;  // Sentinel
    case 0x34: return 0x0f1bf9;  // Vanguard
    case 0x35: return 0x0f1ded;  // Guardian
    case 0x36: return 0x0f1c5d;  // Vizier
    case 0x37: return 0x0f1b95;  // Trickster
    case 0x39: return 0x0f1bf9;  // Champion
    case 0x3a: return 0x0f1c5d;  // Corsair
    case 0x3b: return 0x0f1b95;  // Thespian
    case 0x3c: return 0x0f1d25;  // Deacon
    case 0x3d: return 0x0f1ded;  // Brigand
    case 0x3e: return 0x0f1d89;  // Bombardier
    case 0x3f: return 0x0f1d89;  // Count
    case 0x40: return 0x0f1d25;  // Privateer
    case 0x41: return 0x0f1d25;  // Gladiator
    case 0x42: return 0x0f1ded;  // Renegade
    case 0x43: return 0x0f1d25;  // Crusader
    case 0x46: return 0x0aaec5;  // Ottoman Jester
    case 0x47: return 0x0ad5d5;  // Ottoman Doctor
    case 0x48: return 0x0afce5;  // Courtesan
    case 0x49: return 0x0b2585;  // Knight
  }
  return 0;
}

// The gamer card part of a NetPlayer's ds2: the character shown (bits 10..17) and its weapon id. The
// game sends one for each character looked at in the picker and one after the pick.
constexpr uint8_t kCount = 0x3f;  // the character all corrupted wear
std::vector<uint8_t> gamer_card(uint8_t skin) {
  auto d = unhex(kPlayerDs2Fourth);
  set_bits(d, 10, 8, skin);
  if (uint32_t w = character_weapon(skin))
    for (int i = 0; i < 3; i++) set_bits(d, kGamerCardWeaponBit + 8 * i, 8, (w >> (8 * i)) & 0xff);
  return d;
}

// Character names, confirmed by eye in live matches; "?" until seen.
const char* character_name(uint8_t skin) {
  switch (skin) {
    case 0x33: return "Sentinel";
    case 0x34: return "Vanguard";
    case 0x35: return "Guardian";
    case 0x36: return "Vizier";
    case 0x37: return "Trickster";
    case 0x39: return "Champion";
    case 0x3a: return "Corsair";
    case 0x3b: return "Thespian";
    case 0x3c: return "Deacon";
    case 0x3d: return "Brigand";
    case 0x3e: return "Bombardier";
    case 0x3f: return "Count";
    case 0x40: return "Privateer";
    case 0x41: return "Gladiator";
    case 0x42: return "Renegade";
    case 0x43: return "Crusader";
    case 0x46: return "Ottoman Jester";
    case 0x47: return "Ottoman Doctor";
    case 0x48: return "Courtesan";
    case 0x49: return "Knight";
  }
  return "?";
}

std::vector<uint8_t> skin_pick_args(uint32_t player, uint8_t skin) {
  std::vector<uint8_t> a;  // {u32 player, u8 character, rest as the Deck sent it}
  put32(a, player);
  a.push_back(skin);
  auto t = unhex(kSkinTail);
  // The character's own weapon (u32 at 31). With another character's weapon it hangs from the
  // wrong bone (the Count's mace in the Corsair's head).
  if (uint32_t w = character_weapon(skin))
    for (int i = 0; i < 4; i++) t[31 + i] = uint8_t(w >> (8 * i));
  a.insert(a.end(), t.begin(), t.end());
  return a;
}

// The station name is "<3 bytes><session id> <game version> <pid>", all hex. The host checks both
// numbers against its own match (0x80650002 for another session id, 0x8065000a for the version).
std::vector<uint8_t> join_request(uint32_t pid, uint32_t session_id, uint32_t version) {
  // AuthenticationInfo (3 x u8, 4 x u32) then StationIdentification (2 strings, 2 x u32).
  std::vector<uint8_t> m = unhex("0002020a0300010073bf0400d102000000000000");
  char ids[32];
  snprintf(ids, sizeof ids, "%X %X ", session_id, version);
  put_qstring(m, std::string("\x02\x02\x01", 3) + ids + pid_hex(pid));
  put_qstring(m, "");
  put32(m, 0);
  put32(m, 0);
  return m;
}

bool inflate_payload(const std::vector<uint8_t>& p, std::vector<uint8_t>& out) {
  out.clear();
  if (p.empty()) return true;
  if (p[0] == 0) {
    out.assign(p.begin() + 1, p.end());
    return true;
  }
  z_stream zs{};
  if (inflateInit(&zs) != Z_OK) return false;
  zs.next_in = const_cast<Bytef*>(p.data() + 1);
  zs.avail_in = (uInt)(p.size() - 1);
  uint8_t tmp[8192];
  int rc;
  do {
    zs.next_out = tmp;
    zs.avail_out = sizeof tmp;
    rc = inflate(&zs, Z_NO_FLUSH);
    if (rc != Z_OK && rc != Z_STREAM_END) {
      inflateEnd(&zs);
      return false;
    }
    out.insert(out.end(), tmp, tmp + (sizeof tmp - zs.avail_out));
  } while (rc != Z_STREAM_END);
  inflateEnd(&zs);
  return true;
}

std::vector<uint8_t> raw_payload(const std::vector<uint8_t>& data) {
  std::vector<uint8_t> p{0};
  p.insert(p.end(), data.begin(), data.end());
  return p;
}

// ---------------------------------------------------------------------------------------------

// Every bot of this server (one thread), so bodies can keep apart from each other.
static std::vector<Peer*>& all_peers() {
  static std::vector<Peer*> v;
  return v;
}

Peer::Peer(PeerConfig c) : cfg_(std::move(c)) {
  all_peers().push_back(this);
  std::random_device rd;
  my_sig_ = (rd() & 0xffffff00u) | 0x5a;
  my_session_ = (uint8_t)(rd() % 254 + 1);
  seed_ = rd() | 1;
  nonce_ = rd() & 0xffff;
}

Peer::~Peer() {
  auto& v = all_peers();
  v.erase(std::remove(v.begin(), v.end(), this), v.end());
}

std::string Peer::url1() const {
  return "prudp:/address=" + net::ipv4_str(cfg_.local_ip) + ";port=" + std::to_string(sock_.port()) +
         ";RVCID=" + std::to_string(cfg_.pid);
}
std::string Peer::url2() const {
  return "prudp:/address=" + net::ipv4_str(cfg_.local_ip) + ";port=" + std::to_string(sock_.port()) +
         ";PID=" + std::to_string(cfg_.pid) + ";sid=15;RVCID=" + std::to_string(cfg_.pid) + ";type=3";
}

bool Peer::start() {
  if (!sock_.bind("0.0.0.0", 0)) return false;
  if (!cfg_.log_path.empty()) {
    if (FILE* f = std::fopen(cfg_.log_path.c_str(), "w")) log_ = std::make_unique<Writer>(f);
    if (log_) log_->write("# bot " + cfg_.name + " pid " + std::to_string(cfg_.pid) + " peer log (tools/peerlog_decode.py)\n");
  }
  t0_ = 0;
  LOGI("[bot %s] joining the match hosted at %s from %s:%u", cfg_.name.c_str(), cfg_.host.str().c_str(),
       net::ipv4_str(cfg_.local_ip).c_str(), sock_.port());
  return true;
}

void Peer::log_line(char dir, const uint8_t* d, size_t n, const net::Endpoint* who) {
  if (!log_) return;
  log_->write(std::to_string(now_) + " 0 " + dir + " " + (who ? *who : cfg_.host).str() + " len " + std::to_string(n) + " " + hex(d, n) + "\n");
}

// The next join overwrites the peer log, so a failed session's log gets a name of its own.
void Peer::keep_log() {
  if (!log_) return;
  log_.reset();
  std::string kept = cfg_.log_path;
  size_t dot = kept.find(".peerlog.txt");
  if (dot != std::string::npos) kept.erase(dot);
  kept += ".dropped-" + std::to_string((unsigned long long)std::time(nullptr)) + ".peerlog.txt";
  if (std::rename(cfg_.log_path.c_str(), kept.c_str()) == 0) LOGI("[bot %s] its peer log is kept in %s", cfg_.name.c_str(), kept.c_str());
}

void Peer::send_raw(const std::vector<uint8_t>& wire) {
  log_line('S', wire.data(), wire.size());
  sock_.send(cfg_.host, wire.data(), wire.size());
}

void Peer::send_packet(prudp::Packet& p) {
  p.src = p.dst = kVport;
  auto wire = p.encode("");
  bool reliable = (p.flags & prudp::F_RELIABLE) && !(p.flags & prudp::F_ACK);
  if (reliable) pending_[p.seq] = Pending{wire, now_, 0};
  send_raw(wire);
}

void Peer::send_reliable_data(const std::vector<uint8_t>& data) {
  // The game silently ignores packets over about 1000 bytes (see prudp/server.cpp): never acknowledged,
  // and everything after them waits.
  const size_t kChunk = kMaxChunk;
  size_t n = (data.size() + kChunk - 1) / kChunk;
  if (n == 0) n = 1;
  for (size_t i = 0; i < n; i++) {
    prudp::Packet p;
    p.type = prudp::DATA;
    p.flags = prudp::F_RELIABLE | prudp::F_NEED_ACK | prudp::F_HAS_SIZE;
    p.session = my_session_;
    p.signature = host_sig_;
    p.seq = rel_out_++;
    p.fragment = (uint8_t)(i + 1 == n ? 0 : i + 1);
    size_t a = i * kChunk, b = (std::min)(data.size(), a + kChunk);
    p.payload = raw_payload(std::vector<uint8_t>(data.begin() + a, data.begin() + b));
    send_packet(p);
  }
}

void Peer::send_unreliable_data(const std::vector<uint8_t>& data) {
  prudp::Packet p;
  p.type = prudp::DATA;
  p.flags = prudp::F_HAS_SIZE;
  p.session = my_session_;
  p.signature = host_sig_;
  p.seq = unrel_out_++;
  p.payload = raw_payload(data);
  send_packet(p);
}

void Peer::send_msg(const std::vector<uint8_t>& msg, bool reliable) {
  tx_msgs_++;
  auto f = do_frame(msg);
  reliable ? send_reliable_data(f) : send_unreliable_data(f);
}

// Calls that go to one object's owner have one of these set; all others go to every game.
static bool for_everyone(const std::vector<uint8_t>& m, uint32_t my_station) {
  if (m.empty()) return false;
  switch (m[0]) {
    case kRmcCall: return (rd32(m, 3) & 7) == 7 && !(rd32(m, 3) & 0x180);
    case kCreateDuplica: return rd32(m, 5) == my_station;
    case kUpdate:
    case kDelete: return true;  // we only send these about our own objects
    default: return false;
  }
}

void Peer::send_msgs(const std::vector<std::vector<uint8_t>>& msgs, bool reliable) {
  for (auto& b : pack_messages(msgs)) send_msg(b, reliable);
  tx_msgs_ += msgs.size() > 1 ? msgs.size() - 1 : 0;
  std::vector<std::vector<uint8_t>> all;
  for (auto& m : msgs) {
    if (!for_everyone(m, my_station_)) continue;
    all.push_back(m);
    remember(m);
  }
  if (all.empty()) return;
  for (auto& l : links_)
    if (l.second->introduced) l.second->send(all, reliable);
}

// ---- the other players' games ----

// What a game that connects later has to be told: our objects and the last value of each of their fields.
// A bit-packed update starts with a 1 and the number of its first field: some zeros, a 1 and as many bits as zeros. That
// can reach into the second byte: 840f.. (the gamer card with the character) isn't the field of 847fc080 (ready).
int update_field(const std::vector<uint8_t>& ds2) {
  auto bit = [&](size_t i) { return i / 8 < ds2.size() ? ds2[i / 8] >> (7 - i % 8) & 1 : 0; };
  int zeros = 0;
  while (zeros < 6 && !bit(size_t(1 + zeros))) zeros++;
  int number = 0;
  for (int i = 0; i <= zeros; i++) number = number << 1 | bit(size_t(1 + zeros + i));
  return zeros << 8 | number;
}

void Peer::remember(const std::vector<uint8_t>& m) {
  uint32_t obj = rd32(m, 1);
  if (m[0] == kDelete) {
    announced_.erase(std::remove_if(announced_.begin(), announced_.end(),
                                    [&](const std::vector<uint8_t>& o) { return rd32(o, 1) == obj; }),
                     announced_.end());
    return;
  }
  if (m[0] == kRmcCall || (m[0] == kUpdate && (m.size() < 7 || (obj == player_ && m[5] == 1)))) return;  // movement
  auto field = [](const std::vector<uint8_t>& u) { return update_field({u.begin() + 6, u.end()}); };
  for (auto& o : announced_) {
    if (o[0] != m[0] || rd32(o, 1) != obj) continue;
    if (m[0] == kUpdate && (o[5] != m[5] || (m[5] == 2 && field(o) != field(m)))) continue;
    o = m;
    return;
  }
  announced_.push_back(m);
}

void Peer::on_player_datagram(const net::Endpoint& from, const uint8_t* d, size_t n) {
  log_line('R', d, n, &from);
  auto packets = split_datagram(d, n);
  auto it = links_.find(from.str());
  if (it == links_.end()) {
    // Only a game that starts the usual way, and no more than a match holds.
    if (packets.empty() || links_.size() >= 7 || state_ >= State::Leaving || !my_station_) return;
    bool probe = packets[0].type == prudp::USER && packets[0].src == kNatVport;
    bool syn = packets[0].type == prudp::SYN && !(packets[0].flags & prudp::F_ACK) && packets[0].src == kVport;
    if (!probe && !syn) return;
    LOGI("[bot %s] another player's game (%s) connects to this bot", cfg_.name.c_str(), from.str().c_str());
    auto send = [this, from](const std::vector<uint8_t>& wire) {
      log_line('S', wire.data(), wire.size(), &from);
      sock_.send(from, wire.data(), wire.size());
    };
    auto link = std::make_unique<PlayerLink>(PlayerLink::Self{cfg_.pid, my_station_, my_sig_, my_session_}, send, nullptr);
    PlayerLink* l = link.get();
    l->on_data([this, l](const std::vector<uint8_t>& data) { on_player_data(*l, data); });
    it = links_.emplace(from.str(), std::move(link)).first;
  }
  it->second->receive(packets, now_);
}

void Peer::on_player_data(PlayerLink& link, const std::vector<uint8_t>& data) {
  std::vector<std::vector<uint8_t>> out, all, back;
  std::function<void(const std::vector<uint8_t>&)> take = [&](const std::vector<uint8_t>& m) {
    if (m.empty()) return;
    if (m[0] == kBundle) {
      for (size_t o = 1; o + 4 <= m.size();) {
        uint32_t n = rd32(m, o);
        if (n == 0 || o + 4 + n > m.size()) break;
        take({m.begin() + o + 4, m.begin() + o + 4 + n});
        o += 4 + n;
      }
      return;
    }
    // Joining, the match's own objects and who owns what stay between us and the host.
    if (m[0] == kUpdate || m[0] == kDelete || m[0] == kRmcCall || m[0] == kCreateDuplica) on_message(m, out);
    else if (other_kinds_.insert(m[0]).second)
      LOGI("[bot %s] message %u from another player, not used: %s", cfg_.name.c_str(), m[0], hex(m).substr(0, 160).c_str());
  };
  for (auto& m : do_unframe(data)) take(m);
  for (auto& m : out) (for_everyone(m, my_station_) ? all : back).push_back(m);
  if (!all.empty()) send_msgs(all);
  if (!back.empty()) link.send(back);
}

void Peer::link_timers(uint64_t now) {
  for (auto it = links_.begin(); it != links_.end();) {
    PlayerLink& l = *it->second;
    l.tick(now);
    if (l.gone()) {
      LOGI("[bot %s] the link to the player at %s ended", cfg_.name.c_str(), it->first.c_str());
      it = links_.erase(it);
      continue;
    }
    if (l.up() && !l.introduced && state_ == State::Live) {
      l.introduced = true;
      auto all = announced_;
      if (placed_ && !dead_)
        all.push_back(rmc_call(0x807, player_, 25, getting_relevant_args(body_.x, body_.y, body_.z, transitions_, transitions_ ? transition_at_ : -1.0f)));
      l.send(all);
      LOGI("[bot %s] linked to the player at %s (pid %u, station %08x), %zu messages about this bot sent",
           cfg_.name.c_str(), it->first.c_str(), l.pid(), l.station(), all.size());
    }
    ++it;
  }
}

void Peer::ack(const prudp::Packet& in, const std::vector<uint8_t>& payload) {
  prudp::Packet a;
  a.type = in.type;
  a.flags = prudp::F_ACK | prudp::F_HAS_SIZE;
  a.session = my_session_;
  a.signature = host_sig_;
  a.seq = in.seq;
  a.fragment = in.fragment;
  a.payload = payload;
  send_packet(a);
}

void Peer::poll(uint64_t now) {
  now_ = now;
  if (!t0_) {
    t0_ = now;
    last_rx_ = now;
  }
  uint8_t buf[4096];
  for (int i = 0; i < 256; i++) {
    net::Endpoint from;
    int n = sock_.recv(buf, sizeof buf, from);
    if (n == 0) break;
    if (n < 0) continue;  // e.g. ICMP port unreachable on Windows
    if (!(from == cfg_.host)) {
      on_player_datagram(from, buf, (size_t)n);
      continue;
    }
    last_rx_ = now;
    log_line('R', buf, (size_t)n);
    on_datagram(buf, (size_t)n);
  }
  timers(now);
}

void Peer::on_datagram(const uint8_t* d, size_t n) {
  for (auto& p : split_datagram(d, n)) on_packet(p);
}

void Peer::on_packet(const prudp::Packet& p) {
  if (state_ == State::Gone) return;
  if (p.type == prudp::USER && p.src == kNatVport) {
    if (!p.payload.empty() && p.payload[0] == 1 && state_ == State::Probe) {
      state_ = State::Syn;
      syn_tries_ = 0;
      state_at_ = 0;
    } else if (!p.payload.empty() && p.payload[0] == 0 && p.payload.size() >= 9) {
      prudp::Packet r;  // the host probes us: answer with our pid and its nonce
      r.type = prudp::USER;
      r.payload = {1};
      put32(r.payload, cfg_.pid);
      r.payload.insert(r.payload.end(), p.payload.begin() + 5, p.payload.begin() + 9);
      put32(r.payload, 0);
      r.src = r.dst = kNatVport;
      send_raw(r.encode(""));
    }
    return;
  }
  if (p.src != kVport) return;
  switch (p.type) {
    case prudp::SYN:
      if (p.flags & prudp::F_ACK) {
        if (state_ != State::Syn) return;
        host_sig_ = p.conn_signature;
        prudp::Packet c;
        c.type = prudp::CONNECT;
        c.flags = prudp::F_RELIABLE | prudp::F_NEED_ACK | prudp::F_HAS_SIZE;
        c.session = my_session_;
        c.signature = host_sig_;
        c.conn_signature = my_sig_;
        c.seq = rel_out_++;
        c.payload = raw_payload(unhex("080000000000000000000000"));
        send_packet(c);
        state_ = State::Connect;
        LOGI("[bot %s] connected to the host (sig %08x)", cfg_.name.c_str(), host_sig_);
      } else {
        // The host opens its own direction of the link: answer with our signature.
        prudp::Packet a;
        a.type = prudp::SYN;
        a.flags = prudp::F_ACK | prudp::F_HAS_SIZE;
        a.seq = p.seq;
        a.conn_signature = my_sig_;
        send_packet(a);
      }
      return;
    case prudp::CONNECT:
      if (p.flags & prudp::F_ACK) {
        pending_.erase(p.seq);
        if (state_ == State::Connect) {
          state_ = State::Participants;
          std::vector<uint8_t> m{kGetParticipants};
          put32(m, 2);
          put_qstring(m, url1());
          put_qstring(m, url2());
          send_msg(m);
        }
      } else {
        if (!host_sig_) host_sig_ = p.conn_signature;
        ack(p, {0});
        if ((int16_t)(p.seq - rel_in_) >= 0) rel_buf_[p.seq] = p;
      }
      break;
    case prudp::DATA:
      if (p.flags & prudp::F_ACK) {
        pending_.erase(p.seq);
        return;
      }
      if (p.flags & prudp::F_RELIABLE) {
        ack(p);
        if ((int16_t)(p.seq - rel_in_) >= 0) rel_buf_[p.seq] = p;
      } else {
        std::vector<uint8_t> data;
        if (p.fragment == 0 && inflate_payload(p.payload, data)) on_data(data);
        return;
      }
      break;
    case prudp::PING:
      if (p.flags & prudp::F_NEED_ACK) ack(p);
      return;
    case prudp::DISCONNECT:
      if (p.flags & prudp::F_ACK) {
        pending_.erase(p.seq);
        if (state_ == State::Leaving) state_ = State::Gone;
      } else {
        ack(p);
        LOGI("[bot %s] the host closed the link", cfg_.name.c_str());
        state_ = State::Gone;
      }
      return;
    default:
      return;
  }
  // Deliver reliable packets in order (CONNECT takes a sequence number too).
  while (true) {
    auto it = rel_buf_.find(rel_in_);
    if (it == rel_buf_.end()) break;
    prudp::Packet q = std::move(it->second);
    rel_buf_.erase(it);
    rel_in_++;
    if (q.type == prudp::DATA) on_reliable_payload(q.payload, q.fragment);
  }
}

void Peer::on_reliable_payload(const std::vector<uint8_t>& payload, uint8_t frag) {
  std::vector<uint8_t> data;
  if (!inflate_payload(payload, data)) {
    LOGW("[bot %s] could not unpack a packet from the host", cfg_.name.c_str());
    return;
  }
  if (frag != 0) {
    frag_acc_.insert(frag_acc_.end(), data.begin(), data.end());
    return;
  }
  if (!frag_acc_.empty()) {
    frag_acc_.insert(frag_acc_.end(), data.begin(), data.end());
    data.swap(frag_acc_);
    frag_acc_.clear();
  }
  on_data(data);
}

void Peer::on_data(const std::vector<uint8_t>& data) {
  std::vector<std::vector<uint8_t>> out;
  for (auto& m : do_unframe(data)) on_message(m, out);
  send_msgs(out);
  if (state_ == State::Joined && phase_ == 0 && idgen_asked_ > 0 && idgen_answered_ >= idgen_asked_) {
    phase_ = 1;
    phase_at_ = now_ + 300;
  }
}

std::vector<uint8_t> Peer::rmc_call(uint32_t flags, uint32_t target, uint16_t method,
                                    const std::vector<uint8_t>& args) {
  std::vector<uint8_t> m{kRmcCall};
  put16(m, call_id_++);
  put32(m, flags);
  put32(m, my_station_);
  put32(m, target);
  put16(m, method);
  m.insert(m.end(), args.begin(), args.end());
  return m;
}

std::vector<uint8_t> Peer::update(uint32_t obj, uint8_t ds, const std::vector<uint8_t>& data) const {
  std::vector<uint8_t> m{kUpdate};
  put32(m, obj);
  m.push_back(ds);
  m.insert(m.end(), data.begin(), data.end());
  return m;
}

std::vector<uint8_t> Peer::create(uint32_t obj, const std::vector<uint8_t>& data) const {
  std::vector<uint8_t> m{kCreateDuplica};
  put32(m, obj);
  put32(m, my_station_);
  m.push_back(2);
  m.insert(m.end(), data.begin(), data.end());
  return m;
}

std::vector<uint8_t> Peer::station_ds1(uint8_t version) const {
  std::vector<uint8_t> d{version};
  put_qstring(d, url1());
  put_qstring(d, url2());
  auto tail = unhex(kStationTail);
  d.insert(d.end(), tail.begin(), tail.end());
  return d;
}

uint32_t Peer::id_for(uint32_t cls) {
  auto it = id_start_.find(cls);
  uint32_t idx = it != id_start_.end() ? it->second : (((my_station_ & 0x3fffff) - 1) * 0x100 + 1);
  return cls << 22 | (idx & 0x3fffff);
}

// Paces measured on real players (two-PC capture): speed byte 19 = 1.9 m/s, 65 = 5.1 m/s. The
// speed we send has to match how fast we move, or the host's copy drifts and snaps back.
static const uint64_t kKeepCivilianMs = 15000, kLeastCivilianMs = 3000;  // the Deck kept them 3 s, one in ten for over a minute
static const float kWalkPace = 1.9f, kWalkSpeed = 0.2f, kRunPace = 5.1f, kRunSpeed = 0.8f;
// Sprinting, as players do in a chase: byte 126 and flags 04 (Manhunt recording).
static const float kSprintPace = 6.1f, kSprintSpeed = 0.997f;
// How long a chaser must be out of sight before the prey has escaped. A guess: not measured.
static const uint64_t kEscapeMs = 8000;

// Game messages the host sent to the Deck (capture 2) that need nothing from a bot: other players'
// and NPCs' own state, scores, anti-cheat data.
// 109 and 110: the host marks a civilian a player locked by mistake in Assassinate (UnsetVIP, RequestVIP).
static bool expected_call(uint16_t method) {
  static const std::set<uint16_t> ok = {2,  4,  14, 15, 17, 18, 21, 22, 24, 25, 26, 27, 28,  30,  31,  33,  34,  35,
                                        36, 37, 38, 39, 128, 129, 40,  41,  42, 52, 53, 55, 58,
                                        59, 60, 61, 71, 73, 84, 90, 91, 96, 97, 100, 109, 110, 119, 124, 142, 143, 144, 146, 148,
                                        // Artifact Assault: scores, taken, dropped, brought home; the end's scoreboard
                                        75, 81, 87, 156, 158, 159, 162, 163};
  return ok.count(method) != 0;
}

static void outcome_ok(std::vector<std::vector<uint8_t>>& out, uint16_t call) {
  std::vector<uint8_t> m{kCallOutcome};
  put16(m, call);
  m.insert(m.end(), kOutcomeOk, kOutcomeOk + 4);
  out.push_back(m);
}

void Peer::on_message(const std::vector<uint8_t>& m, std::vector<std::vector<uint8_t>>& out) {
  if (m.empty()) return;
  rx_msgs_++;
  switch (m[0]) {
    case kBundle: {
      size_t o = 1;
      while (o + 4 <= m.size()) {
        uint32_t n = rd32(m, o);
        if (n == 0 || o + 4 + n > m.size()) break;
        on_message(std::vector<uint8_t>(m.begin() + o + 4, m.begin() + o + 4 + n), out);
        o += 4 + n;
      }
      break;
    }
    case kParticipants:
      if (state_ == State::Participants) {
        send_msg(join_request(cfg_.pid, cfg_.session_id, cfg_.game_version));  // on its own, not in a bundle (as the Deck sent it)
        state_ = State::Joining;
      }
      break;
    case kJoinResponse:
      if (m.size() >= 10 && m[1] == 1) {
        my_station_ = rd32(m, 2);
        host_station_ = rd32(m, 6);
        state_ = State::Joined;
        LOGI("[bot %s] JOINED the match: station %08x (host station %08x)", cfg_.name.c_str(), my_station_,
             host_station_);
      } else {
        if (m.size() >= 6) refused_code_ = rd32(m, 2);
        LOGW("[bot %s] the host refused the join: %s%s", cfg_.name.c_str(), hex(m).c_str(),
             refused_busy() ? " (its game is busy, or the session id is not its match)" : "");
        state_ = State::Gone;
      }
      break;
    case kCreatePromote: {  // call, obj, master, flag, data
      uint16_t call = rd16(m, 1);
      uint32_t obj = rd32(m, 3), master = rd32(m, 7);
      if (obj == my_station_) {
        std::vector<uint8_t> f{kFetch};
        put16(f, call_id_++);
        put32(f, host_station_);
        put32(f, my_station_);
        out.push_back(f);
        out.push_back(update(my_station_, 1, station_ds1(0)));
      }
      outcome_ok(out, call);
      std::vector<uint8_t> mg{kMigration};
      put16(mg, call);
      put32(mg, master);
      put32(mg, obj);
      put32(mg, obj == my_station_ ? obj : my_station_);
      auto e = unhex("0300000000");
      mg.insert(mg.end(), e.begin(), e.end());
      out.push_back(mg);
      break;
    }
    case kMigration: {  // call, from, obj, to, list
      uint16_t call = rd16(m, 1);
      uint32_t from = rd32(m, 3), obj = rd32(m, 7), to = rd32(m, 11);
      if (from == my_station_) {  // the host confirming ours: say it once more, then it is the host's
        auto mine = my_migrations_.find(call);
        if (mine != my_migrations_.end()) {
          out.push_back(mine->second);
          my_migrations_.erase(mine);
          migrations_back_++;
        }
        break;
      }
      migrations_in_++;
      outcome_ok(out, call);
      if (to != my_station_) {
        // Between two others. The host answers every echo with another one, so say each one once: a match with the
        // Deck went round 687,000 times in 8 minutes. Two of one object can be under way at the same time, and
        // answering those in turn without end froze the host's game.
        uint64_t key = uint64_t(from) << 32 | call;
        auto& seen = others_moves_[obj];
        if (std::find(seen.begin(), seen.end(), key) != seen.end()) break;
        seen.push_back(key);
        if (seen.size() > 16) seen.pop_front();
        handed_.erase(obj);
      }
      out.push_back(m);
      bool ours = obj == my_station_ || obj == nsm_ || obj == chatter_ || obj == player_ || obj == sound_;
      // Civilians we don't move ourselves: back to the host, once this handover is complete.
      if (to == my_station_ && !ours && cfg_.give_back_npcs && host_station_ && m.size() > 15) {
        Handover& h = handed_[obj];
        if (h.call != call || h.count != m[15]) {
          h = {call, m[15], now_ + 1000, now_, 0, true};
          // The Deck kept the crowd's own objects for minutes and hardly said a word about them. Given back at once they
          // come again 4 s later, for ever: 2000 handovers a minute with 7 bots, and a game that lags.
          if (obj >> 22 == kClsCrowd) h.due = 0;
        } else if (h.due && !h.step) {  // complete; later ones are only the host's late echo
          h.step = now_;
          h.due = now_ + (obj >> 22 == kClsNpc ? kKeepCivilianMs : 50);
        }
      }
      break;
    }
    case kCreateDuplica: {
      uint32_t obj = rd32(m, 1), cls = obj >> 22;
      if (cls == kClsMatch && m.size() > 13) read_mode({m.begin() + 13, m.end()});
      if (cls == kClsNpc) {
        if (m.size() > 16 && m[10] == 1) crowd_.on_place(obj, &m[11], m.size() - 11, now_, true);
      } else if (cls == kClsIdGen) {
        auto c = rmc_call(0x800, obj, 4, {0x00, 0x01, 0x00, 0x00});
        idgen_calls_[rd16(c, 1)] = obj;
        idgen_asked_++;
        out.push_back(c);
      } else if (cls == kClsClock) {
        session_clock_ = obj;
      } else if (cls == kClsGameInfo) {
        game_info_ = obj;
        if (state_ == State::Live) state_at_ = now_;  // the next match's lobby: the same pauses as after joining
        // Joining a running match: the characters in use are part of the create.
        if (read_skins_used({m.begin() + 5, m.end()}, skins_used_)) on_skins_used(out);
        if (read_teams({m.begin() + 5, m.end()}, teams_)) on_teams();
      } else if (cls == kClsCloud) {
        Cloud c;
        if (m.size() > 10 && read_cloud({m.begin() + 10, m.end()}, &c)) on_cloud(obj, c);
      } else if (cls == kClsArtifact) {
        Artifact a;
        if (m.size() > 13 && read_artifact_create({m.begin() + 13, m.end()}, &a)) on_artifact(obj, a);
      } else if (cls == kClsBreaker) {
        if (uint32_t id = created_breaker(m)) breakers_[obj] = id, nav_saw_breaker(id);
      } else if (cls == kClsChest) {
        Chest c;
        if (m.size() > 13 && read_chest_create({m.begin() + 13, m.end()}, &c)) chests_[obj] = c;
        else LOGW("[bot %s] can't read a chest: %s", cfg_.name.c_str(), hex(m).c_str());
      } else if (cls == kClsSpawn) {
        spawn_mgr_ = obj;
      } else if (cls == kClsAbilities) {
        ability_mgr_ = obj;
      } else if (cls == kClsNsm && rd32(m, 5) == host_station_) {
        host_nsm_ = obj;
      } else if (cls == kClsPlayer && rd32(m, 5) == host_station_ && !host_player_) {
        host_player_ = obj;
        if (rematch_) {  // its new player: ours next, as when we joined
          rematch_ = 0;
          phase_ = 3;
          phase_at_ = now_ + 100;
        }
      }
      break;
    }
    case kRmcResponse: {
      auto it = idgen_calls_.find(rd16(m, 1));
      if (it != idgen_calls_.end()) {
        if (m.size() >= 11) id_start_[it->second & 0x3fffff] = rd32(m, m.size() - 8);
        idgen_answered_++;
        idgen_calls_.erase(it);
      }
      break;
    }
    case kRmcCall: {
      rmc_in_++;
      uint32_t target = rd32(m, 11);
      uint16_t method = rd16(m, 15);
      std::vector<uint8_t> args(m.size() > 17 ? m.begin() + 17 : m.end(), m.end());
      if (method == 27) {
        down_until_[target] = now_ + 4000;  // S2C_PostRespawn: back, leave it a moment
        hidden_.erase(target);
        if (chaser_ && target == chaser_) end_chase("the chaser is somewhere else now");  // killed, or teleported
      }
      if (method == 21 && target != player_) on_hide_move(target, args);
      if (method == 21 && args.size() == 24 && args[12] == 0x0a && args[13] == 3 && args[14] == 7) use_lift(rd32(args, 20), now_);
      if (learn_climbs_ && on_nav_ && target != player_ && target >> 22 == kClsPlayer) {
        // A hit on the way, or S2C_GettingIrrelevant: from then on only positions come, no moves.
        if (method == 40 || method == 24) watches_[target].forget();
        else watches_[target].on_message(now_, method, args);
      }
      if (method == 30 && target == player_ && args.size() >= 16) {
        float seconds;
        std::memcpy(&seconds, &args[4], 4);
        on_knives(rd32(args, 12), seconds);
      }
      if (method == kOnTrigger && target >> 22 == kClsBreaker) on_trigger(target, rd32(m, 7), args);
      if ((method == 87 || method == 88) && target >> 22 == kClsGameInfo) {
        // Only sent in modes with sides. Those of Corruption change all the time and nobody picks one.
        if (mode() == kModeCorruption) corruption_ = true;
        else team_mode_ = true;
        Team side;
        // Between rounds the list of the corrupted is the next round's; in one it may be older than our own fall. Before
        // the first round it can hold everybody.
        if (corruption_ && !infection_.told && method == 87 && player_ && spawned_ && read_side(args, &side) && side.id == 0 && !side.players.empty()) {
          bool ours = std::find(side.players.begin(), side.players.end(), player_) != side.players.end();
          if (ours || break_) corrupt(ours, out);
        }
      }
      // S2M_SetInfected, S2M_SetInfectedAtRoundStart: the host picks between two rounds who is corrupted in the next one.
      if ((method == 56 || method == 57) && player_ && target == player_ && (method == 57 || !args.empty())) {
        corruption_ = infection_.told = true;
        if (method == 57) infection_.first = true;
        corrupt(method == 57 || args[0], out);
      }
      if (method == 124 && target == spawn_mgr_ && respawn_asked_) {
        tell_respawned(args);
      } else if (method == 124 && target == spawn_mgr_ && spawn_asked_ && !spawn_told_) {
        tell_spawned(args);  // AnswerSpawnPointToDuplica
      } else if (method == 40 && args.size() > 18 && args[18] == kHitFinish) {
        // Somebody's ground finish. The body stays as it is, also when it is ours.
        if (player_ && rd32(args, 0) == player_) finished(target, args);
        fallen_.erase(rd32(args, 0));
      } else if (method == 40 && args.size() >= 4 && player_ && rd32(args, 0) == player_) {
        // M2All_WantsKill naming our player. Poisoned: we go on until the host says that it works.
        if (hit_delay(args) > 0) {
          bool poison = args.size() > 18 && args[18] == 0x26;  // else an aimed shot
          if (poison) drops_at_ = now_ + uint64_t(hit_delay(args) * 1000);
          LOGI("[bot %s] %s by %08x, %.1f s left", cfg_.name.c_str(), poison ? "poisoned" : "aimed at", target, double(hit_delay(args)));
        } else if (hit_open_ && target == hit_victim_ && now_ - hit_at_ < 1500) {
          // Our victim fought back in the same moment: a contested kill. The game plays that as one scene, so we go on
          // with ours until the host says whose hit counts. Its verdict on this one comes with the one on ours.
          LOGI("[bot %s] %08x contests our %s", cfg_.name.c_str(), target, hit_stun_ ? "stun" : "kill");
        } else {
          on_hit(target, args);
        }
      } else if (method == 90 && args.size() >= 13 && player_) {
        // M2A_DispatchConflictResolution, the host's verdict: {u32 attacker, u32 victim, f32 time, then
        // WantsKill's args after the victim, u8 verdict}. Tells us about a hit whose WantsKill never reached
        // us (another player's), that a hit didn't count, and that our chaser is out of the chase.
        uint32_t attacker = rd32(args, 0), victim = rd32(args, 4);
        bool counts = hit_counts(args);
        std::vector<uint8_t> hit(args.begin() + 4, args.begin() + 8);
        hit.insert(hit.end(), args.begin() + 12, args.end() - 1);
        if (hit.size() > 18 && hit[18] == kHitFinish) {  // of a body: nothing changes for anybody
          if (attacker == player_)
            LOGI("[bot %s] our ground finish of %08x %s", cfg_.name.c_str(), victim, counts ? "counts" : "was called off by the host");
          break;
        }
        if (counts && !is_stun(hit)) fallen_[victim] = {body_after(hit), attacker, now_, 0, false};
        if (counts && is_stun(hit)) stunned_[victim] = {now_, false};
        else if (counts) stunned_.erase(victim);
        if (counts) hidden_.erase(victim), vips_.erase(victim);
        if (counts && my_decoy_ && victim == my_decoy_)
          for (auto& a : abilities_)
            if (a.info && a.info->id == kAbilityDecoy && a.off_at) a.off_at = now_, my_decoy_ = 0;
        if (counts && my_guard_ && attacker == my_guard_)  // it has done its work, and goes 1.9 s later
          for (auto& a : abilities_)
            if (a.info && a.info->id == kAbilityBodyguard && a.off_at) a.off_at = std::min(a.off_at, now_ + 1900), my_guard_ = 0;
        if (counts) down_until_[victim] = now_ + (is_stun(hit) ? 9000 : 15000);
        if (attacker == player_ && victim == hit_victim_) {
          hit_open_ = false;
          LOGI("[bot %s] our %s of %08x %s", cfg_.name.c_str(), hit_stun_ ? "stun" : "kill", victim,
               counts ? "counts" : "was called off by the host");
          const bool somebody = victim >> 22 == kClsPlayer || escort_;  // not a civilian or a decoy
          if (counts && somebody) streak(hit_stun_ ? Streaks::Stun : Streaks::Kill);
          else if (!hit_stun_ && !dead_ && !stun_step_) streak(Streaks::Fail);
          if (!counts) {
            stun_told_ = true;
            if (busy_hitting(now_)) hit_motion_.end_ms = uint32_t(now_ - hit_at_);  // stops where it is
          }
        }
        if (victim == player_) {
          drops_at_ = 0;
          if (counts) counted_ = {attacker, hit, now_}, refused_ = 0;
          if (counts) on_hit(attacker, hit);
          else undo_hit(attacker, hit, out);
        } else if (victim == chaser_ && counts) {
          end_chase("the chaser was hit");
        }
      } else if (method == 96 && args.size() >= 12 && args[11]) {
        // M2A_DispatchInteractionStateUpdate {u32 who, u32 whom, u16 2, u8 kind 0, u8 state}: the host lets a stunned
        // player's teammate pull them up (1), and says when it is done (3), 1.25 s later.
        uint32_t helper = rd32(args, 0), helped = rd32(args, 4);
        stunned_.erase(helped);
        if (auto d = down_until_.find(helped); d != down_until_.end()) d->second = now_ + 2500;
        if (helped == player_ && stun_step_) {
          if (!up_at_) LOGI("[bot %s] %08x helps us up", cfg_.name.c_str(), helper);
          up_at_ = args[11] == 3 ? now_ : now_ + kReviveMs + 200;
        }
      } else if (method == 109 && escort_ && args.size() >= 4) {
        vips_.erase(rd32(args, 0));  // UnsetVIP: dead, or the round is over
      } else if (method == 73 && args.size() >= 8 && player_ && rd32(args, 4) == player_) {
        // U2A_NotifyChase {u32 chaser, u32 prey}. The prey decides when a chase is over: until it says
        // so (U2A_NotifyEscape) the chaser's game stays in the chase.
        if (spawned_ && !dead_ && !stun_step_) {
          chaser_ = rd32(args, 0);
          seen_at_ = now_;
          route_.clear();
          route_i_ = 0;
          goal_at_ = 0;
          LOGI("[bot %s] chased by %08x: running away", cfg_.name.c_str(), chaser_);
        }
      } else if (method == 71 && args.size() >= 8 && chaser_ && rd32(args, 0) == chaser_ && rd32(args, 4) == player_) {
        end_chase("the chaser gave up");
      } else if (method == 71 && args.size() >= 8 && rd32(args, 0) == player_ && player_ && spawned_ && !dead_) {
        streak(Streaks::Fail);  // our target got away
      } else if (method == 26 && target == player_ && player_ && placed_ && !dead_ && now_ - resynced_at_ > 2000) {
        // C2S_NeedsResynchro: the host lost track of our state (a transition out of order). Announce
        // our body afresh: S2C_GettingIrrelevant, then S2C_GettingRelevant (walking, at our spot).
        resynced_at_ = now_;
        LOGW("[bot %s] the host asked for our state again (stunned: %d)", cfg_.name.c_str(), stun_step_ != 0);
        if (!stun_step_) {
          out.push_back(rmc_call(0x807, player_, 24, {}));
          out.push_back(rmc_call(0x807, player_, 25, getting_relevant_args(body_.x, body_.y, body_.z, transitions_, transitions_ ? transition_at_ : -1.0f)));
        }
      } else if (method == 18 && target == player_ && player_ && rd32(m, 7) != host_station_) {
        // The same from another player.
        std::vector<uint8_t> state{1};
        put32(state, my_station_ & 0x3fffff);
        // Its player has another number in every match.
        uint32_t theirs = kClsPlayer << 22 | ((rd32(m, 7) & 0xffff) - 1) << 8 | 1;
        for (auto& [obj, o] : others_)
          if (obj >> 8 == theirs >> 8) theirs = obj;
        out.push_back(rmc_call(0x587, theirs, 18, state));
      } else if (method == 18 && target == player_ && player_ && host_player_) {
        // C2S_SetSpawnState {u8 1, u32 sender's station index} from the host: answer with ours.
        std::vector<uint8_t> state{1};
        put32(state, my_station_ & 0x3fffff);
        out.push_back(rmc_call(0x587, host_player_, 18, state));
        if (!spawned_) {
          LOGI("[bot %s] SPAWNED (spawn state set)", cfg_.name.c_str());
          const uint32_t m = mode();
          assassinate_ = m == kModeAssassinate, escort_ = m == kModeEscort;
          check_area();
          if (assassinate_) LOGI("[bot %s] Assassinate: has to find its targets itself", cfg_.name.c_str());
          spawned_at_ = now_;
        }
        spawned_ = true;
      } else if (!expected_call(method) && unhandled_.insert(method).second) {
        // Seen for the first time and nothing here acts on it: say so once, so gaps show up in the log.
        LOGW("[bot %s] no answer built for game message %u (%s) on %08x: %s", cfg_.name.c_str(), method,
             game_message_name(method), target, hex(args).substr(0, 128).c_str());
      }
      break;
    }
    case kUpdate:
      if (rd32(m, 1) >> 22 == kClsNpc) {
        if (m.size() > 11 && m[5] == 1) crowd_.on_place(rd32(m, 1), &m[6], m.size() - 6, now_, false);
        if (uint32_t g; m.size() > 11 && m[5] == 2 && read_npc_group(&m[6], m.size() - 6, &g)) crowd_.on_group(rd32(m, 1), g);
        break;
      }
      if (rd32(m, 1) >> 22 == kClsArtifact) {
        Artifact a;
        if (m.size() > 6 && m[5] == 2 && read_artifact({m.begin() + 6, m.end()}, &a)) on_artifact(rd32(m, 1), a);
        break;
      }
      if (auto c = chests_.find(rd32(m, 1)); c != chests_.end()) {
        if (m.size() > 6 && m[5] == 2 && !read_chest({m.begin() + 6, m.end()}, &c->second))
          LOGW("[bot %s] can't read a chest's news: %s", cfg_.name.c_str(), hex(m).c_str());
        break;
      }
      // The host player's m_MainTargetData (ds2 member 13, alone in the update: 8e + u32 + 00).
      if (rd32(m, 1) == host_player_ && host_player_ && m.size() >= 11 && m[5] == 2 && m[6] == 0x8e) {
        host_target_ = rd32(m, 7);
        target_check_at_ = now_ + 1000;
      }
      if (rd32(m, 1) == host_player_ && host_player_ && m.size() > 6 && m[5] == 2) {
        std::vector<uint8_t> d(m.begin() + 6, m.end());
        read_blend(d, &host_blended_);
        read_bit_field(d, &host_bits_);
      }
      if (rd32(m, 1) >> 22 == kClsPlayer && rd32(m, 1) != host_player_ && rd32(m, 1) != player_ && m.size() > 6)
        on_player_update(rd32(m, 1), m[5], {m.begin() + 6, m.end()});
      if (rd32(m, 1) >> 22 == kClsNsm && rd32(m, 1) != nsm_ && m.size() == 8 && m[5] == 2 && !m[7] &&
          (!host_nsm_ || rd32(m, 1) == host_nsm_))
        on_host_member(m[6]);
      if (rd32(m, 1) == host_player_ && host_player_ && m.size() > 6 && m[5] == 2 && m[6] == 0x89) host_spawned_ = true;
      // The map vote after a match (3 bytes; the same member is longer when a cloud hits somebody): we vote as the host does.
      if (rd32(m, 1) == host_player_ && host_player_ && player_ && m.size() == 9 && m[5] == 2 && m[6] == 0x86) {
        later_.push_back({now_ + 300 + 200 * (cfg_.slot % 8), update(player_, 2, {m[6], m[7], m[8]})});
        if (m[7] || m[8]) LOGI("[bot %s] votes for the same map as the host", cfg_.name.c_str());
      }
      if (rd32(m, 1) == game_info_ && game_info_ && m.size() > 6 && m[5] == 2) {
        std::vector<uint8_t> d(m.begin() + 6, m.end());
        if (int phase = read_game_phase(d); phase && phase != game_phase_) game_phase_ = phase, game_phase_at_ = now_;
        if (game_phase_ == 6) break_ = true;  // the match is over: stand still
        if (d[0] == 0x89 && read_teams(d, teams_)) on_teams();
        Prize prize;
        if (read_prize(d, &prize)) on_prize(prize);
        // Teams swap sides after a round. b0 1b starts the first one.
        // The host also changes the time a round ends while it runs (sudden death, new rules): nothing starts then.
        if (int64_t start = read_round_start(d); (team_mode_ || corruption_) && ((start >= 0 && (start == 0 || break_)) || (d[0] == 0xb0 && d.size() > 1 && d[1] == 0x1b))) {
          break_ = start == 0;
          infection_.round_at = break_ ? 0 : now_;
          if (!break_) infection_.from = infection_.to = 0;
          clean_points_at_ = break_ ? 0 : now_ + (start < 0 ? 8300 : 5000);
          round_at_ = break_ || (corruption_ && start < 0) ? 0 : now_ + 90;  // Corruption's first round has no second spawn
          LOGI("[bot %s] %s", cfg_.name.c_str(), break_ ? "the round is over" : "a round starts");
        }
      }
      if (rd32(m, 1) >> 22 == kClsAbilities && m.size() > 6 && m[5] == 2) {
        ability_mgr_ = rd32(m, 1);
        on_active_abilities({m.begin() + 6, m.end()});
      }
      if (rd32(m, 1) >> 22 == kClsMatch && m.size() > 6 && m[5] == 2) read_mode({m.begin() + 6, m.end()});
      // m_SkinUsed (ds2 member 2, alone in the update): sent after every pick and when a player leaves.
      if (rd32(m, 1) == game_info_ && game_info_ && m.size() > 6 && m[5] == 2 && m[6] == 0x88) {
        if (read_skins_used({m.begin() + 6, m.end()}, skins_used_)) on_skins_used(out);
        else LOGW("[bot %s] could not read the characters in use: %s", cfg_.name.c_str(), hex(m).c_str());
      }
      // NetGameInfo m_Contracts (ds2 member 0) changed: take our target from it a moment later.
      if (rd32(m, 1) == game_info_ && game_info_ && m.size() > 6 && m[5] == 2 && (m[6] & 0xc0) == 0xc0) {
        std::vector<uint8_t> d(m.begin() + 6, m.end());
        auto cs = read_contracts(d);
        if (cs.ok) {
          contracts_ok_ = true;
          contracts_ = cs.list;
          // While a round runs only the corrupted hunt, and only the clean are hunted.
          if (corruption_ && !break_ && spawned_ && !dead_) {
            bool hunts = false, hunted = false;
            for (auto& c : contracts_) hunts |= c.first == player_, hunted |= c.second == player_;
            if (hunts != hunted && (hunts || !infection_.told)) corrupt(hunts, out);
            if ((hunts || hunted) && !infection_.round_at) infection_.round_at = now_;  // joined while it runs
          }
          if (escort_)
            for (auto& v : cs.vips) {
              bool ours = v.first != player_ && !same_team(v.first, player_);
              if (!vips_.count(v.second))
                LOGI("[bot %s] VIP %08x is %s", cfg_.name.c_str(), v.second, ours ? "ours to guard" : "theirs");
              contracts_.push_back(v), vips_[v.second] = ours;
            }
          if (cs.prize && cs.prize != prize_.id) {
            prize_ = {}, prize_.id = cs.prize, prize_placed_ = false;
            for (auto& p : nav_map().marks("steal"))
              if (p.id == cs.prize) prize_placed_ = true, prize_.at[0] = p.x, prize_.at[1] = p.y, prize_.at[2] = p.z;
            LOGI("[bot %s] everybody is after artifact %08x, %s", cfg_.name.c_str(), prize_.id, prize_placed_ ? "the map says where" : "place unknown");
          }
          learn_sides();
          for (auto& l : cs.limited) {
            auto f = fallen_.find(l.target);
            if (l.hunter == player_ && f != fallen_.end() && now_ - f->second.at < 7000)
              f->second.until = now_ + uint64_t(std::max(0.0f, std::min(l.seconds, 7.0f)) * 1000);
          }
          pick_target(now_);
          std::string s;
          for (auto& e : cs.list) {
            char b[32];
            std::snprintf(b, sizeof b, " %08x->%08x", e.first, e.second);
            s += b;
          }
          if (cfg_.slot == 0 || cs.guessed)
            LOGI("[bot %s] contracts%s:%s (raw %s)", cfg_.name.c_str(), cs.guessed ? " (guessed)" : "",
                 s.empty() ? " none" : s.c_str(), hex(d).c_str());
        } else {
          LOGW("[bot %s] could not read the contract list: %s", cfg_.name.c_str(), hex(d).c_str());
        }
        target_check_at_ = now_ + 1000;
      }
      if (rd32(m, 1) == host_player_ && host_player_ && m.size() > 6 && m[5] == 1) {
        host_ds1_.assign(m.begin() + 6, m.end());
        auto p = read_player_ds1(host_ds1_);
        if (p.has_pos && (p.x != 0 || p.y != 0 || p.t != 0)) {
          float dx = p.x - host_pos_.x, dy = p.y - host_pos_.y, d = std::hypot(dx, dy);
          if (d > 0.05f && d < 3) host_fx_ = dx / d, host_fy_ = dy / d;
          host_pos_ = p;
          host_pos_at_ = now_;
          // Which map are we on? A bot that began on the wrong one gets a new place on the right one.
          if (now_ - nav_checked_at_ > 1000) {
            nav_checked_at_ = now_;
            bool fits = nav_select(p.x, p.y, p.z, now_), moved = on_nav_ && nav_change_ != nav_changes();
            if (moved) leave_map();
            bool first = fits && !on_nav_;
            if (fits || moved) on_nav_ = fits, nav_change_ = nav_changes();
            if (first) LOGI("[bot %s] this map has a navmesh: walking my own routes", cfg_.name.c_str());
          }
          // Session clock: the host's stamps arrive with jitter, so follow them smoothly.
          double off = double(p.t) - double(now_) / 1000.0;
          if (!clock_set_ || std::fabs(off - clock_off_) > 1.0) clock_off_ = off;
          else clock_off_ += (off - clock_off_) * 0.1;
          clock_set_ = true;
          trail_.add(p.x, p.y, p.z);
          watch_climb(host_player_, p.x, p.y, p.z);
        }
      }
      break;
    case kDelete: {
      if (m.size() >= 5) handed_.erase(rd32(m, 1)), breakers_.erase(rd32(m, 1)), crowd_.on_gone(rd32(m, 1)), vips_.erase(rd32(m, 1));
      if (m.size() >= 5)
        if (auto c = clouds_.find(rd32(m, 1)); c != clouds_.end() && c->second.cloud.kind == kTripwireCloud) clouds_.erase(c);
      uint32_t obj = rd32(m, 1);
      others_.erase(obj);
      artifacts_.erase(obj);
      chests_.erase(obj);
      if (obj && obj == my_station_) {
        LOGW("[bot %s] the host removed our station (kicked?)", cfg_.name.c_str());
        state_ = State::Gone;
      } else if (obj && obj == host_station_) {
        LOGI("[bot %s] the host left the match", cfg_.name.c_str());
        state_ = State::Gone;
      } else if (obj && obj == chaser_) {
        end_chase("the chaser left");
      }
      break;
    }
    default:
      break;
  }
}

// A hit on our player: {u32 victim, u16 length, f32 hit time, ...}. A pursuer stunned by its target
// gets the same message with bit 08 set in args[23] (capture 2: stun 98, kills 90); no death then.
void Peer::on_hit(uint32_t attacker, const std::vector<uint8_t>& args) {
  if (!spawned_ || dead_) return;
  float at = 0;
  if (args.size() >= 10) {
    std::memcpy(&at, &args[6], 4);
    // WantsKill and the host's verdict name the same hit. Two players can hit us in the very same moment, and our own
    // attack can carry that time too, so the attacker counts as well.
    if (hit_seen_ && at == hurt_time_ && attacker == hurt_by_) return;
  }
  // The attacker's game says which it was (is_stun). The contract list only decides without that: it can
  // be out of date, and a kill taken for a stun leaves the body standing where the others saw it die.
  bool we_hunt = false, it_hunts = false;
  for (auto& e : contracts_) {
    if (e.first == player_ && e.second == attacker) we_hunt = true;
    if (e.first == attacker && e.second == player_) it_hunts = true;
  }
  uint8_t flag = args.size() > 23 ? args[23] : 0;
  bool stun = args.size() > 23 ? is_stun(args) : we_hunt && !it_hunts;
  LOGI("[bot %s] hit by %08x: flag %02x, we hunt it %d, it hunts us %d", cfg_.name.c_str(), attacker, flag, we_hunt,
       it_hunts);
  hit_time_ = hurt_time_ = at;
  hurt_by_ = attacker;
  hit_seen_ = true;
  hide_step_ = 0;
  checking_ = tucked_ = pushed_ = false;
  dazed_until_ = dazzled_until_ = drops_at_ = 0;
  end_chase(stun ? "stunned" : "killed");
  streak(stun ? Streaks::Fail : Streaks::Death);
  if (stun) {
    stunned_at_ = now_;
    stun_step_ = 1;
    up_at_ = 0;
    escape_sent_ = false;
    stunner_ = attacker;
    LOGI("[bot %s] stunned (by %08x)", cfg_.name.c_str(), attacker);
  } else {
    dead_ = true;
    uint32_t theirs = 0;
    if (carrying() && artifact(false, &theirs)) {
      // Shot or poisoned it falls to the ground here, else it goes home.
      const float here[3] = {body_.x, body_.y, body_.z};
      bool far = args.size() > 18 && (args[18] == 0x25 || args[18] == 0x26);
      send_msgs({far ? rmc_call(0x587, theirs, 157, artifact_drop_args(player_, here)) : rmc_call(0x587, theirs, 158, {})});
    }
    stun_step_ = 0;
    post_respawn_step_ = 0;
    transitions_ = 0;
    died_at_ = now_;
    death_step_ = 0;
    killer_ = attacker;
    LOGI("[bot %s] killed (by %08x)", cfg_.name.c_str(), attacker);
  }
}

// Somebody's ground finish of our body. The body stays as it is, but this was the last hit on it now: other games drop
// all moves (S2C_Transition, S2C_TransitionToLedgeClimb) that name an older one, so climbs and lifts would look frozen.
void Peer::finished(uint32_t by, const std::vector<uint8_t>& args) {
  float at = 0;
  if (args.size() < 10) return;
  std::memcpy(&at, &args[6], 4);
  LOGI("[bot %s] our body was finished by %08x", cfg_.name.c_str(), by);
  if (at > hit_time_) hit_time_ = at;
}

// The host refused a hit we already acted on (it lost to another one, or came too late): stand up again.
void Peer::undo_hit(uint32_t attacker, const std::vector<uint8_t>& args, std::vector<std::vector<uint8_t>>& out) {
  float at = 0;
  if (args.size() < 10) return;
  std::memcpy(&at, &args[6], 4);
  if (!hit_seen_ || at != hurt_time_ || attacker != hurt_by_ || (!dead_ && !stun_step_) || respawn_asked_) return;
  if (counted_.by && (counted_.by != attacker || std::memcmp(&counted_.args[6], &at, 4))) {
    // Somebody else's hit counts instead (live: two bots killed one at the same moment, it stood up again and was dead only
    // for the host, so nobody could kill or stun it any more).
    LOGI("[bot %s] the hit by %08x didn't count, but the one by %08x did", cfg_.name.c_str(), attacker, counted_.by);
    if (streaks_ && streaks_->lost) streaks_->lost--;
    dead_ = false;
    stun_step_ = 0;
    const Counted c = counted_;
    on_hit(c.by, c.args);
    if (dead_) died_at_ = c.at;
    else stunned_at_ = c.at;
    return;
  }
  if (++refused_ >= 3) {
    // For the host we are dead or down already, else one of these would have counted: die, and ask for a new start.
    LOGW("[bot %s] the host refused %d hits on us in a row: it must have us dead, so we respawn", cfg_.name.c_str(), refused_);
    refused_ = 0;
    if (!dead_) dead_ = true, stun_step_ = 0, post_respawn_step_ = 0, transitions_ = 0, died_at_ = now_, death_step_ = 0, killer_ = attacker;
    return;
  }
  LOGW("[bot %s] the host says the hit by %08x didn't count: standing up again", cfg_.name.c_str(), attacker);
  if (streaks_ && streaks_->lost) streaks_->lost--;
  dead_ = false;
  stun_step_ = 0;
  transitions_ = 0;
  bits_ = 0;
  out.push_back(rmc_call(0x3007, player_, 41, unhex("010000")));
  out.push_back(update(player_, 2, bit_field_update(0)));
  if (placed_) {
    out.push_back(rmc_call(0x807, player_, 24, {}));
    out.push_back(rmc_call(0x807, player_, 25, getting_relevant_args(body_.x, body_.y, body_.z, 0, -1.0f)));
  }
}

void Peer::end_chase(const char* why) {
  if (!chaser_) return;
  LOGI("[bot %s] chase over: %s", cfg_.name.c_str(), why);
  chaser_ = 0;
  hiding_ = false;
  route_.clear();
  route_i_ = 0;
  goal_at_ = 0;
}

// Prey side of a chase. The game ends it once the chaser has had no sight of the prey for a while.
// We have no walls, only the navmesh: "seen" is within 8 m, or within 25 m with clear ground between.
void Peer::chase_timer(uint64_t now) {
  if (!chaser_ || dead_) return;
  float q[3];
  if (player_pos(chaser_, q)) {
    float me[3] = {body_.x, body_.y, body_.z};
    float d = std::hypot(q[0] - me[0], q[1] - me[1]);
    if (!tucked_ && (d < 8 || (d < 25 && (!on_nav_ || nav_walkable(nav_map().graph(), me, q))))) seen_at_ = now;
  }
  if (now - seen_at_ < kEscapeMs || !game_info_) return;
  send_msgs({rmc_call(0x3007, game_info_, 71, escape_args(chaser_, player_, 6, 2, session_time(now), 1))});
  end_chase("escaped");
}

// m_BitField (ds2 member 2), measured against the speed in capture 2: 04 running, 80 ran in the last
// 3 s, 40 stunned, 02 being chased (01, chasing, is the attacker's side).
// A player who walks or stands within a metre of a group of civilians is blended with it, and one in a hiding spot is as well.
// The other games go by what its own game says.
void Peer::blend_tick(uint64_t now) {
  if (dead_ || !spawned_ || ready_sent_ < 2 || now - blend_at_ < 400) return;
  blend_at_ = now;
  const bool calm = placed_ && !stun_step_ && !running_ && !chaser_ && body_.speed < 0.6f * kRunSpeed;
  const uint32_t group = calm && !tucked_ ? crowd_.group_at(body_.x, body_.y, blend_group_ ? 1.8f : 1.3f, now) : 0;
  const bool in = group || (tucked_ && placed_ && body_.speed < 0.1f);
  if (group == blend_group_ && in == blended_) return;
  blend_group_ = group, blended_ = in;
  send_msgs({update(player_, 2, blend_update(group, in))});
}

void Peer::bit_field(uint64_t now) {
  if (dead_ || !spawned_ || ready_sent_ < 2) return;  // those states send their own
  bool run = placed_ && !stun_step_ && body_.speed >= 0.7f * kRunSpeed;
  if (run) ran_at_ = now;
  uint8_t b = 0;
  if (run) b |= 0x04;
  if (ran_at_ && now - ran_at_ < 3000) b |= 0x80;
  if (stun_step_ && now - stunned_at_ >= 500) b = 0x40;
  if (chaser_) b |= 0x02;
  if (b == bits_) return;
  bits_ = b;
  send_msgs({update(player_, 2, bit_field_update(b))});
}

// The session member's profile, which the other games' player lists and pause menus show: {u32 pid, u32
// Templar card, u32 emblem pattern, colour, symbol, colour, u32 0, u32 XP, statistics}, and the level as
// a u32 six bytes before the name. The templates hold the recorded player's.
bool fill_member(std::vector<uint8_t>& blob, const PeerConfig& c, bool profile, bool level) {
  auto find = [&](const std::vector<uint8_t>& v) {
    auto bits = to_bits(blob), pat = to_bits(v);
    auto it = std::search(bits.begin(), bits.end(), pat.begin(), pat.end());
    return it == bits.end() ? std::string::npos : size_t(it - bits.begin());
  };
  auto put = [&](size_t at, uint32_t v) {
    for (int i = 0; i < 4; i++) set_bits(blob, at + 8 * i, 8, (v >> (8 * i)) & 0xff);
  };
  if (profile) {
    std::vector<uint8_t> was;
    put32(was, kTplPid);
    put32(was, kTplCard);
    size_t at = find(was);
    if (at == std::string::npos) return false;
    put(at, c.pid);
    for (int i = 0; i < 5; i++)
      if (c.look[i]) put(at + 32 * (1 + i), c.look[i]);
    put(at + 32 * 7, c.xp);
  }
  if (level && c.level) {
    std::vector<uint8_t> was{1, 0, 0, 0, uint8_t(std::strlen(kTplName)), 0};
    was.insert(was.end(), kTplName, kTplName + std::strlen(kTplName));
    size_t at = find(was);
    if (at == std::string::npos) return false;
    put(at, c.level);
  }
  return true;
}

// What the host's game says in its session member while it goes on to the next match: a1 = its objects are gone,
// a0 and a4 = further steps. Real players answered each about 0.1 s later (recorded twice).
void Peer::on_host_member(uint8_t state) {
  if (state == 0xa1 && !rematch_ && player_ && state_ == State::Live) {
    LOGI("[bot %s] on to the next match with the host", cfg_.name.c_str());
    matches_++;
    begun_again_ = 0;
    rematch_ = 1;
    rematch_at_ = now_;
    std::vector<std::vector<uint8_t>> out;
    if (spawned_) out.push_back(update(player_, 2, unhex("b0084dbff0")));
    for (auto& a : abilities_)
      if (a.cloud) {
        std::vector<uint8_t> d{kDelete};
        put32(d, a.cloud);
        out.push_back(d);
      }
    for (auto& [obj, h] : handed_)
      if (h.ours) {  // of the crowd, and ours for the moment
        std::vector<uint8_t> d{kDelete};
        put32(d, obj);
        out.push_back(d);
      }
    for (uint32_t obj : {sound_, player_}) {
      std::vector<uint8_t> d{kDelete};
      put32(d, obj);
      out.push_back(d);
    }
    out.push_back(update(nsm_, 2, {0xa1, 0x00}));
    send_msgs(out);
    later_.clear();
    later_.push_back({now_ + 60, update(nsm_, 2, {0xa3, 0x00})});
    forget_match();
  } else if (rematch_ == 1 && state == 0xa0) {
    later_.push_back({now_ + 100, update(nsm_, 2, {0xa0, 0x00})});
  } else if (rematch_ == 1 && state == 0xa4) {
    rematch_ = 2;
    later_.push_back({now_ + 100, update(nsm_, 2, {0xa4, 0x00})});
  }
}

// Everything that belongs to the match that ended; the connection, the clock and what the bot learned stay.
// The navmesh we walked on was not this match's: nothing planned on it may go on.
void Peer::leave_map() {
  placed_ = false;
  route_.clear(), route_jump_.clear(), route_i_ = 0, goal_at_ = 0;
  watches_.clear(), climb_next_.reset(), climbing_.reset(), leaping_ = false;
  hiding_ = tucked_ = pushed_ = checking_ = false, hide_step_ = 0;
  passing_ = passed_ = 0;
}

void Peer::forget_match() {
  nav_new_match();
  map_new_ = true, map_wait_ = 0;
  // Object ids aren't used twice: real games went from ..01 to ..0a, then ..0b.
  auto next = [](uint32_t obj) { return obj + ((obj & 0xff) == 1 ? 9 : 1); };
  player_ = next(player_), sound_ = next(sound_);
  ability_mgr_++;  // recorded: 07800001, then 07800002; the host's own messages correct it
  phase_ = 0;
  game_info_ = spawn_mgr_ = host_player_ = 0;
  game_phase_ = 0, game_phase_at_ = 0;
  team_mode_ = false, teams_.clear(), team_at_ = team_in_ = 0;
  corruption_ = corrupted_ = false, infection_ = {}, worn_ = 0, clean_points_at_ = 0, match_mode_ = 0;
  ready1_sent_ = ready4_sent_ = host_spawned_ = break_ = false;
  round_at_ = 0, round_step_ = 0;
  skin_sent_ = card_sent_ = false, skins_used_.clear();
  spawn_asked_ = spawn_told_ = spawned_ = false, spawn_at_ = spawned_at_ = 0, ready_sent_ = 0;
  host_ds1_.clear(), host_pos_ = {}, host_pos_at_ = 0, trail_ = {};
  placed_ = relevant_ = move_mode_sent_ = false, appear_at_ = 0;
  dead_ = respawn_asked_ = false, death_step_ = post_respawn_step_ = respawns_ = stun_step_ = 0;
  counted_ = {}, refused_ = 0, hurt_time_ = 0, hurt_by_ = 0;
  hit_seen_ = escape_sent_ = false, chaser_ = stunner_ = killer_ = 0, bits_ = 0;
  others_.clear(), handed_.clear(), event_.clear();
  transitions_ = 0, transition_at_ = 0;
  target_picked_at_ = target_until_ = 0;
  host_target_ = my_target_ = contract_target_ = 0, contracts_ok_ = false, contracts_.clear(), target_check_at_ = 0;
  coming_until_ = blocked_at_ = 0, chasing_ = running_ = false;
  for (auto& a : abilities_) a = {};
  streaks_.reset();
  clouds_.clear(), declined_.clear(), disguised_.clear(), closing_.clear(), decoys_.clear(), my_decoy_ = my_guard_ = 0;
  charge_at_ = 0, charge_for_ = 0;
  teleport_step_ = 0, brought_ = false, bring_until_ = 0;
  throw_at_ = 0, knife_step_ = knifed_step_ = 0, dazed_until_ = dazzled_until_ = drops_at_ = muted_until_ = 0;
  gun_step_ = 0;
  costume_at_ = 0, costume_on_ = false;
  watches_.clear(), tried_.clear(), climb_next_.reset(), climbing_.reset(), leaping_ = false;
  blend_group_ = 0, blended_ = false;
  crowd_.clear(), slow_until_ = still_since_ = 0, drifts_.clear(), above_until_ = above_next_ = 0, mingle_until_ = mingle_at_ = mingle_next_ = 0, faced_ = 0, stand_until_ = 0, wary_.clear(), burst_prey_ = 0, lurk_until_ = lurked_at_ = 0;
  stunned_.clear(), revive_ = 0, revive_until_ = up_at_ = 0, landed_ = true;
  climb_to_ = 0, climbed_at_ = climb_asked_ = 0;
  snags_.clear(), hop_.reset(), hop_air_ = hop_beam_ = false;
  breakers_.clear(), passing_ = passed_ = 0;
  hidden_.clear(), hiding_ = tucked_ = pushed_ = checking_ = false, looks_ = hide_step_ = 0;
  hit_open_ = false;
  hit_at_ = strike_at_ = poison_until_ = 0, stun_told_ = true, down_until_.clear(), fallen_.clear(), finish_ = 0, suspects_.clear(), noticed_.clear();
  host_blended_ = false, host_bits_ = 0;
  hunches_.clear(), lock_.reset(), assassinate_ = escort_ = false, stalked_ = 0, vips_.clear(), vip_ = 0, vip_seen_ = 0;
  no_compass_ = false, sought_ = 0, last_seen_at_ = 0;
  chests_.clear(), chest_ = 0, chest_idle_ = chest_told_ = 0;
  prize_ = {}, prize_placed_ = false, prize_asked_ = prize_points_at_ = 0;
  artifacts_.clear(), own_artifact_ = 0, own_sure_ = false, artifact_asked_ = artifact_idle_ = artifact_near_ = prey_seen_ = 0;
  route_.clear(), route_jump_.clear(), route_i_ = 0, goal_at_ = nav_checked_at_ = 0, on_nav_ = false;
}

void Peer::create_objects_a() {
  nsm_ = id_for(kClsNsm);
  chatter_ = id_for(kClsChatter);
  player_ = id_for(kClsPlayer);
  sound_ = id_for(kClsSound);
  std::string ph = pid_hex(cfg_.pid);
  auto nsm = unhex(kNsmCreate), info = unhex(kNsmDs2A);
  if (!fill_member(nsm, cfg_, true, true) || !fill_member(info, cfg_, true, false))
    LOGW("[bot %s] could not put its profile into the session member", cfg_.name.c_str());
  if (!splice_bit_string(nsm, kTplPidHex, ph) || !splice_bit_string(nsm, kTplName, cfg_.name))
    LOGW("[bot %s] could not put the name into the session member", cfg_.name.c_str());
  auto chatter = unhex(kChatterCreate);
  set_bits(chatter, 24 + 74, 8, (my_station_ & 0xff) - 1);
  std::vector<std::vector<uint8_t>> out;
  out.push_back(update(my_station_, 1, station_ds1(1)));
  out.push_back(update(my_station_, 4, {0x03, 0x00}));
  out.push_back(create(nsm_, nsm));
  out.push_back(create(chatter_, chatter));
  out.push_back(update(nsm_, 2, info));
  send_msgs(out);
  LOGI("[bot %s] created session member %08x, chatter %08x", cfg_.name.c_str(), nsm_, chatter_);
}

void Peer::create_objects_b() {
  auto d = unhex(kNsmDs2Name);
  fill_member(d, cfg_, false, true);
  splice_bit_string(d, kTplPidHex, pid_hex(cfg_.pid));
  splice_bit_string(d, kTplName, cfg_.name);
  send_msgs({update(nsm_, 2, d)});
}

void Peer::create_objects_c() {
  auto player = unhex(kPlayerCreate);
  if (!splice_bit_string(player, kTplName, cfg_.name) || !splice_bit_string(player, kTplPidHex, pid_hex(cfg_.pid)))
    LOGW("[bot %s] could not put the name into the player", cfg_.name.c_str());
  auto chatter = unhex(kChatterDs2);
  for (int i = 0; i < 4; i++) set_bits(chatter, 66 + 8 * i, 8, player_ >> (8 * i) & 0xff);
  std::vector<std::vector<uint8_t>> out;
  out.push_back(create(player_, player));
  out.push_back(create(sound_, unhex(kSoundCreate)));
  out.push_back(update(nsm_, 2, {0xa4, 0x00}));
  out.push_back(update(chatter_, 2, chatter));
  out.push_back(update(player_, 2, unhex(kPlayerDs2First)));
  out.push_back(update(nsm_, 2, {0xa0, 0x00}));
  send_msgs(out);
  LOGI("[bot %s] created player %08x, sound %08x", cfg_.name.c_str(), player_, sound_);
}

void Peer::on_teams() {
  team_mode_ = true;
  for (auto& t : teams_)
    if (std::find(t.players.begin(), t.players.end(), player_) != t.players.end() && player_ && !team_in_) {
      team_in_ = now_;
      LOGI("[bot %s] in team %d", cfg_.name.c_str(), t.id + 1);
    }
}

int Peer::humans_in_team() const {
  for (auto& t : teams_) {
    if (!player_ || std::find(t.players.begin(), t.players.end(), player_) == t.players.end()) continue;
    int n = 0;
    for (uint32_t p : t.players)
      n += std::none_of(all_peers().begin(), all_peers().end(), [&](const Peer* o) { return o->player_ == p; });
    return n;
  }
  return -1;
}

size_t Peer::team_size() const {
  for (auto& t : teams_)
    if (player_ && std::find(t.players.begin(), t.players.end(), player_) != t.players.end()) return t.players.size();
  return 0;
}

bool Peer::leads_team() const {
  return player_ && std::any_of(teams_.begin(), teams_.end(), [&](const Team& t) { return t.leader == player_; });
}

bool Peer::same_team(uint32_t a, uint32_t b) const {
  for (auto& t : teams_) {
    auto has = [&](uint32_t p) { return std::find(t.players.begin(), t.players.end(), p) != t.players.end(); };
    if (has(a)) return has(b);
  }
  return false;
}

const Peer::ArtifactSeen* Peer::artifact(bool own, uint32_t* obj) const {
  if (!own_artifact_ || artifacts_.size() != 2) return nullptr;
  for (auto& [id, a] : artifacts_)
    if ((id == own_artifact_) == own) {
      if (obj) *obj = id;
      return &a;
    }
  return nullptr;
}

bool Peer::carrying() const {
  auto* theirs = artifact(false);
  return theirs && player_ && theirs->state.holder == player_;
}

void Peer::on_artifact(uint32_t obj, const Artifact& a) {
  auto [it, fresh] = artifacts_.try_emplace(obj);
  Artifact old = it->second.state;
  it->second.state = a;
  if (fresh || (!a.holder && a.taken_at < 0)) std::copy(a.at, a.at + 3, it->second.home);
  if (a.scored) it->second.back_at = now_ + kArtifactScoredMs;
  if (a.dropped()) LOGI("[bot %s] artifact %08x lies on the ground", cfg_.name.c_str(), obj);
  if (a.holder && a.holder != old.holder) LOGI("[bot %s] %08x has artifact %08x", cfg_.name.c_str(), a.holder, obj);
  learn_sides();
}

// The host never says whose artifact is whose. Without the map's word: nobody can take their own; and who hunts somebody without an artifact
// is on its own side of the map.
void Peer::learn_sides() {
  if (artifacts_.size() != 2 || own_sure_ || teams_.size() < 2) return;
  uint32_t one = artifacts_.begin()->first, two = artifacts_.rbegin()->first;
  auto set = [&](uint32_t own) {
    own_artifact_ = own, own_sure_ = true;
    LOGI("[bot %s] our artifact is %08x", cfg_.name.c_str(), own);
  };
  // The map file says it, where it was imported: flag1 is the place of team 0.
  for (auto& t : teams_)
    if (std::find(t.players.begin(), t.players.end(), player_) != t.players.end())
      for (auto& m : nav_map().marks(t.id ? "flag2" : "flag1"))
        for (auto& [id, a] : artifacts_)
          if (std::hypot(m.x - a.home[0], m.y - a.home[1]) < 3) return set(id);
  for (auto& [id, a] : artifacts_)
    if (uint32_t h = a.state.holder) return set((h == player_ || same_team(h, player_)) == (id == one) ? two : one);
  for (auto& c : contracts_) {
    float p[3] = {body_.x, body_.y, body_.z};
    if (c.first != player_ && !player_pos(c.first, p)) continue;
    auto far = [&](uint32_t id) { return std::hypot(artifacts_[id].home[0] - p[0], artifacts_[id].home[1] - p[1]); };
    float a = far(one), b = far(two);
    if (std::max(a, b) < 1.5f * std::min(a, b)) continue;  // too near the middle to tell
    return set((c.first == player_ || same_team(c.first, player_)) == (a < b) ? one : two);
  }
}

void Peer::on_prize(const Prize& p) {
  bool ours = player_ && p.holder == player_, had = player_ && prize_.holder == player_;
  prize_ = p, prize_placed_ = true;
  if (!ours) {
    prize_points_at_ = 0;
    return;
  }
  if (had) return;
  LOGI("[bot %s] has the artifact", cfg_.name.c_str());
  if (!p.by_kill) send_msgs({rmc_call(0x3007, game_info_, 75, prize_taken_args(player_, session_time(now_)))});
  prize_points_ = 0, prize_points_at_ = now_ + (p.by_kill ? 3500 : 2100);
}

// Nobody to hunt or to run from, while all are after the artifact: to where it lies and takes it. False = not that mode.
bool Peer::prize_step(uint64_t now, bool* run) {
  if (!prize_.id || !prize_placed_ || prize_.holder || break_) return false;
  const float* at = prize_.at;
  float d = std::hypot(at[0] - body_.x, at[1] - body_.y);
  *run = true;
  if (d < kPrizeReach && std::fabs(at[2] - body_.z) < 2) {
    if (now - prize_asked_ >= 1000) {
      prize_asked_ = now;
      LOGI("[bot %s] picks up the artifact", cfg_.name.c_str());
      send_msgs({rmc_call(0x587, game_info_, 72, prize_take_args(prize_.id, player_, at))});
    }
    return true;
  }
  float moved = std::hypot(at[0] - goal_[0], at[1] - goal_[1]);
  if (now - goal_at_ >= 1500 && (route_i_ * 3 >= route_.size() || moved > 2)) {
    goal_at_ = now;
    if (nav_go(at)) std::copy(at, at + 3, goal_);
    // Dropped up on a roof, or the like.
    if (std::fabs(at[2] - body_.z) > 3 && route_jump_.empty()) go_climb(now, nullptr, at);
  }
  return true;
}

// Nobody to hunt or to run from: with one of our VIPs, two or three metres off and at its pace. False = none to guard.
bool Peer::escort_step(uint64_t now, bool* run, bool* still) {
  if (!escort_ || break_) return false;
  std::vector<uint32_t> ids;
  std::vector<float> metres;
  std::vector<int> mates;
  int mine = -1;
  float p[3];
  for (auto& [id, ours] : vips_) {
    if (!ours || !player_pos(id, p)) continue;
    if (id == vip_) mine = int(ids.size());
    ids.push_back(id);
    metres.push_back(std::hypot(p[0] - body_.x, p[1] - body_.y));
    int n = 0;
    for (const Peer* o : all_peers()) n += o != this && o->spawned_ && !o->dead_ && o->vip_ == id && same_team(o->player_, player_);
    mates.push_back(n);
  }
  if (ids.empty()) {
    vip_ = 0;
    return false;
  }
  uint32_t to = ids[size_t(choose_chest(metres, mates, mine))];
  if (to != vip_) {
    vip_ = to;
    goal_at_ = 0, route_.clear(), route_i_ = 0;
    LOGI("[bot %s] walks with VIP %08x", cfg_.name.c_str(), vip_);
  }
  player_pos(vip_, p);
  Passer w;
  crowd_.find(vip_, now, &w);
  float d = std::hypot(p[0] - body_.x, p[1] - body_.y), pace = std::hypot(w.vx, w.vy);
  *run = d > 12;
  bool done = route_i_ * 3 >= route_.size();
  if (done && d < 3.5f) {
    *still = true;
    return true;
  }
  // One stays right by it; the others keep an eye on it from among the people around.
  if (mates[size_t(choose_chest(metres, mates, mine))] > 0 && d < 14) {
    if (mingle(now, p[0], p[1], 10, w.vx, w.vy)) {
      *still = route_.empty();
      return true;
    }
  }
  // Behind it, a little to one side, so that nobody bumps into anybody.
  if (pace > 0.1f) {
    const float side = cfg_.slot % 2 ? 1.0f : -1.0f, dx = w.vx / pace, dy = w.vy / pace;
    p[0] += -1.8f * dx - side * dy, p[1] += -1.8f * dy + side * dx;
  }
  if (now - goal_at_ >= 1000 && (done || std::hypot(p[0] - goal_[0], p[1] - goal_[1]) > 2)) {
    goal_at_ = now;
    if (nav_go(p)) std::copy(p, p + 3, goal_);
  }
  return true;
}

// q: where the target is, changed to where we last saw it when it is out of sight. False = no idea where it is: walk about
// and look at people. It wears a character of its own, so seeing it for a moment is enough.
bool Peer::looks_for(uint32_t prey, float* q, uint64_t now) {
  constexpr uint64_t kRemembers = 15000;
  if (sought_ != prey) sought_ = prey, last_seen_at_ = 0;
  const float dx = q[0] - body_.x, dy = q[1] - body_.y, d = std::hypot(dx, dy);
  if (in_view(q) && !hidden_.count(prey) && (d < 5 || dx * body_.fx + dy * body_.fy > 0)) {
    if (!last_seen_at_) LOGI("[bot %s] sees its target %08x, %.0f m away", cfg_.name.c_str(), prey, double(d));
    last_seen_at_ = now;
    std::copy(q, q + 3, last_seen_);
    return true;
  }
  if (!last_seen_at_) return false;
  if (now - last_seen_at_ > kRemembers || std::hypot(last_seen_[0] - body_.x, last_seen_[1] - body_.y) < 2) {
    last_seen_at_ = 0;
    LOGI("[bot %s] lost its target %08x", cfg_.name.c_str(), prey);
    return false;
  }
  std::copy(last_seen_, last_seen_ + 3, q);
  return true;
}

// Beside a VIP the compass is no help: only who we see, or just saw, and who comes near it.
// Nobody knows the face of an enemy who comes for what we guard: it gives itself away by running, climbing, hanging about right
// by the goal (by_goal), or walking into us.
bool Peer::gives_away(uint32_t prey, const float* at, bool by_goal, uint64_t now) {
  auto& w = wary_[prey];
  if (now - wary_at_ >= 200) {
    const float dt = std::min(0.5f, float(now - wary_at_) / 1000.0f);
    wary_at_ = now;
    Sighting s = sight(prey, at);
    w.see(s, {body_.x, body_.y, body_.z}, dt * float(my_skill().notice) / 50.0f);
    if (by_goal && s.in_view) s.anybody = true, s.blended = false, w.see(s, {body_.x, body_.y, body_.z}, 3 * dt);
  }
  return in_view(at) && (w.level() >= 0.5f || std::hypot(at[0] - body_.x, at[1] - body_.y) < 3);
}

bool Peer::guards(uint32_t who, const float* prey, uint64_t now) {
  bool any = false;
  float near = 1e9f;
  for (auto& [id, ours] : vips_) {
    float p[3];
    if (!ours || !player_pos(id, p)) continue;
    any = true;
    near = std::min(near, float(std::hypot(prey[0] - p[0], prey[1] - p[1])));
  }
  if (gives_away(who, prey, near < 5, now) && (near < 15 || std::hypot(prey[0] - body_.x, prey[1] - body_.y) < 12)) vip_seen_ = now;
  return !any || (vip_seen_ && now - vip_seen_ < 5000);
}

// The host never tells a side in words we read; its contract list does: only the thieves are hunted.
bool Peer::stealing() const {
  for (auto& c : contracts_) {
    if (c.second == player_ || same_team(c.second, player_)) return true;
    if (c.first == player_ || same_team(c.first, player_)) return false;
  }
  return false;
}

// Nobody to hunt or to run from while chests stand about: a thief goes to one and stays by it till it is empty, somebody
// of the other team walks from chest to chest, first to where a thief is. False = no chests. still: stand for now.
bool Peer::chest_step(uint64_t now, bool* run, bool* still) {
  std::vector<uint32_t> ids;
  std::vector<float> metres;
  std::vector<int> mates;
  bool thief = stealing();
  int mine = -1;
  if (break_) return false;
  for (auto& [id, c] : chests_) {
    if (!c.open) continue;
    if (id == chest_) mine = int(ids.size());
    ids.push_back(id);
    metres.push_back(std::hypot(c.at[0] - body_.x, c.at[1] - body_.y) - (thief || c.thieves.empty() ? 0.0f : 40.0f));
    int n = 0;
    for (const Peer* o : all_peers()) n += o != this && o->spawned_ && !o->dead_ && o->chest_ == id && same_team(o->player_, player_);
    // A real player's plans we only see when it stands there.
    for (uint32_t t : c.thieves) n += thief && t != player_ && real_player(t);
    mates.push_back(n);
  }
  if (ids.empty()) {
    chest_ = 0;
    return false;
  }
  uint32_t to = ids[size_t(choose_chest(metres, mates, mine))];
  if (to != chest_) {
    chest_ = to;
    chest_idle_ = 0;
    goal_at_ = 0, route_.clear(), route_i_ = 0;
  }
  const Chest& c = chests_[to];
  float d = std::hypot(c.at[0] - body_.x, c.at[1] - body_.y);
  bool done = route_i_ * 3 >= route_.size();
  if (!thief && now < mingle_until_ && d < 25 && mingle(now, c.at[0], c.at[1], 15)) {
    *still = route_.empty();
    return true;
  }
  *run = d > (thief ? 25 : 35);  // calm for the last part, like anybody in the crowd
  if (d < kChestReach - 1 && std::fabs(c.at[2] - body_.z) < 3) {
    if (thief && chest_told_ != to) LOGI("[bot %s] stays by a chest at %.1f, %.1f", cfg_.name.c_str(), c.at[0], c.at[1]);
    chest_told_ = to;
    if (!done) {
      chest_idle_ = 0;
      return true;
    }
    if (!chest_idle_) chest_idle_ = now + 3000 + (seed_ >> 16) % 5000;
    if (now < chest_idle_) {
      *still = true;
      return true;
    }
    // The other side waits among the people there, where a thief doesn't see it.
    if (!thief && now >= mingle_until_ && roll(my_skill().stealth)) roll(1), mingle_until_ = now + 10000 + (seed_ >> 16) % 15000;
    // A few steps now and then, a thief never out of reach; the other side has a look round further off.
    chest_idle_ = 0;
    const float least = thief ? 1.0f : 10.0f, most = thief ? kChestReach - 2 : 25.0f;
    for (int i = 0; i < 20; i++) {
      roll(1);
      const float turn = float(seed_ >> 8 & 0xfff) / 652.0f, off = least + (most - least) * float(seed_ >> 20 & 0xff) / 255.0f;
      const float p[3] = {c.at[0] + off * std::cos(turn), c.at[1] + off * std::sin(turn), c.at[2]};
      float h;
      if (nav_map().height(p[0], p[1], p[2], thief ? 0.8f : 3, &h) && nav_go(p)) break;
    }
    goal_at_ = now;
    return true;
  }
  if (now - goal_at_ >= 1500 && (done || std::hypot(c.at[0] - goal_[0], c.at[1] - goal_[1]) > 2)) {
    goal_at_ = now;
    if (nav_go(c.at)) std::copy(c.at, c.at + 3, goal_);
  }
  return true;
}

ArtifactJob Peer::artifact_work(uint64_t now, float* at) {
  if (artifacts_.size() != 2 || !team_mode_ || break_) return ArtifactJob::None;
  if (!own_sure_) learn_sides();
  if (!own_artifact_) {  // a guess, until the hunt tells
    auto far = [&](uint32_t id) { return std::hypot(artifacts_[id].home[0] - body_.x, artifacts_[id].home[1] - body_.y); };
    uint32_t one = artifacts_.begin()->first, two = artifacts_.rbegin()->first;
    own_artifact_ = far(one) < far(two) ? one : two;
  }
  auto *own = artifact(true), *theirs = artifact(false);
  if (!own || !theirs) return ArtifactJob::None;
  ArtifactView v;
  uint32_t holder = theirs->state.holder;
  v.carrying = holder == player_;
  if (holder && same_team(holder, player_)) v.friend_carrying = holder;
  if (float c[3]; v.friend_carrying && player_pos(v.friend_carrying, c)) v.friend_near = std::hypot(c[0] - own->home[0], c[1] - own->home[1]) < 35;
  v.free = !holder && now >= theirs->back_at;
  v.dropped = own->state.dropped();
  v.dropped_near = std::hypot(own->state.at[0] - body_.x, own->state.at[1] - body_.y) < 25;
  for (auto& t : teams_) {
    auto me = std::find(t.players.begin(), t.players.end(), player_);
    if (me != t.players.end()) v.place = int(me - t.players.begin()), v.mates = int(t.players.size());
  }
  ArtifactJob job = artifact_job(v);
  const float* to = job == ArtifactJob::Steal    ? (theirs->state.dropped() ? theirs->state.at : theirs->home)
                    : job == ArtifactJob::Return ? own->state.at
                                                 : own->home;
  std::copy(to, to + 3, at);
  if (job == ArtifactJob::Escort && !player_pos(v.friend_carrying, at)) job = ArtifactJob::Guard;
  return job;
}

// On the way for the artifact, with nobody to hunt or to run from.
bool Peer::artifact_step(uint64_t now, ArtifactJob job, const float* at, float dt, bool* run) {
  float d = std::hypot(at[0] - body_.x, at[1] - body_.y), flat = std::fabs(at[2] - body_.z);
  bool done = route_i_ * 3 >= route_.size();
  if (job == ArtifactJob::Guard) {
    // Among the people near it, else it strolls about there and stands for a while where it gets to.
    if (now >= mingle_until_ && now - mingle_told_ > 20000 && roll(2)) roll(1), mingle_until_ = now + 10000 + (seed_ >> 16) % 15000;
    if (now < mingle_until_ && mingle(now, at[0], at[1], 14)) return route_.empty();
    if (!done) {
      artifact_idle_ = now + 2000 + (seed_ >> 16) % 5000;
      return false;
    }
    if (now < artifact_idle_ || now - goal_at_ < 1500) return true;
    goal_at_ = now;
    roll(1);
    float p[3];
    for (int i = 0; i < 400 && nav_map().random_point(seed_, p); i++) {
      float r = std::hypot(p[0] - at[0], p[1] - at[1]);
      if (r > 15 || r < 4 || std::fabs(p[2] - at[2]) > 4 || std::hypot(p[0] - body_.x, p[1] - body_.y) < 4) continue;
      return !nav_go(p);
    }
    nav_go(at);
    return false;
  }
  if (job == ArtifactJob::Escort) {
    // Between the mate who carries and whoever is after it.
    float e[3];
    *run = d > 8 || enemy_near(at, 14);
    if (enemy_near(at, 14, e) && d < 12) {
      const float l = std::max(0.1f, float(std::hypot(e[0] - at[0], e[1] - at[1]))), f = std::min(3.0f, 0.5f * l) / l;
      const float mid[3] = {at[0] + (e[0] - at[0]) * f, at[1] + (e[1] - at[1]) * f, at[2]};
      if (std::hypot(mid[0] - body_.x, mid[1] - body_.y) < 1) {
        route_.clear(), route_i_ = 0;
        face(e[0] - body_.x, e[1] - body_.y, dt);
        return true;
      }
      if (now - goal_at_ >= 500) goal_at_ = now, nav_go(mid);
      return false;
    }
    if (d < 4) {
      route_.clear(), route_i_ = 0;
      face(at[0] - body_.x, at[1] - body_.y, dt);
      return true;
    }
  } else {
    bool bring = job == ArtifactJob::Bring, back = job == ArtifactJob::Return;
    const float* home = artifact(true)->home;
    // Loud on its own side. Where it is hunted either fast from afar, or calm, with the people there, and quick only for the
    // last few steps: both as recorded.
    if (now - lurked_at_ > 60000 && d > 60) lurked_at_ = now, bold_ = roll(100 - my_skill().stealth), lurk_until_ = 0;
    *run = bring || back || d < (bold_ ? 55 : 12) || std::hypot(home[0] - body_.x, home[1] - body_.y) < d;
    if (!bring && !back && own_sure_ && !bold_ && d > 5 && d < 45 && std::hypot(home[0] - body_.x, home[1] - body_.y) > d) {
      // Somebody stands by it: wait for a better moment among the people nearby, but not for ever.
      const bool watched = d < 20 && enemy_near(at, 10);
      if (watched && !lurk_until_) lurk_until_ = now + 20000;
      if (watched && now < lurk_until_ && !chaser_) {
        *run = false;
        if (mingle(now, at[0], at[1], 14)) return route_.empty();
        return true;
      }
      if (d > 14 && mingle(now, body_.x, body_.y, 6, at[0] - body_.x, at[1] - body_.y)) return false;
    }
    uint32_t theirs = 0;
    artifact(back, &theirs);  // for `back` it is ours
    if (d < kArtifactReach && flat < 3) {
      if (!artifact_near_) artifact_near_ = now;
      if (!bring && !back && !own_sure_) {
        // Nobody came for us here: perhaps it is our own.
        if (now - artifact_near_ > 3000) own_artifact_ = theirs, artifact_near_ = 0;
        return true;
      }
      if (now - artifact_asked_ >= 2000) {
        artifact_asked_ = now;
        float me[3] = {body_.x, body_.y, body_.z}, t = session_time(now);
        send_msgs({bring || back ? rmc_call(0x587, theirs, back ? 160 : 159, artifact_score_args(player_, t))
                                 : rmc_call(0x3007, theirs, 156, artifact_take_args(player_, me, t))});
        LOGI("[bot %s] %s", cfg_.name.c_str(), back ? "sends our artifact home" : bring ? "brings the artifact home" : "takes the enemy's artifact");
      }
      if (d < 1.5f) return true;
    } else {
      artifact_near_ = 0;
    }
  }
  // The navmesh may have a hole around the circle, as on Imperial: from its edge straight on, unless a wall is in the way.
  if (done && job != ArtifactJob::Escort && d >= kArtifactReach && d < 12 && flat < 3) {
    const float in = kArtifactReach - 1.5f, p[3] = {at[0] + (body_.x - at[0]) / d * in, at[1] + (body_.y - at[1]) / d * in, at[2]};
    const float chest[3] = {body_.x, body_.y, body_.z + 1.1f}, there[3] = {p[0], p[1], p[2] + 1.1f};
    float h;
    if (!nav_map().height(p[0], p[1], p[2], 1.2f, &h) && !nav_map().blocked(chest, there)) {
      LOGI("[bot %s] no navmesh around the artifact's place: the last %.1f m straight", cfg_.name.c_str(), double(d - in));
      route_.assign(p, p + 3), route_jump_.clear(), route_i_ = 0;
      goal_at_ = now;
      return false;
    }
  }
  float moved = std::hypot(at[0] - goal_[0], at[1] - goal_[1]);
  if (now - goal_at_ >= 1500 && (done || moved > std::max(2.0f, d * 0.15f))) {
    goal_at_ = now;
    if (nav_go(at)) goal_[0] = at[0], goal_[1] = at[1], goal_[2] = at[2];
  }
  return false;
}

bool Peer::team_skin() {
  std::vector<uint8_t> others;  // characters of the other team
  uint8_t ours = 0;
  auto worn = [&](uint32_t player, uint8_t skin) {
    if (!same_team(player, player_)) others.push_back(skin);
    else if (player != player_) ours = skin;
  };
  auto picked = [&](uint32_t player) {
    return std::any_of(skins_used_.begin(), skins_used_.end(), [&](const SkinUse& u) {
      return std::find(u.players.begin(), u.players.end(), player) != u.players.end();
    });
  };
  auto is_bot = [&](uint32_t player) {
    return std::any_of(all_peers().begin(), all_peers().end(), [&](const Peer* o) { return o->player_ == player; });
  };
  auto mine = std::find_if(teams_.begin(), teams_.end(), [&](const Team& t) {
    return std::find(t.players.begin(), t.players.end(), player_) != t.players.end();
  });
  if (mine != teams_.end() && mine->leader && mine->leader != player_) {
    // The leader picks for the whole team, everybody else only confirms it. It may be away, so not for ever.
    if (!picked(mine->leader)) {
      if (now_ - team_in_ < 60000) return false;
    } else {
      for (auto& u : skins_used_)
        if (std::find(u.players.begin(), u.players.end(), mine->leader) != u.players.end()) ours = u.skin;
      if (ours != cfg_.skin) LOGI("[bot %s] wears its leader's character %02x %s", cfg_.name.c_str(), ours, character_name(ours));
      cfg_.skin = ours;
      return true;
    }
  } else if (lobby()) {
    // We lead: humans who lead another team go first, no team may wear another's character.
    for (auto& t : teams_)
      if (t.leader && !is_bot(t.leader) && !picked(t.leader) && now_ - team_in_ < 20000) return false;
  }
  for (const Peer* o : all_peers())
    if (o != this && o->skin_sent_) worn(o->player_, o->cfg_.skin);
  for (auto& u : skins_used_)
    for (uint32_t p : u.players) worn(p, u.skin);
  if (ours) {
    if (ours != cfg_.skin) LOGI("[bot %s] wears its team's character %02x %s", cfg_.name.c_str(), ours, character_name(ours));
    cfg_.skin = ours;
  } else if (cfg_.other_skin && std::find(others.begin(), others.end(), cfg_.skin) != others.end()) {
    if (uint8_t other = cfg_.other_skin(others)) cfg_.skin = other;
  }
  return true;
}

// Bots choose a team last, so that a human can be the leader and pick the character. Not for ever: somebody may be away.
bool Peer::humans_choosing(uint64_t now) const {
  if (game_phase_ > 2 || now - state_at_ > 40000) return false;
  auto no_team = [&](uint32_t player) {
    return real_player(player) && std::none_of(teams_.begin(), teams_.end(), [&](const Team& t) {
             return std::find(t.players.begin(), t.players.end(), player) != t.players.end();
           });
  };
  return no_team(host_player_) || std::any_of(others_.begin(), others_.end(), [&](auto& o) {
           return (o.first & 0xff) == (host_player_ & 0xff) && no_team(o.first);  // not left over from the match before
         });
}

// The way from the lobby into the match, in the steps real players took: team, character, ready, spawn.
void Peer::lobby_step(uint64_t now) {
  if (team_mode_ && !ready1_sent_ && !skin_sent_ && lobby() && now - state_at_ >= 1000) {
    ready1_sent_ = true;
    send_msgs({update(nsm_, 2, {0xa0, 0x00}), update(player_, 2, unhex("9406"))});
  }
  if (team_mode_ && !team_in_ && game_info_ && !teams_.empty() && !humans_choosing(now) && now - state_at_ >= 2000 && (!team_at_ || now - team_at_ >= 3000)) {
    // Count other bots that have just picked too.
    auto teams = teams_;
    for (const Peer* o : all_peers()) {
      if (o == this || !o->team_at_ || o->team_in_ || now - o->team_at_ > 3000) continue;
      auto t = std::find_if(teams.begin(), teams.end(), [&](const Team& e) { return e.id == o->team_pick_; });
      if (t == teams.end()) teams.push_back({o->team_pick_, {}, 0}), t = teams.end() - 1;
      t->players.push_back(o->player_);
    }
    team_pick_ = smaller_team(teams, host_player_);
    team_at_ = now;
    std::vector<uint8_t> a;
    put32(a, player_);
    a.push_back(team_pick_), a.push_back(0);
    send_msgs({rmc_call(0x587, game_info_, 103, a)});
    LOGI("[bot %s] picked team %d", cfg_.name.c_str(), team_pick_ + 1);
  }
  if (!cfg_.skin) return;
  if (!ready4_sent_ && skin_sent_ && now - spawn_at_ >= 3000) {
    ready4_sent_ = true;
    send_msgs({update(player_, 2, unhex("847fc080")), update(player_, 2, unhex("9412"))});
  }
  // In a running match right away; in the lobby when the host's own player spawns.
  // Not on the map before: its streets and borders are others.
  if (ready4_sent_ && !spawn_asked_ && spawn_mgr_ && (!lobby() || host_spawned_)) {
    if (!map_wait_) map_wait_ = now;
    if (!map_new_ || nav_named() || now - map_wait_ > 5000) {
      if (map_new_ && now - map_wait_ > 100) LOGI("[bot %s] waited %.1f s for the name of the map", cfg_.name.c_str(), double(now - map_wait_) / 1000);
      map_new_ = false, nav_checked_at_ = 0;
      ask_spawn(1);
    }
  }
  // Team modes hand out new spawn points when a round starts.
  if (round_at_ && now >= round_at_ && spawned_ && spawn_mgr_ && (!respawn_asked_ || dead_)) {
    round_at_ = 0;
    round_step_ = 1;
    respawn_asked_ = true;
    ask_spawn(2);
  }
  if (round_step_ == 2 && now - respawned_at_ >= 250) {
    round_step_ = 0;
    post_respawn_step_ = 2, respawned_at_ = now;
    // Without the transition the host takes the body for one in mid air and asks for its state 2 s later.
    send_msgs({rmc_call(0x3007, player_, 41, unhex("010081")),
               transition(1, session_time(now), unhex("060a0e08000900000000000000")), rmc_call(0x207, player_, 58, unhex("01")),
               rmc_call(0x207, player_, 17, unhex("01"))});
  }
}

// `reason`: 1 = the first spawn, 2 = a new round, 5 = after a death.
void Peer::ask_spawn(uint32_t reason) {
  spawn_asked_ = true;
  // AskSpawnPointToServer: {u32 station index, u32 0, u32 2 = everybody spawns now (team modes), u32 1 (first spawn,
  // 5 = respawn; 7 in most team modes; else spawn_rule), u32 player, u32 count}
  std::vector<uint8_t> a;
  put32(a, my_station_ & 0x3fffff);
  put32(a, 0);
  put32(a, (team_mode_ && reason != 5) || (corruption_ && reason == 2) ? 2 : 0);
  const uint32_t rule = spawn_rule(mode(), reason == 5);
  put32(a, rule ? rule : corruption_ && reason == 2 ? 16 : team_mode_ || corruption_ ? 7 : reason);
  put32(a, player_);
  put32(a, ++spawn_requests_);
  send_msgs({rmc_call(0x587, spawn_mgr_, 122, a)});
  LOGI("[bot %s] asked the host for a %s point", cfg_.name.c_str(), reason == 5 ? "respawn" : "spawn");
}

// S2C_Transition from our player, also queued for the next movement frame. They are numbered: other
// games ignore one that isn't the next number they expect, and ask for a resync instead. Numbers
// start at the first byte of S2C_GettingRelevant and restart at 0 with a death.
std::vector<uint8_t> Peer::transition(uint8_t type, float now_s, const std::vector<uint8_t>& tail) {
  auto a = transition_args(hit_time_, uint16_t(6 + tail.size()), uint16_t(type | (transitions_++ << 8)), now_s, tail);
  event_hit_ = hit_time_;
  transition_at_ = now_s;
  event_.assign(a.begin() + 6, a.end());  // after {f32 hit, u16 length}
  return rmc_call(0x807, player_, 21, a);
}

void Peer::tell_respawned(const std::vector<uint8_t>& answer) {
  if (answer.size() < 5) return;
  respawn_asked_ = false;
  spawn_point_ = read_spawn_point(answer);
  std::vector<uint8_t> t(answer.begin(), answer.begin() + 5);
  t[4] &= 0xfc;
  dead_ = false;
  counted_ = {}, refused_ = 0;
  respawned_at_ = now_;
  post_respawn_step_ = 1;
  placed_ = false;  // a new spot on the trail, announced again
  place_body(now_);
  uint32_t ms = uint32_t(session_time(now_) * 1000.0f);
  if (corruption_) {
    if (round_step_ != 1) corrupted_ = true;  // caught
    std::vector<std::vector<uint8_t>> out;
    wear(out);
    if (!out.empty()) send_msgs(out);
  }
  if (round_step_ == 1) {
    round_step_ = 2;
    post_respawn_step_ = 0;
    transitions_ = 0;
    bits_ = 0;
    route_.clear(), route_i_ = 0;
    stun_step_ = 0, chaser_ = 0;
    send_msgs({rmc_call(0x587, spawn_mgr_, 123, t), rmc_call(0x3007, player_, 41, unhex("010001")),
               rmc_call(0x207, player_, 27, post_respawn_args(body_.x, body_.y, body_.z, body_.fx, body_.fy, ms)),
               update(player_, 2, unhex("b000"))});
    return;
  }
  // The Deck's order: TellServerSpawnIsDone, S2C_PostRespawn, bit field 0x80; 0.2 s later (post_respawn_step_)
  // WantsNotifyGameplayInfo, S2C_Transition (0x13), PerformBehindLook, SetMoveReplicationMode.
  send_msgs({rmc_call(0x587, spawn_mgr_, 123, t),
             rmc_call(0x207, player_, 27, post_respawn_args(body_.x, body_.y, body_.z, body_.fx, body_.fy, ms)),
             update(player_, 2, unhex("b800"))});
  bits_ = 0x80;  // cleared 3 s later unless we run (bit_field)
  ran_at_ = now_;
  respawns_++;
  LOGI("[bot %s] respawned (%d)", cfg_.name.c_str(), respawns_);
}

void Peer::corrupt(bool on, std::vector<std::vector<uint8_t>>& out) {
  if (corrupted_ == on) return;
  corrupted_ = on;
  LOGI("[bot %s] is %s", cfg_.name.c_str(), on ? "corrupted" : "clean");
  if (!dead_ && spawned_) wear(out);
}

// m_infectionInfo: the host ends a round once every player says here that it is in the round and corrupted. It must know who
// starts corrupted before everybody is ready: with nobody corrupted it would end the round at once.
void Peer::tell_infection(uint64_t now) {
  if (!corruption_ || !spawned_ || !player_) return;
  Infection& i = infection_;
  const bool ready = !break_ && i.round_at && now - i.round_at >= 1000;
  const auto ms = uint64_t(double(session_time(now)) * 1000);
  if (ready && !i.from) i.from = ms;
  bool over = false;  // no longer clean: told when we fall, corrupted only once we are back
  if (i.from && !i.to && (corrupted_ || dead_ || !ready)) i.to = ready && !i.ready ? i.from : ms, over = true;
  if (!over && ready == i.ready && corrupted_ == i.corrupted && i.first == i.first_told) return;
  i.ready = ready, i.corrupted = corrupted_, i.first_told = i.first;
  send_msgs({update(player_, 2, infection_update(corrupted_, i.first, ready, i.from, i.to))});
}

void Peer::wear(std::vector<std::vector<uint8_t>>& out) {
  uint8_t skin = corrupted_ || !cfg_.skin ? kCount : cfg_.skin;
  if (skin == worn_) return;
  worn_ = skin;
  out.push_back(update(player_, 2, {0x89, skin, 0xff, 0, 0, 0}));
}

void Peer::tell_spawned(const std::vector<uint8_t>& answer) {
  if (answer.size() < 5) return;
  spawn_told_ = true;
  spawn_point_ = read_spawn_point(answer);
  std::vector<uint8_t> t(answer.begin(), answer.begin() + 5);
  t[4] &= 0xfc;  // the Deck echoed the answer with the low bits of the last byte cleared
  std::vector<std::vector<uint8_t>> out;
  out.push_back(rmc_call(0x587, spawn_mgr_, 123, t));  // TellServerSpawnIsDone
  // m_SkinData (ds2 member 8): the character the body is built with; the Deck sent its own
  // character here (3f Count / 42 Renegade), so a fixed copy gave every bot the Count's body.
  worn_ = 0;
  wear(out);
  send_msgs(out);
  // The Deck's args exactly (the u16 method id comes before them): WantsNotifyGameplayInfo (41),
  // PerformBehindLook (58), SetMoveReplicationMode (17).
  send_msgs({rmc_call(0x3007, player_, 41, unhex("010081")), rmc_call(0x207, player_, 58, unhex("01")),
             rmc_call(0x207, player_, 17, unhex("01")), update(player_, 2, unhex("b000"))});
  send_msgs({rmc_call(0x3007, player_, 41, unhex("010000"))});
  send_msgs({rmc_call(0x3007, player_, 41, unhex("010081"))});
  LOGI("[bot %s] got spawn point %s, told the host it spawned", cfg_.name.c_str(), hex(answer).c_str());
}

// The civilians that are ours for the moment walk on, as those of the Deck did: a place about every 3 m along the street. Who
// can't goes back to the host, and so do those who came together with it.
void Peer::walk_crowd(uint64_t now) {
  std::vector<std::vector<uint8_t>> out;
  auto back = [&](const Handover& h) {
    for (auto& [id, o] : handed_)
      if (id >> 22 == kClsNpc && o.due && o.step && o.since + 300 >= h.since && h.since + 300 >= o.since) o.due = std::min(o.due, std::max(now, o.since + kLeastCivilianMs));
  };
  for (auto& [obj, h] : handed_) {
    if (obj >> 22 != kClsNpc || !h.due || !h.step || now < h.step) continue;
    Crowd::Told t;
    if (!on_nav_ || !crowd_.told(obj, &t) || (t.speed > 0.2f && t.dx == 0 && t.dy == 0)) {
      h.step = h.due;
      back(h);
      continue;
    }
    if (t.speed <= 0.2f) {  // stands
      h.step = h.due;
      continue;
    }
    const uint64_t there = t.at + uint64_t(1000 * 3 / t.speed);  // about when it is where it was sent
    if (now < there) {
      h.step = there;
      continue;
    }
    float z;
    std::vector<Ahead> way;
    if (nav_map().height(t.x, t.y, body_.z, 8, &z)) {
      const float p[3] = {t.x, t.y, z};
      way = run_ahead(nav_map().graph(), p, t.dx * t.speed, t.dy * t.speed, 3);
    }
    if (way.empty()) {
      h.step = h.due;
      back(h);
      continue;
    }
    const auto place = npc_place(way[0].at[0], way[0].at[1], t.speed);
    out.push_back(update(obj, 1, place));
    for (Peer* o : all_peers()) o->crowd_.on_place(obj, place.data(), place.size(), now, false);
    h.step = now + uint64_t(1000 * 3 / t.speed);
  }
  if (!out.empty()) send_msgs(out);
}

void Peer::give_back(uint64_t now) {
  std::vector<std::vector<uint8_t>> out;
  for (auto& [obj, h] : handed_) {
    if (!h.due || now < h.due) continue;
    h.due = 0, h.ours = false;
    std::vector<uint8_t> mg{kMigration};
    uint16_t id = call_id_++;
    put16(mg, id);
    put32(mg, my_station_);
    put32(mg, obj);
    put32(mg, host_station_);
    mg.push_back(static_cast<uint8_t>(h.count + 1));
    put32(mg, 1);
    put32(mg, host_station_);
    my_migrations_[id] = mg;
    out.push_back(mg);
  }
  if (!out.empty()) send_msgs(out);
}

void Peer::timers(uint64_t now) {
  if (state_ == State::Gone) return;
  walk_crowd(now);
  give_back(now);
  if (leave_at_ && now >= leave_at_) leave();
  link_timers(now);
  if (now - t0_ < cfg_.delay_ms) {
    last_rx_ = now;
    return;
  }
  // NAT probe (the Deck sent one before connecting); go on without an answer after a few tries.
  if (state_ == State::Probe) {
    if (now - last_probe_ >= 400 || !last_probe_) {
      if (probe_tries_++ >= 3) {
        state_ = State::Syn;
      } else {
        last_probe_ = now;
        prudp::Packet r;
        r.type = prudp::USER;
        r.payload = {0};
        put32(r.payload, cfg_.pid);
        put32(r.payload, nonce_);
        put32(r.payload, 0);
        r.src = r.dst = kNatVport;
        send_raw(r.encode(""));
      }
    }
  }
  if (state_ == State::Syn && (now - state_at_ >= 500 || !state_at_)) {
    if (syn_tries_++ >= 20) {
      LOGW("[bot %s] the host at %s does not answer; giving up", cfg_.name.c_str(), cfg_.host.str().c_str());
      state_ = State::Gone;
      return;
    }
    state_at_ = now;
    prudp::Packet s;
    s.type = prudp::SYN;
    s.flags = prudp::F_NEED_ACK | prudp::F_HAS_SIZE;
    send_packet(s);
  }
  // Resend unacknowledged reliable packets.
  for (auto& kv : pending_) {
    auto& pd = kv.second;
    if (now - pd.last < 300) continue;
    if (++pd.tries > 40) {
      LOGW("[bot %s] the host stopped acknowledging (packet %u, %lu bytes); dropping the link", cfg_.name.c_str(),
           kv.first, (unsigned long)pd.wire.size());
      keep_log();
      state_ = State::Gone;
      return;
    }
    pd.last = now;
    resends_++;
    send_raw(pd.wire);
  }
  if (now - last_rx_ > 20000 && state_ != State::Probe && state_ != State::Syn) {
    LOGW("[bot %s] nothing from the host for 20 s; leaving", cfg_.name.c_str());
    state_ = State::Gone;
    return;
  }
  if (state_ == State::Leaving) {
    if (now - state_at_ > 2000) state_ = State::Gone;
    return;
  }
  if (host_sig_ && state_ >= State::Participants && now - last_ping_ >= 3000) {
    if (last_ping_) {
      prudp::Packet p;
      p.type = prudp::PING;
      p.flags = prudp::F_NEED_ACK | prudp::F_HAS_SIZE;
      p.session = my_session_;
      p.signature = host_sig_;
      p.seq = ping_out_++;
      send_packet(p);
    }
    last_ping_ = now;
  }
  if (my_station_ && session_clock_) {
    uint64_t gap = clock_sent_ < 10 ? 30 : 5000;
    if (now - last_clock_ >= gap) {
      last_clock_ = now;
      clock_sent_++;
      std::vector<uint8_t> a;
      put64(a, now - t0_ + 500);
      tx_msgs_++;
      send_unreliable_data(do_frame(rmc_call(0x43c, session_clock_, 14, a)));
    }
  }
  if (appear_at_ && now >= appear_at_) appear(now);
  for (size_t i = 0; i < later_.size();) {
    if (now < later_[i].first) {
      i++;
      continue;
    }
    auto m = later_[i].second;
    later_.erase(later_.begin() + long(i));
    send_msgs({m});
  }
  if (rematch_ && now - rematch_at_ > 60000) {
    LOGW("[bot %s] the next match never came", cfg_.name.c_str());
    leave();
    return;
  }
  if (rematch_) return;
  if (phase_ >= 1 && phase_ <= 5 && now >= phase_at_) {
    switch (phase_) {
      case 1: create_objects_a(); phase_at_ = now + 60; break;
      case 2: create_objects_b(); phase_at_ = now + 150; break;
      case 3:
        create_objects_c();
        state_ = State::Live;
        state_at_ = now;
        phase_at_ = now + 240;
        break;
      case 4: send_msgs({update(player_, 2, unhex(kPlayerDs2Second))}); phase_at_ = now + 300; break;
      case 5: send_msgs({update(player_, 2, unhex(kPlayerDs2Third)), update(player_, 2, unhex(kPlayerDs2Fourth))}); break;
    }
    phase_++;
  }
  if (state_ == State::Live && phase_ > 3) {
    if (now - last_ds1_ >= 100) {
      last_ds1_ = now;
      std::vector<uint8_t> d;
      if (spawned_ && cfg_.pose == 1 && !host_ds1_.empty()) d = host_ds1_;
      else if (spawned_ && (cfg_.pose == 0 || cfg_.pose == 2)) d = body_frame(now);
      if (d.empty()) d = unhex(kPlayerDs1);
      const bool shown = placed_ && spawned_ && !d.empty() && d != unhex(kPlayerDs1);
      send_msgs({update(player_, 1, d)}, false);
      if (shown && !relevant_ && !appear_at_) appear_at_ = now + 50;
    }
    lobby_step(now);
    // After spawning the Deck moved its m_PlayerReadyData (ds2 member 4: u8 state, 1 bit) to
    // 5 (skins + crowd ready), then 6 (in game) with m_BitFieldData 0. The host only gives
    // contracts to players in state 6.
    if (spawned_ && ready_sent_ < 1 && now - spawned_at_ >= 900) {
      ready_sent_ = 1;
      send_msgs({update(player_, 2, unhex("9416"))});
    }
    if (spawned_ && ready_sent_ < 2 && now - spawned_at_ >= 1000) {
      ready_sent_ = 2;
      send_msgs({update(player_, 2, unhex("b00a0680"))});
      LOGI("[bot %s] in game (ready state 6)", cfg_.name.c_str());
    }
    // Death and respawn, as recorded players did when they were killed: S2C_NotifyDamageKill at +1 s, bit field
    // 84 then 80 at +8.2 s. Then the player lets go of the body (WantsNotifyGameplayInfo 010001, and its movement
    // frames no longer say it is in an animation but how the body sinks): the other games fade the body out from here. The respawn
    // request (reason 5) follows 0.6 s later, so the fade has time to show.
    if (dead_) {
      uint64_t a = now - died_at_;
      if (death_step_ == 0 && a >= 1000) {
        death_step_ = 1;
        send_msgs({rmc_call(0x607, player_, 28, damage_kill_args(killer_, player_))});
        if (bits_) send_msgs({update(player_, 2, bit_field_update(0))});  // no longer running or chased
        bits_ = 0;
      }
      if (death_step_ == 1 && a >= 8200) {
        death_step_ = 2;
        send_msgs({update(player_, 2, unhex("b840"))});
      }
      if (death_step_ == 2 && a >= 8300) {
        death_step_ = 3;
        send_msgs({update(player_, 2, unhex("b800"))});
      }
      if (death_step_ == 3 && a >= 8500) {
        death_step_ = kBodyLeft;
        body_left_at_ = now;
        send_msgs({rmc_call(0x3007, player_, 41, unhex("010001"))});
      }
      if (death_step_ == kBodyLeft && a >= 9100 && spawn_mgr_ && (!break_ || corruption_)) {
        death_step_ = 5;
        respawn_asked_ = true;
        respawn_at_ = now;
        ask_spawn(5);
      }
      if (death_step_ == 5 && now - respawn_at_ >= 5000 && (!break_ || corruption_) && !round_step_) {  // no answer: ask again
        respawn_at_ = now;
        ask_spawn(5);
      }
    }
    // Stunned (the host in capture 2): WantsNotifyGameplayInfo 010080 after ~2.2 s, 010000 after ~6.5 s.
    // ... and told everyone it escaped (U2A_NotifyEscape, RMC 71 on NetGameInfo) ~0.9 s in:
    if (stun_step_ == 1 && now - stunned_at_ >= 900 && !escape_sent_ && game_info_) {
      escape_sent_ = true;
      send_msgs({rmc_call(0x807, game_info_, 71, escape_args(player_, stunner_, 4, 0, session_time(now), 1))});
    }
    bool helped = up_at_ && now >= up_at_;
    if (stun_step_ == 1 && (now - stunned_at_ >= 2200 || helped)) {
      stun_step_ = 2;
      send_msgs({rmc_call(0x3007, player_, 41, unhex("010080"))});
    }
    if (stun_step_ == 2 && (now - stunned_at_ >= 6500 || helped)) {
      stun_step_ = 0;
      counted_ = {};
      up_at_ = 0;
      got_up_at_ = now;
      bits_ = 0;
      send_msgs({rmc_call(0x3007, player_, 41, unhex("010000")), update(player_, 2, unhex("b000")),
                 transition(2, session_time(now), unhex("04bb01"))});
      LOGI("[bot %s] up again after the stun%s", cfg_.name.c_str(), helped ? ", with a teammate's help" : "");
    }
    if (post_respawn_step_ == 1 && now - respawned_at_ >= 200) {
      post_respawn_step_ = 2;
      send_msgs({rmc_call(0x3007, player_, 41, unhex("010081")),
                 transition(1, session_time(now), unhex("060a0e08000000000000000000")),
                 rmc_call(0x207, player_, 58, unhex("01")), rmc_call(0x207, player_, 17, unhex("01"))});
    }
    if (post_respawn_step_ == 2 && now - respawned_at_ >= 280) {
      post_respawn_step_ = 3;
      send_msgs({rmc_call(0x207, player_, 17, unhex("00"))});
    }
    chase_timer(now);
    revive(now);
    note_stall(now);
    if (now - target_picked_at_ >= 1000) {
      pick_target(now);
      check_area();  // the host may name the mode after our spawn
      {
        const float me[3] = {body_.x, body_.y, body_.z};
        const bool out = placed_ && !dead_ && nav_map().outside(me);
        if (out && !strayed_)
          LOGW("[bot %s] is outside the border at %.1f %.1f %.1f, %.0f s after it came back, target %08x", cfg_.name.c_str(),
               double(me[0]), double(me[1]), double(me[2]), double(now - std::max(respawned_at_, spawned_at_)) / 1000, contract_target_);
        strayed_ = out;
      }
    }
    if (assassinate_) lock_tick(now);
    fight(now);
    use_abilities(now);
    ability_timers(now);
    bring_timer(now);
    teleport_timer(now);
    bit_field(now);
    blend_tick(now);
    // m_uploadQualities (ds2 member 16) every 10 s, as the Deck did all match long.
    if (spawned_ && now - qualities_at_ >= 10000) {
      qualities_at_ = now;
      send_msgs({update(player_, 2, unhex("847fc080"))});
    }
    // Our m_MainTargetData (ds2 member 13): the Deck set it to its contract target about 2 s
    // after contracts changed; the target's HUD shows the pursuer from it. We don't decode the
    // contract list yet: with two players the bot hunts the host unless the host hunts the bot.
    if (target_check_at_ && now >= target_check_at_ && spawned_ && !assassinate_) {
      target_check_at_ = 0;
      uint32_t want = contracts_ok_ ? contract_target_ : (host_target_ == player_ ? 0 : host_player_);
      if (want != my_target_) {
        my_target_ = want;
        std::vector<uint8_t> d{0x8e};
        put32(d, want);
        d.push_back(0);
        send_msgs({update(player_, 2, d)});
        LOGI("[bot %s] target %08x", cfg_.name.c_str(), want);
      }
    }
    // The Deck switched its move replication mode back to 0 about 4 s after spawning.
    if (spawned_ && !move_mode_sent_ && now - spawned_at_ >= 4300) {
      move_mode_sent_ = true;
      send_msgs({rmc_call(0x207, player_, 17, unhex("00"))});
    }
    // A team comes first, also when the host's game opens the next match's lobby late (live: 2.4 s after our pause).
    const uint64_t pause = team_mode_ ? 2000 : team_match(match_mode_) ? 60000 : (player_ & 0xff) != 1 && !match_mode_ ? 8000 : 2000;
    if (cfg_.skin && !skin_sent_ && game_info_ && now - state_at_ >= pause && (!team_mode_ || (team_in_ && now - team_in_ >= 1000)) &&
        game_phase_ != 2 && game_phase_ != 3 && now - game_phase_at_ >= 1500 && (!team_mode_ || team_skin())) {
      skin_sent_ = true;
      spawn_at_ = now;
      std::vector<uint8_t> locked;
      for (auto& u : skins_used_)
        if (!u.left) locked.push_back(u.skin);
      if (mode() == kModeCorruption) locked.push_back(kCount);  // only the corrupted wear it
      if (!team_mode_ && cfg_.other_skin && std::find(locked.begin(), locked.end(), cfg_.skin) != locked.end()) {
        uint8_t other = cfg_.other_skin(locked);
        LOGI("[bot %s] character %02x %s is taken by another player, picking %02x %s", cfg_.name.c_str(), cfg_.skin,
             character_name(cfg_.skin), other ? other : cfg_.skin, character_name(other ? other : cfg_.skin));
        if (other) cfg_.skin = other;
      }
      auto a = skin_pick_args(player_, cfg_.skin);
      send_msgs({rmc_call(0x587, game_info_, 102, a)});
      LOGI("[bot %s] picked character %02x", cfg_.name.c_str(), cfg_.skin);
    }
    // After the pick: the gamer card with that character, then ready state 2 with its flag.
    if (skin_sent_ && !card_sent_ && now - spawn_at_ >= 100) {
      card_sent_ = true;
      send_msgs({update(player_, 2, gamer_card(cfg_.skin)), update(nsm_, 2, {0xa0, 0x00}),
                 update(player_, 2, unhex("940a"))});
    }
  }
}

// The host's game decides who gets which character: if ours was locked meanwhile it gives us another.
void Peer::on_skins_used(std::vector<std::vector<uint8_t>>& out) {
  if (!skin_sent_) return;
  for (auto& u : skins_used_) {
    if (corruption_ && u.skin == kCount) continue;  // lent to the corrupted
    if (std::find(u.players.begin(), u.players.end(), player_) == u.players.end() || u.skin == cfg_.skin) continue;
    LOGW("[bot %s] the host gave us character %02x %s instead of %02x %s", cfg_.name.c_str(), u.skin,
         character_name(u.skin), cfg_.skin, character_name(cfg_.skin));
    cfg_.skin = u.skin;
    if (card_sent_) out.push_back(update(player_, 2, gamer_card(cfg_.skin)));
  }
}

void Peer::leave() {
  if (state_ == State::Gone || state_ == State::Leaving) return;
  if (state_ < State::Joined || !host_sig_) {
    state_ = State::Gone;
    return;
  }
  // First what the host lent us, or nobody would look after it.
  if (!leave_at_) {
    bool any = false;
    for (auto& [obj, h] : handed_)
      if (h.ours) h.due = now_ ? now_ : 1, any = true;
    if (any) {
      give_back(now_);
      leave_at_ = now_ + 400;
      return;
    }
  }
  if (now_ < leave_at_) return;
  // As the Deck did when it quit: out of the match, station state 4 and 5, delete our objects, the
  // station last, then close the link.
  std::vector<std::vector<uint8_t>> out;
  if (player_ && spawned_) {
    out.push_back(update(player_, 2, unhex("b0084dbff0")));
    out.push_back(update(player_, 2, unhex("847fc000")));
  }
  out.push_back(update(my_station_, 4, {0x04, 0x00}));
  out.push_back(update(my_station_, 4, {0x05, 0x00}));
  for (uint32_t obj : {nsm_, player_, sound_, chatter_, my_station_}) {
    if (!obj) continue;
    std::vector<uint8_t> d{kDelete};
    put32(d, obj);
    out.push_back(d);
  }
  send_msgs(out);
  for (auto& l : links_) l.second->close();
  prudp::Packet p;
  p.type = prudp::DISCONNECT;
  p.flags = prudp::F_RELIABLE | prudp::F_NEED_ACK | prudp::F_HAS_SIZE;
  p.session = my_session_;
  p.signature = host_sig_;
  p.seq = rel_out_++;
  p.payload = {0, 1};
  send_packet(p);
  state_ = State::Leaving;
  state_at_ = now_;
  LOGI("[bot %s] leaving the match", cfg_.name.c_str());
}

// NetGameInfo m_Contracts update (ds2, member 0 first): bits {1, skip 0 = 1}, u16 length, then
// that many bytes: {u16 1, u16 count, count x {u8 2, u32 hunter, u32 target}}.
uint32_t read_match_mode(const std::vector<uint8_t>& d) {
  if (d.size() < 8 || (d[0] & 0xc0) != 0xc0) return 0;
  // Bits: 1, 1, u32 map, u8 playlist, u8 mode.
  const uint8_t playlist = uint8_t(d[4] << 2 | d[5] >> 6), mode = uint8_t(d[5] << 2 | d[6] >> 6);
  return playlist && mode <= 20 ? mode : 0;
}

// The mode of the match, in which the host's word counts most: the session keeps the mode of its first match.
uint32_t Peer::mode() const {
  uint32_t told = cfg_.mode ? cfg_.mode() : 0;
  return cfg_.mode_forced && cfg_.mode_forced() ? told : match_mode_ ? match_mode_ : told;
}

void Peer::read_mode(const std::vector<uint8_t>& ds2) {
  uint32_t m = read_match_mode(ds2);
  if (!m || m == match_mode_) return;
  match_mode_ = m;
  LOGI("[bot %s] game mode %u, the host says", cfg_.name.c_str(), m);
}

uint32_t read_spawn_point(const std::vector<uint8_t>& a) {
  if (a.size() < 5 || a[0] & 0x80) return 0;
  uint32_t id = 0;
  for (size_t i = 0; i < 4; i++) id |= uint32_t(uint8_t(a[i] << 1 | a[i + 1] >> 7)) << (8 * i);
  return id;
}

bool read_side(const std::vector<uint8_t>& a, Team* out) {
  if (a.size() < 7 || a[2] > 1 || a.size() < 7 + size_t(a[6]) * 4) return false;
  *out = {a[2], {}};
  for (size_t i = 0; i < a[6]; i++) out->players.push_back(rd32(a, 7 + i * 4));
  return true;
}

ContractList read_contracts(const std::vector<uint8_t>& d) {
  ContractList r;
  auto bit = [&](size_t n) { return (d[n >> 3] >> (7 - (n & 7))) & 1; };
  auto byte_at = [&](size_t n) {
    uint8_t v = 0;
    for (int i = 0; i < 8; i++) v = uint8_t((v << 1) | bit(n + i));
    return v;
  };
  if (d.size() < 3 || !bit(0) || !bit(1)) return r;
  size_t len = byte_at(2) | (size_t(byte_at(10)) << 8);
  if (18 + len * 8 > d.size() * 8) return r;
  std::vector<uint8_t> in(len);
  for (size_t i = 0; i < len; i++) in[i] = byte_at(18 + 8 * i);
  if (len < 4) {
    r.ok = len == 2 || len == 0;
    return r;
  }
  // Layout (live lists with 2 to 8 players): {u8 n, n x {u8 hunter, u8 target, u8 kind, and f32 seconds if kind
  // has bit 80, as in a chase}, u8 players, players x u32 handle}; hunter/target index the handle table.
  auto is_player = [](uint32_t h) { return (h >> 22) == 0x17; };  // the low byte is 1 only in a game's first match
  size_t n = in[0], tab = 1;
  std::vector<size_t> entries;
  for (size_t k = 0; k < n && tab + 3 <= in.size(); k++) {
    entries.push_back(tab);
    tab += in[tab + 2] & 0x80 ? 7 : 3;
  }
  if (entries.size() == n && tab < in.size()) {
    size_t np = in[tab];
    if (tab + 1 + 4 * np == in.size()) {
      std::vector<uint32_t> h;
      bool ok = true;
      for (size_t k = 0; k < np; k++) {
        h.push_back(rd32(in, tab + 1 + 4 * k));
      }
      // Only a hunter is always a player. A target can also be a civilian (Assassinate, locked by mistake) or the
      // artifact itself (Steal the Artifact, on the ground or just taken): nobody to hunt then.
      for (size_t k = 0; ok && k < n; k++) {
        uint8_t a = in[entries[k]], b = in[entries[k] + 1];
        if (a >= np || b >= np || !is_player(h[a])) ok = false;
        else if (is_player(h[b])) r.list.push_back({h[a], h[b]});
        else if (h[b] >> 22 == kClsNpc) r.vips.push_back({h[a], h[b]});
        else r.prize = h[b];
        if (ok && is_player(h[b]) && in[entries[k] + 2] & 0x80) {
          uint32_t v = rd32(in, entries[k] + 3);
          float seconds;
          std::memcpy(&seconds, &v, 4);
          r.limited.push_back({h[a], h[b], seconds});
        }
      }
      if (ok) {
        r.ok = true;
        return r;
      }
      r.list.clear(), r.limited.clear(), r.vips.clear(), r.prize = 0;
    }
  }
  // Not that layout: pick out {02, player, player} triples wherever they are (old guess).
  for (size_t o = 0; o + 9 <= in.size();) {
    if (in[o] == 2 && is_player(rd32(in, o + 1)) && is_player(rd32(in, o + 5))) {
      r.list.push_back({rd32(in, o + 1), rd32(in, o + 5)});
      o += 9;
    } else {
      o++;
    }
  }
  r.ok = !r.list.empty();
  r.guessed = true;
  return r;
}

// U2A_NotifyEscape (RMC 71 on NetGameInfo): {u32 chaser, u32 prey, u8 kind, u8 chase state, u32 0,
// f32 session time, 1 bit close call, 1 bit 0, u8 chasers}. Kind 4 = the chaser was stunned, 6 = lost
// sight of the prey, 10 = the chaser stopped; state 2 = out of sight.
std::vector<uint8_t> escape_args(uint32_t chaser, uint32_t prey, uint8_t kind, uint8_t state, float now_s, uint8_t chasers) {
  std::vector<uint8_t> a;
  put32(a, chaser);
  put32(a, prey);
  a.push_back(kind);
  a.push_back(state);
  put32(a, 0);
  uint32_t v;
  std::memcpy(&v, &now_s, 4);
  put32(a, v);
  a.push_back(uint8_t(chasers >> 2));
  a.push_back(uint8_t(chasers << 6));
  return a;
}

// ds2 update holding m_BitField alone: bits 1 011 (member 2), then the byte.
std::vector<uint8_t> infection_update(bool corrupted, bool first, bool ready, uint64_t from, uint64_t to) {
  std::vector<uint8_t> v{corrupted, first, ready};
  for (uint64_t t : {from, to})
    for (int i = 0; i < 8; i++) v.push_back(uint8_t(t >> 8 * i));
  // 1, then the skip code for member 20: ten bits, so everything after them is two bits further on.
  std::vector<uint8_t> out{0x85, 0x40};
  for (uint8_t b : v) out.back() |= b >> 2, out.push_back(uint8_t(b << 6));
  return out;
}

std::vector<uint8_t> bit_field_update(uint8_t v) { return {uint8_t(0xb0 | v >> 4), uint8_t(v << 4)}; }

// WantsKill (RMC 40) args: {u32 victim, u16 length, f32 time, u32, u32, u32 flags, ...}. Flag bit 27 is set for a
// stun; every recorded hit has bits 28 and 31.
bool is_stun(const std::vector<uint8_t>& args) {
  return args.size() > 23 && (args[23] & 0x08) != 0 && args[18] != kHitHack && args[18] != kHitHackSilent;
}

// The last byte of the host's verdict (RMC 90): 1 and 8 = the hit happens, 4 to 6 = it is called off.
bool hit_counts(const std::vector<uint8_t>& verdict_args) {
  return !verdict_args.empty() && (verdict_args.back() == 1 || verdict_args.back() == 8);
}

// The game's in-match messages; the id is the RMC method number. A name used by two object classes has one id:
// NetGameInfo's S2C_NotifyDamageKill is 28 too.
const char* game_message_name(uint16_t id) {
  static const char* const names[] = {
      "SetMoveReplicationMode", "SetSpawnState", "OnSendToEntity", "OnSendDecoyToEntity", "Transition",
      "TransitionToLedgeClimb", "TransitFromLedgeOrClimbToDieRagdoll", "GettingIrrelevant", "GettingRelevant",
      "NeedsResynchro", "PostRespawn", "NotifyDamageKill", "NotifyHumiliation", "SendApplyThrowingKnifeEffects",
      "ApplyThrowingKnifeEffects", "SendKickVictim", "ChaseExpertActivated", "ResilienceActivation",
      "ResistanceActivation", "SlowedByFirecrackers", "AutobashActivation", "AnimusHackActivation",
      "EasyChaseBreakerActivation", "WantsKill", "WantsNotifyGameplayInfo", "WantsInteract",
      "WantsBreakInteraction", "HeyWhatAboutThisConflict", "Suicide", "DefensiveLock", "Taunt",
      "StartedNewEvent", "IsSilenced", "SwapSkinEventWithId", "BlendInMasterCoordinator",
      "UpdateFixedTermContractTimeLimit", "SetCastingTeleportState", "TeleportSpawnPointList",
      "UseTeleportRespawn", "SetInfected", "SetInfectedAtRoundStart", "PerformBehindLook", "M2D_CollidedEvent",
      "D2M_CollidedEvent", "RequestPosition", "SetGroupTarget", "RequestSwapSkin", "SendDamageKillEvent",
      "EndExclusiveReaction", "RemoteStun", "ChangeSingleTarget", "RemoveSingleTarget", "RemoveSingleTargetFromAll",
      "C2S_NotifyDamageKill", "NotifyEscape", "NotifyTagModeEvent", "NotifyChase",
      "DisplayTeamMateScore", "NotifySpecialScore", "NotifySpecialScoreModify", "NotifyTrainingBonus",
      "SetMaxOverTimeStreak", "RequestChase", "NotifyTag", "UpdateTagData", "SetDUALAssassin", "SetDUALTarget",
      "UpdateScore", "NextRound", "SetRoundStart", "UpdateTeamInfo", "UpdateTeamValidity", "DispatchConflict",
      "DispatchConflictResolution", "UnreliableDispatchConflictResolution", "WantsToContestConflict",
      "D2M_NPCWantsKill", "M2D_NPCWantsKill", "DispatchInteraction", "DispatchInteractionStateUpdate",
      "DispatchGameplayInfoToNewPlayer", "SendAllInteractionInformationToMaster", "NotifyGameModeEvent",
      "NotifySetTimeOfDay", "NotifyCoteChanged", "Skin_WantToSelectSkin", "Team_WantToSelectTeam",
      "FindVIParoundFor", "FindVIParoundMinMax", "FindVipGroupAround", "FindOrSpawnVipInLimits",
      "NotifyVIPLocated", "UnsetVIP", "RequestVIP", "MakeVIPsTargetsForPlayer", "UpdateVIPSkinList",
      "NotifyReservedSkinForRequestedVIP", "Skin_UnselectSkin", "Team_UnselectTeam", "NotifyDynamicEventStart",
      "NotifyShouldGenerateEvent", "SendAllInfected", "SendPunkBusterData", "SendPunkBusterKick",
      "SendMarkAsPbCheater", "AskSpawnPointToServer", "TellServerSpawnIsDone", "AnswerSpawnPointToDuplica",
  };
  if (id < 17 || id - 17 >= int(sizeof names / sizeof *names)) return "?";
  return names[id - 17];
}

// S2C_PostRespawn (RMC 27 on our player, flags 207), as the Deck sent it after TellServerSpawnIsDone:
// {s16 x*100, s16 y*100, u16 z*100+1, s16 fx*100, s16 fy*100, u16 1, u32 time ms, u32 0, 1 bit: by the ability Teleport}.
std::vector<uint8_t> post_respawn_args(float x, float y, float z, float fx, float fy, uint32_t time_ms, bool teleport) {
  std::vector<uint8_t> a;
  auto s16 = [&](double v) { put16(a, uint16_t(int16_t(std::max(-32768.0, std::min(32767.0, std::round(v)))))); };
  s16(x * 100.0);
  s16(y * 100.0);
  put16(a, uint16_t(int16_t(std::lround(z * 100.0) + 1)));
  s16(fx * 100.0);
  s16(fy * 100.0);
  put16(a, 1);
  put32(a, time_ms);
  put32(a, 0);
  a.push_back(teleport ? 0x80 : 0);
  return a;
}

// S2C_Transition (RMC 21 on our player, flags 807): {f32 time of the hit, u16 length of the rest,
// u8 type, u8 counter, f32 now, tail}. The Deck sent length 13 (tail 060a0e08 + 9 zero bytes) right after respawning, and the
// stunned host length 9 (type 2, counter 1, tail 04bb01) when it got up.
std::vector<uint8_t> transition_args(float hit_time, uint16_t kind, uint16_t b, float now_s, const std::vector<uint8_t>& tail) {
  std::vector<uint8_t> a;
  uint32_t v;
  std::memcpy(&v, &hit_time, 4);
  put32(a, v);
  put16(a, kind);
  put16(a, b);
  std::memcpy(&v, &now_s, 4);
  put32(a, v);
  a.insert(a.end(), tail.begin(), tail.end());
  return a;
}

// S2C_GettingRelevant (RMC 25 on our own player), as the Deck sent it once its body was in the
// world: {u8 number of the next S2C_Transition, f32 time of the hit the last one
// belonged to (-1 = none), u16 14, u16 4, f32 x, y, z}.
std::vector<uint8_t> getting_relevant_args(float x, float y, float z, uint8_t next_transition, float last_transition) {
  std::vector<uint8_t> a{next_transition};
  auto f32 = [&](float f) {
    uint32_t v;
    std::memcpy(&v, &f, 4);
    put32(a, v);
  };
  f32(last_transition);
  put16(a, 14);
  put16(a, 4);
  f32(x);
  f32(y);
  f32(z);
  return a;
}

// S2C_NotifyDamageKill (RMC 28 on the victim's player), bits: {1, u32 killer, 1, u32 victim}.
std::vector<uint8_t> damage_kill_args(uint32_t killer, uint32_t victim) {
  std::vector<uint8_t> a(9);
  size_t bit = 0;
  for (uint32_t h : {killer, victim}) {
    set_bits(a, bit++, 1, 1);
    for (int i = 0; i < 4; i++, bit += 8) set_bits(a, bit, 8, (h >> (8 * i)) & 0xff);
  }
  return a;
}

// Puts the body on the trail spot farthest from the host and announces it (GettingRelevant).
bool Peer::place_body(uint64_t now) {
  if (on_nav_ && cfg_.pose == 0) {
    check_area();  // this may be the first anybody asks for it on this map
    if (spawn_here(now)) return true;
    // Deathmatch before the area is known: not far from the host's player, who is surely in it.
    if (no_compass_ && !area_.known() && nav_map().limits().empty()) return nav_place(now, 10, 20);
    return nav_place(now, 20, near_ > 0 ? std::max(near_, 25.0f) : 1000.0f);
  }
  if (!host_pos_.has_pos || !trail_.size()) return false;
  float hx = host_pos_.x, hy = host_pos_.y;
  size_t idx = 0;
  float d = 0;
  trail_.farthest_from(hx, hy, &idx, &d);
  // Wait a little while the host has not walked far yet, so bots don't appear on top of it.
  if (d < 15 && now - spawned_at_ < 12000 && !respawns_) return false;
  // Pick the trail spot that is far from the host and from the other bots: score =
  // min(distance to host, 2 x distance to the nearest bot). With no other bot this is the
  // farthest spot.
  {
    float best = -1;
    size_t n = trail_.size();
    for (size_t i = 0; i < n; i++) {
      const float* q = trail_.at(i);
      float dh = std::hypot(q[0] - hx, q[1] - hy);
      float sc = std::min(dh, 2.0f * nearest_bot(q[0], q[1]));
      if (sc > best) best = sc, idx = i;
    }
  }
  trail_pos_ = double(idx);
  trail_dir_ = (idx > 0 ? -1 : 1) * ((cfg_.slot & 1) ? -1 : 1);  // odd bots set off the other way
  placed_ = true;
  last_move_ = now;
  body_.x = trail_.at(idx)[0], body_.y = trail_.at(idx)[1], body_.z = trail_.at(idx)[2];
  const float* p = &body_.x;
  float pz = body_.z;
  LOGI("[bot %s] body at %.1f %.1f %.1f, %.0f m from you (trail of %zu points)", cfg_.name.c_str(), body_.x, body_.y,
       pz, double(std::hypot(body_.x - hx, body_.y - hy)), trail_.size());
  (void)p;
  appear(now);
  return true;
}

// Our player's movement frame: a spot (or a walk) on the trail the host's player left, sent
// with the host's own clock so the host plays it back like any remote player.
std::vector<uint8_t> Peer::body_frame(uint64_t now) {
  bool nav = on_nav_ && cfg_.pose == 0;
  if (!host_pos_.has_pos || (!trail_.size() && !nav)) return {};
  float hx = host_pos_.x, hy = host_pos_.y;
  auto dist_to_host = [&]() { return std::hypot(body_.x - hx, body_.y - hy); };
  if (!placed_ && (dead_ || !place_body(now))) return {};  // a dead bot is placed at respawn
  float dt = float(now - last_move_) / 1000.0f;
  last_move_ = now;
  if (dead_ || (stun_step_ && hop_)) {
    // Hit in the middle of a climb or jump: down to where it began.
    if (leaping_ && hop_ && !dead_) std::copy(hop_->from, hop_->from + 3, &body_.x);
    leaping_ = false, hop_.reset(), hop_air_ = hop_beam_ = false;
  }
  if (dead_ || stun_step_) climbing_.reset(), climb_next_.reset();
  if (climbing_ || leaping_) aloft_at_ = now;
  // For about 1.8 s after a respawn the player's game may still draw it where it appeared, and would let it run on the spot.
  if (dead_ || stun_step_ || getting_up(now) || (respawned_at_ && now - respawned_at_ < 1800)) {
    stand();
  } else if (nav) {
    const float pace = pace_, fx = body_.fx, fy = body_.fy, x = body_.x, y = body_.y;
    nav_step(now, std::min(dt, 0.5f));
    if (pace > 1 && pace_ == 0 && x == body_.x && y == body_.y) coast(pace, fx, fy, std::min(dt, 0.5f));
  } else if (cfg_.pose == 0) {
    // Walk to and fro along the trail; when the host is near, walk the way that leads away, or
    // stand if neither does.
    // About 2 m/s, the Deck's walking pace; each bot a bit different so they don't bunch up.
    float pace = 1.6f + 0.15f * float(cfg_.slot % 6);
    pace = std::min(pace, top_pace(now));
    float step = pace * std::min(dt, 0.5f);
    bool walk = pace > 0;
    float d0 = dist_to_host();
    if (d0 < 20) {
      auto probe = [&](int dir) {
        double p = trail_pos_;
        int dd = dir;
        float x = 0, y = 0, z = 0, fx = 0, fy = 0;
        trail_.walk(p, dd, 3.0f, &x, &y, &z, &fx, &fy);
        return std::hypot(x - hx, y - hy);
      };
      float ahead = probe(trail_dir_), back = probe(-trail_dir_);
      if (back > ahead) trail_dir_ = -trail_dir_;
      walk &= std::max(ahead, back) > d0 + 0.5f;
    } else if (nearest_bot(body_.x, body_.y) < 6 && now - turned_at_ > 4000) {
      // Another bot close by: turn round if the way ahead keeps us near it.
      double p = trail_pos_;
      int dd = trail_dir_;
      float x = 0, y = 0, z = 0, fx = 0, fy = 0;
      trail_.walk(p, dd, 3.0f, &x, &y, &z, &fx, &fy);
      if (nearest_bot(x, y) < nearest_bot(body_.x, body_.y) + 1.0f) {
        trail_dir_ = -trail_dir_;
        turned_at_ = now;
      }
    }
    body_.speed = walk ? 0.2f : 0;
    if (walk) trail_.walk(trail_pos_, trail_dir_, step, &body_.x, &body_.y, &body_.z, &body_.fx, &body_.fy);
  } else {
    body_.speed = 0;
    // Standing: when the host is within 20 m, go to the trail spot farthest from it.
    size_t idx = 0;
    float d = 0;
    if (dist_to_host() < 20 && trail_.farthest_from(hx, hy, &idx, &d) && d > dist_to_host() + 5) {
      trail_pos_ = double(idx);
      const float* p = trail_.at(idx);
      body_.x = p[0], body_.y = p[1], body_.z = p[2];
    }
  }
  {
    float t = float(double(now) / 1000.0 + clock_off_);
    if (t <= body_.t && body_.t - t < 1.0f) t = body_.t + 0.001f;  // never backwards
    body_.t = t;
  }
  // Real players send only their position from inside a hiding spot or on a wall.
  body_.ground = !hide_step_ && !(climbing_ && !climb_ground_) && !(leaping_ && hop_air_) &&
                 !(hit_motion_.drop && busy_hitting(now) && now - hit_at_ < hit_motion_.reach_ms);
  body_.beam = leaping_ && hop_beam_ && body_.ground;
  body_.in_air = !body_.ground && leaping_ && hop_ && (hop_->kind == NavHop::Drop || hop_->kind == NavHop::Jump || hop_->kind == NavHop::Leap || hop_->kind == NavHop::Far);
  // As real victims do: from the hit until 2.2 s into a stun, or until they let go of the body.
  body_.acting = (dead_ && now - died_at_ >= 200 && death_step_ < kBodyLeft) || stun_step_ == 1 ||
                 (busy_hitting(now) && now - hit_at_ >= 100);
  body_.falling = false;
  if (dead_ && death_step_ >= kBodyLeft) fall_down(body_, now - body_left_at_);
  // The camera, 4 m behind and looking slightly down: real players add it to about every third frame.
  body_.camera = ++frames_ % 3 == 0;
  body_.cam_x = body_.x - 4 * body_.fx;
  body_.cam_y = body_.y - 4 * body_.fy;
  body_.event_hit = event_hit_;
  body_.event.swap(event_);
  event_.clear();
  auto d = player_ds1(body_);
  body_.event.clear();
  return d;
}

// ---- navmesh brain ----

float Peer::near_ = 0;
PlayArea Peer::area_;
bool Peer::limited_ = false;

// Deathmatch is played on a part of the map, behind invisible walls that the map file has. Without them: real players can't
// leave that part, so every place they are at is in it.
void Peer::check_area() {
  const uint32_t m = mode();
  if (!m) return;
  no_compass_ = m == kModeDeathmatch || m == kModeEasyDeathmatch;
  if (no_compass_) learn_area();
  else hold_border();
}

// Every mode but Deathmatch: the map's ordinary border, from where the host's player stands.
void Peer::hold_border() {
  static uint32_t map = 0;
  static int triangles = 0, strays = 0, tries = 0;
  static bool held = false;
  static uint64_t looked = 0;
  const NavGraph* g = nav_map().graph();
  if (!g) return;
  if (map != nav_changes() || triangles != g->tris || limited_) {
    map = nav_changes(), triangles = g->tris, strays = tries = 0, held = limited_ = false, looked = 0;
    area_.clear(), nav_map().limit(area_);
  }
  if (now_ - looked < 1000 || !host_pos_.has_pos || now_ - host_pos_at_ > 1000 || tries >= 3) return;
  looked = now_;
  const float at[3] = {host_pos_.x, host_pos_.y, host_pos_.z};
  if (!held) {
    if (!nav_map().limit_ordinary(at)) return;
    held = true;
    LOGI("[bot] %zu of %d triangles of this map are in play, inside its invisible walls", nav_map().in_play(), g->tris);
    return;
  }
  // A player who walks about outside knows better.
  strays = nav_map().outside(at) ? strays + 1 : 0;
  if (strays < 5) return;
  LOGW("[bot] the host's player is outside the border at %.1f %.1f %.1f: %s", double(at[0]), double(at[1]), double(at[2]), tries < 2 ? "looking again" : "doing without");
  strays = 0, held = false, tries++;
  nav_map().limit(area_);
}

void Peer::learn_area() {
  static uint32_t map = 0;
  static int triangles = 0;
  static bool told = false;
  bool grew = false;
  const NavGraph* g = nav_map().graph();
  if (!g) return;
  if (map != nav_changes() || triangles != g->tris || !limited_) {
    map = nav_changes(), triangles = g->tris, limited_ = grew = true, area_.clear();
    told = nav_map().limit_deathmatch();
    if (!told)
      for (auto& p : nav_map().marks("dmspawn")) area_.add(p.x, p.y);
    if (told) LOGI("[bot] Deathmatch on %zu of %d triangles of this map, as its file tells", nav_map().in_play(), g->tris);
    else LOGI("[bot] this map's file doesn't tell where Deathmatch is played: learning it from where players are");
  }
  if (told) return;
  static uint64_t tried = 0;
  if (nav_map().marks("dmspawn").empty() && host_pos_.has_pos && !dead_ && now_ - host_pos_at_ < 1000 && now_ - tried > 5000) {
    tried = now_;
    const float at[3] = {host_pos_.x, host_pos_.y, host_pos_.z};
    if (nav_map().limit_deathmatch(at)) {
      told = true;
      LOGI("[bot] Deathmatch on %zu of %d triangles of this map, the part the host's player is in", nav_map().in_play(), g->tris);
      return;
    }
    grew = true;  // that took the limit off
  }
  if (host_pos_.has_pos && now_ - host_pos_at_ < 1000) grew |= area_.add(host_pos_.x, host_pos_.y);
  for (auto& [player, o] : others_)
    if (o.pos.has_pos && now_ - o.at < 1000 && real_player(player)) grew |= area_.add(o.pos.x, o.pos.y);
  if (grew) nav_map().limit(area_);
}
bool Peer::attack_ = false;
bool Peer::focus_ = false;
bool Peer::climb_ = false;
bool Peer::learn_climbs_ = true;
std::string Peer::spot_dir_;
Skill Peer::skill_;

bool Peer::roll(int percent) {
  seed_ = seed_ * 1103515245u + 12345u;
  return int((seed_ >> 16) % 100) < percent;
}

// Where a player is, by handle: the host's, or another bot of this server.
void Peer::on_player_update(uint32_t player, uint8_t ds, const std::vector<uint8_t>& d) {
  for (const Peer* o : all_peers())
    if (o->player_ == player) return;  // another bot: known better from here
  Other& o = others_[player];
  if (ds == 2) {
    read_blend(d, &o.blended);
    read_bit_field(d, &o.bits);
  }
  auto p = ds == 1 ? read_player_ds1(d) : NetPosRead{};
  if (!p.has_pos || (p.x == 0 && p.y == 0 && p.t == 0)) return;
  float dx = p.x - o.pos.x, dy = p.y - o.pos.y, l = std::hypot(dx, dy);
  if (!o.pos.has_pos) LOGI("[bot %s] sees player %08x at %.1f, %.1f", cfg_.name.c_str(), player, p.x, p.y);
  if (l > 0.05f && l < 3) o.fx = dx / l, o.fy = dy / l;
  o.pos = p;
  o.at = now_;
  watch_climb(player, p.x, p.y, p.z);
}

bool Peer::player_pos(uint32_t player, float* p) const {
  if (!player || player == player_) return false;
  if (player == host_player_) {
    if (!host_pos_.has_pos) return false;
    p[0] = host_pos_.x, p[1] = host_pos_.y, p[2] = host_pos_.z;
    return true;
  }
  for (const Peer* o : all_peers()) {
    if (o == this || o->player_ != player || !o->placed_ || o->dead_) continue;
    p[0] = o->body_.x, p[1] = o->body_.y, p[2] = o->body_.z;
    return true;
  }
  if (player >> 22 == kClsNpc) {  // a VIP: the host tells no height, they walk on the ground
    Passer w;
    float g[3];
    if (!crowd_.find(player, now_, &w)) return false;
    p[0] = w.x, p[1] = w.y;
    p[2] = nav_map().nearest_main(w.x, w.y, body_.z, g) ? g[2] : body_.z;
    return true;
  }
  auto it = others_.find(player);
  if (it != others_.end() && it->second.pos.has_pos && now_ - it->second.at < 5000) {
    p[0] = it->second.pos.x, p[1] = it->second.pos.y, p[2] = it->second.pos.z;
    return true;
  }
  return false;
}

// A spot lo..hi metres from the host on the main walkable part, away from the other bots.
bool Peer::nav_spot(float lo, float hi, float* out) {
  NavMap& nm = nav_map();
  float hx = host_pos_.x, hy = host_pos_.y, best = -1e9f, p[3];
  const auto *own = artifact(true), *theirs = artifact(false);
  for (int i = 0; i < 300; i++) {
    if (!nm.random_point(seed_, p)) break;
    float d = std::hypot(p[0] - hx, p[1] - hy);
    float miss = d < lo ? lo - d : d > hi ? d - hi : 0;
    float sc = std::min(nearest_bot(p[0], p[1]), 25.0f) - 5.0f * miss;
    // Artifact Assault: on our own side.
    if (own && theirs && std::hypot(p[0] - own->home[0], p[1] - own->home[1]) > std::hypot(p[0] - theirs->home[0], p[1] - theirs->home[1])) sc -= 1e4f;
    if (sc > best) best = sc, out[0] = p[0], out[1] = p[1], out[2] = p[2];
  }
  return best > -1e9f;
}

// Artifact Assault: where both artifacts belong. False in other modes and before the teams are known.
bool Peer::two_flags(float* ours, float* theirs) {
  learn_sides();
  if (own_sure_ && artifact(true) && artifact(false)) {
    std::copy(artifact(true)->home, artifact(true)->home + 2, ours), std::copy(artifact(false)->home, artifact(false)->home + 2, theirs);
    return true;
  }
  if (mode() != kModeArtifact) return false;
  for (auto& t : teams_) {
    if (std::find(t.players.begin(), t.players.end(), player_) == t.players.end()) continue;
    auto &one = nav_map().marks(t.id ? "flag2" : "flag1"), &two = nav_map().marks(t.id ? "flag1" : "flag2");
    if (one.empty() || two.empty()) return false;
    ours[0] = one[0].x, ours[1] = one[0].y, theirs[0] = two[0].x, theirs[1] = two[0].y;
    return true;
  }
  return false;
}

// A round begins around the own artifact; after a death it is anywhere on the own half that has no enemy close by.
const NavMap::SpawnPlace* Peer::own_side_spawn(const float* ours, const float* theirs) {
  const bool start = round_step_ == 1 || !spawned_ || now_ - spawned_at_ < 8000;
  const NavMap::SpawnPlace* pick = nullptr;
  float best = 1e9f;
  for (auto& [id, s] : nav_map().spawn_places()) {
    const float d = std::hypot(s.at[0] - ours[0], s.at[1] - ours[1]);
    if (d >= std::hypot(s.at[0] - theirs[0], s.at[1] - theirs[1]) || nearest_bot(s.at[0], s.at[1]) < 0.9f || nav_map().outside(s.at)) continue;
    seed_ = seed_ * 1103515245u + 12345u;
    float cost = start ? d : float((seed_ >> 16) % 100);
    if (!start) {
      float q[3];
      for (auto& t : teams_)
        for (uint32_t who : t.players)
          if (who != player_ && !same_team(who, player_) && player_pos(who, q) && std::hypot(q[0] - s.at[0], q[1] - s.at[1]) < 20) cost += 200;
    }
    if (cost < best) best = cost, pick = &s;
  }
  return pick;
}

// At the very place the host chose, as every real game does it: it knows who is near.
bool Peer::spawn_here(uint64_t now) {
  const NavMap::SpawnPlace* s = nav_map().spawn_place(spawn_point_);
  // It took bots for the other team at the start of two matches (2026-12-27) and put them beside the enemy's artifact.
  if (float a[2], b[2]; two_flags(a, b) && (!s || std::hypot(s->at[0] - a[0], s->at[1] - a[1]) > std::hypot(s->at[0] - b[0], s->at[1] - b[1])))
    if (auto* own = own_side_spawn(a, b)) {
      LOGI("[bot %s] the host's spawn point %08x isn't on our side: takes one that is", cfg_.name.c_str(), spawn_point_);
      s = own;
    }
  if (!s) {
    if (spawn_point_ && nav_map().imported()) LOGW("[bot %s] this map has no spawn point %08x", cfg_.name.c_str(), spawn_point_);
    return false;
  }
  const float at[3] = {s->at[0], s->at[1], s->at[2]};
  if (near_ > 0 && !team_mode_ && std::hypot(at[0] - host_pos_.x, at[1] - host_pos_.y) > std::max(near_, 25.0f)) return false;
  // Two can be sent to the same one at a match's start: the next stands beside.
  float p[3] = {at[0], at[1], at[2]}, h;
  for (int k = 0; k <= 16; k++) {
    if (k) {
      const float a = float(k - 1) * 0.7854f, r = k > 8 ? 2.4f : 1.2f;
      p[0] = at[0] + r * std::cos(a), p[1] = at[1] + r * std::sin(a), p[2] = at[2];
    }
    if (nav_map().height(p[0], p[1], p[2], 1.5f, &h)) p[2] = h;
    else if (k) continue;
    if (k && (!nav_walkable(nav_map().graph(), at, p, 0.2f) || nav_shut_any(at, p))) continue;
    if (nearest_bot(p[0], p[1]) >= 0.9f || k == 16) break;
  }
  LOGI("[bot %s] the host's spawn point %08x", cfg_.name.c_str(), spawn_point_);
  put_body(now, p, s->fx, s->fy);
  return true;
}

bool Peer::nav_place(uint64_t now, float lo, float hi) {
  float p[3];
  if (!nav_spot(lo, hi, p)) return false;
  put_body(now, p, 1, 0);
  return true;
}

void Peer::put_body(uint64_t now, const float* p, float fx, float fy) {
  const float l = std::hypot(fx, fy);
  placed_ = true;
  last_move_ = now;
  leaping_ = false;
  climbing_.reset(), climb_next_.reset();
  body_.x = p[0], body_.y = p[1], body_.z = p[2];
  body_.fx = l > 0.1f ? fx / l : 1, body_.fy = l > 0.1f ? fy / l : 0;
  route_.clear();
  route_i_ = 0;
  goal_at_ = 0;
  LOGI("[bot %s] body at %.1f %.1f %.1f on the navmesh, %.0f m from you", cfg_.name.c_str(), body_.x, body_.y,
       body_.z, double(std::hypot(body_.x - host_pos_.x, body_.y - host_pos_.y)));
  appear(now);
}

// S2C_GettingRelevant. For a new body it follows its first position, as recorded: the other games put a body they don't
// show yet right where it says, but slide one they already show, from the 0, 0 of before the spawn.
void Peer::appear(uint64_t now) {
  if (!relevant_ && (!appear_at_ || now < appear_at_)) return;  // once its first position is out
  appear_at_ = 0;
  relevant_ = true;
  send_msgs({rmc_call(0x807, player_, 25, getting_relevant_args(body_.x, body_.y, body_.z, transitions_, transitions_ ? transition_at_ : -1.0f))});
}

void Peer::come(bool now_here) {
  if (!placed_ || dead_ || !on_nav_ || cfg_.pose != 0) {
    LOGW("[bot %s] can't come: %s", cfg_.name.c_str(),
         dead_ ? "dead, wait for the respawn" : !placed_ ? "not in the match yet" : "no navmesh for this map");
    return;
  }
  if (now_here) {
    bring();
  } else {
    coming_until_ = now_ + 90000;
    route_.clear();
    route_i_ = 0;
    goal_at_ = 0;
    LOGI("[bot %s] coming to you", cfg_.name.c_str());
  }
}

// Plans a route to p (or the nearest ground of the main part to it).
bool Peer::nav_go(const float* p) {
  float me[3] = {body_.x, body_.y, body_.z}, g[3];
  std::vector<float> r;
  std::vector<uint8_t> jump;
  std::vector<NavShut> shut = no_way();
  if (climb_ && nav_map().climb_route(me, p, r, jump, &shut)) {
    fails_ = 0;
    routes_ok_++;
    route_.swap(r);
    route_jump_.assign(jump.begin(), jump.end());
    route_i_ = 0;
    return true;
  }
  if (level_way(me, p, shut)) return true;
  if (!route_jump_.empty()) route_.clear(), route_i_ = 0;  // its climbs mean nothing without the flags
  route_jump_.clear();
  // No way around a closed breaker: go up to it and wait.
  if (!nav_map().nearest_main(p[0], p[1], p[2], g) ||
      (!nav_map().walk_route(me, g, r, &shut) && (shut.empty() || !nav_map().walk_route(me, g, r, nav_map().outside(me) ? nullptr : &nav_map().limits())))) {
    routes_failed_++;
    if (++fails_ >= 6) {  // standing where no route starts: begin again on the main part
      fails_ = 0;
      nav_place(now_, 15, near_ > 0 ? std::max(near_, 25.0f) : 1000.0f);
    }
    return false;
  }
  fails_ = 0;
  routes_ok_++;
  if (keep_route(me, g, r, shut)) return true;
  if (!chaser_) loosen(me, r, shut);
  route_.swap(r);
  route_i_ = 0;  // nav_route leaves the start out: waypoint 0 is the first corner
  return true;
}

// A way that leads to another level, up walls, over roofs and down again: when p is on another level than we are, or,
// running, when it is clearly shorter. The dial for climbs says how gladly: at 0 the bot stays on the ground.
bool Peer::level_way(const float* me, const float* p, const std::vector<NavShut>& shut) {
  NavMap& nm = nav_map();
  if (!nm.levels()) return false;
  const int will = my_skill().climbs;
  const bool low = nm.on_main(me[0], me[1], me[2]);
  if (low && will <= 0) return false;
  float q[3] = {p[0], p[1], p[2]}, h;
  if (!nm.height(q[0], q[1], q[2], 1.5f, &h)) {
    // On a wall: whoever climbs is on the way up, so meet them on top.
    for (float up : {2.0f, 3.5f, 5.0f}) {
      int t = nm.locate(p[0], p[1], p[2] + up, 2.5f);
      if (t < 0 || nm.graph()->c[size_t(t) * 3 + 2] < p[2] + 0.5f) continue;
      std::copy(&nm.graph()->c[size_t(t) * 3], &nm.graph()->c[size_t(t) * 3] + 3, q);
      break;
    }
  }
  const int mine = nm.walk_part(nm.locate(me[0], me[1], me[2], 4)), theirs = nm.walk_part(nm.locate(q[0], q[1], q[2], 4));
  if (mine < 0 || theirs < 0 || (mine == theirs && low && !running_)) return false;
  std::vector<float> r, walk;
  std::vector<int> hop;
  // A runner is seen anyway, so roofs cost it nothing more than the time.
  const float dear = 1 + (running_ ? 0.005f : 0.02f) * float(100 - will);
  if (!nm.level_route(me, q, r, hop, dear, &shut) && (shut.empty() || !nm.level_route(me, q, r, hop, dear)))
    return false;
  bool hops = std::any_of(hop.begin(), hop.end(), [](int i) { return i >= 0; });
  if (mine == theirs && low) {
    auto metres = [&](const std::vector<float>& way, const std::vector<int>* over) {
      float l = 0, x = me[0], y = me[1];
      for (size_t k = 0; k * 3 + 2 < way.size(); k++) {
        l += over && (*over)[k] >= 0 ? nav_hop_metres(nm.graph()->hops[size_t((*over)[k])]) : std::hypot(way[k * 3] - x, way[k * 3 + 1] - y);
        x = way[k * 3], y = way[k * 3 + 1];
      }
      return l;
    };
    if (!hops || (nm.walk_route(me, q, walk, &shut) && metres(r, &hop) > (0.65f + 0.005f * float(will)) * metres(walk, nullptr))) return false;
  }
  fails_ = 0;
  routes_ok_++;
  route_.swap(r);
  route_jump_.clear();
  if (hops)
    for (int i : hop) route_jump_.push_back(i < 0 ? 0 : 2 + i);
  route_i_ = 0;
  return true;
}

static std::vector<NavShut>& walls_met() {
  // Where the map's walls stand in a way its navmesh allows. True for every bot and every match on this map.
  static std::vector<NavShut> met;
  static std::string map;
  if (map != nav_map().path()) map = nav_map().path(), met.clear();
  return met;
}

std::vector<NavShut> Peer::no_way() const {
  std::vector<NavShut> shut = shut_places();
  for (auto& s : snags_)
    if (now_ < s.until) shut.push_back(s.at);
  shut.insert(shut.end(), walls_met().begin(), walls_met().end());
  return shut;
}

// Wants to go on but hasn't got anywhere for a moment. To be asked every time it is about to move.
bool Peer::no_headway(uint64_t now) {
  float d = std::hypot(body_.x - moved_[0], body_.y - moved_[1]) + std::fabs(body_.z - moved_[2]);
  if (d > 0.4f || now - going_at_ > 400) {  // it got on, or it was standing because it wanted to
    moved_at_ = now;
    moved_[0] = body_.x, moved_[1] = body_.y, moved_[2] = body_.z;
  }
  going_at_ = now;
  return now - moved_at_ > 1200;
}

// Remembers the place right ahead as one it can't get through and plans the rest of its way without it.
void Peer::find_other_way(uint64_t now, const char* why) {
  const float* w = route_i_ * 3 < route_.size() ? &route_[route_i_ * 3] : &body_.x;
  float dx = w[0] - body_.x, dy = w[1] - body_.y, d = std::max(0.1f, float(std::hypot(dx, dy))), ahead = std::min(d, 0.8f);
  NavShut at{body_.x + dx / d * ahead, body_.y + dy / d * ahead, body_.z, 0.5f};
  auto s = std::find_if(snags_.begin(), snags_.end(), [&](const Snag& o) { return std::hypot(o.at.x - at.x, o.at.y - at.y) < 1 && std::fabs(o.at.z - at.z) < 2; });
  if (s == snags_.end()) s = snags_.insert(snags_.end(), {at, 0, 0});
  s->times++;
  s->until = s->times >= 3 ? UINT64_MAX : now + 8000u * uint64_t(s->times);
  LOGI("[bot %s] %s at %.1f, %.1f, %.1f (%d.): looks for another way", cfg_.name.c_str(), why, double(at.x), double(at.y), double(at.z), s->times);
  moved_at_ = now;
  plan_again();
  // The same few metres for long: begins again elsewhere, out of sight if it can.
  if (std::hypot(body_.x - stuck_[0], body_.y - stuck_[1]) + std::fabs(body_.z - stuck_[2]) > 4 || now - stuck_told_ > 10000)
    stuck_since_ = now, stuck_[0] = body_.x, stuck_[1] = body_.y, stuck_[2] = body_.z;
  stuck_told_ = now;
  if (now - stuck_since_ < 8000) return;
  bool seen = false;
  float q[3];
  if (host_player_ && player_pos(host_player_, q)) seen = in_view(q);
  for (auto& [id, o] : others_)
    if (real_player(id) && player_pos(id, q)) seen |= in_view(q);
  if (seen && now - stuck_since_ < 20000) return;
  LOGW("[bot %s] stuck around %.1f, %.1f, %.1f for %.0f s: begins again elsewhere", cfg_.name.c_str(), double(body_.x), double(body_.y), double(body_.z),
       double(now - stuck_since_) / 1000);
  stuck_since_ = now;
  begun_again_ = now - begun_again_at_ < 180000 ? begun_again_ + 1 : 1, begun_again_at_ = now;
  nav_place(now, 15, near_ > 0 ? std::max(near_, 25.0f) : 1000.0f);
}

void Peer::plan_again() {
  if (route_.size() < 3) return;
  float end[3];
  std::copy(route_.end() - 3, route_.end(), end);
  route_.clear(), route_jump_.clear(), route_i_ = 0;
  nav_go(end);
}

// Nobody walks along a ruler: points up to 0.7 m beside the straight line, where there is room for them.
void Peer::loosen(const float* me, std::vector<float>& way, const std::vector<NavShut>& shut) {
  std::vector<float> out;
  float a[3] = {me[0], me[1], me[2]};
  for (size_t i = 0; i + 2 < way.size(); i += 3) {
    const float* b = &way[i];
    float l = std::hypot(b[0] - a[0], b[1] - a[1]);
    int n = std::min(12, int(l / 4));
    float from[3] = {a[0], a[1], a[2]};
    for (int k = 1; k < n; k++) {
      roll(1);
      float off = (float((seed_ >> 16) % 1000) / 1000 - 0.5f) * 1.4f, f = float(k) / float(n), h;
      float p[3] = {a[0] + (b[0] - a[0]) * f - (b[1] - a[1]) / l * off, a[1] + (b[1] - a[1]) * f + (b[0] - a[0]) / l * off, from[2]};
      if (!nav_map().height(p[0], p[1], p[2], 1.2f, &h)) continue;
      p[2] = h;
      if (!nav_walkable(nav_map().graph(), from, p, 0.3f) || !nav_walkable(nav_map().graph(), p, b, 0.3f) || nav_shut(&shut, from, p) || nav_shut(&shut, p, b)) continue;
      out.insert(out.end(), p, p + 3);
      std::copy(p, p + 3, from);
    }
    out.insert(out.end(), b, b + 3);
    std::copy(b, b + 3, a);
  }
  way.swap(out);
}

bool Peer::target_sees(uint32_t player, const float* q) const {
  float fx = host_fx_, fy = host_fy_;
  if (auto o = others_.find(player); o != others_.end()) fx = o->second.fx, fy = o->second.fy;
  for (const Peer* o : all_peers())
    if (o->player_ == player) fx = o->body_.fx, fy = o->body_.fy;
  float dx = body_.x - q[0], dy = body_.y - q[1], d = std::hypot(dx, dy);
  // A player's camera shows more than what is straight ahead.
  return d < 40 && dx * fx + dy * fy > -0.2f * d && in_view(q);
}

// Now and then a target that takes its time gets it from above: to the edge of a roof right over it, if the way up there
// isn't much longer than the one along the street. drop_kill does the rest.
bool Peer::from_above(const float* q, uint32_t player) {
  NavMap& nm = nav_map();
  if (!nm.levels() || !attacks() || runs(player) || player != contract_target_ || escort_) return false;
  if (now_ >= above_next_) {
    above_next_ = now_ + 20000;
    above_until_ = roll(my_skill().climbs * my_skill().climbs / 80) ? now_ + 20000 : 0;
  }
  const float me[3] = {body_.x, body_.y, body_.z}, d = std::hypot(q[0] - me[0], q[1] - me[1]);
  if (now_ >= above_until_ || d > 45) return false;
  std::vector<std::pair<float, const NavHop*>> edges;
  for (auto& h : nm.graph()->hops) {
    const float up = h.from[2] - q[2], off = std::hypot(h.from[0] - q[0], h.from[1] - q[1]);
    if (h.kind != NavHop::Drop || up < 3.2f || up > 9 || off < 1.2f || off > 4 || std::fabs(h.to[2] - q[2]) > 1 || !nm.playable(h.to[0], h.to[1], h.to[2])) continue;
    edges.push_back({std::hypot(h.from[0] - me[0], h.from[1] - me[1]) + off, &h});
  }
  std::sort(edges.begin(), edges.end());
  std::vector<float> way;
  std::vector<int> hop;
  std::vector<NavShut> shut = no_way();
  if (d > 6) shut.push_back({q[0], q[1], q[2], 4});  // not right past it: then it could as well be done down there
  const float dear = 1 + 0.005f * float(100 - my_skill().climbs);
  for (size_t i = 0; i < edges.size() && i < 3; i++) {
    const float* e = edges[i].second->from;
    if (std::hypot(e[0] - me[0], e[1] - me[1]) < 0.4f && std::fabs(e[2] - me[2]) < 1) return true;  // there: wait for it
    if (!nm.level_route(me, e, way, hop, dear, &shut)) continue;
    float l = 0, x = me[0], y = me[1];
    for (size_t k = 0; k < hop.size(); k++) {
      l += hop[k] >= 0 ? nav_hop_metres(nm.graph()->hops[size_t(hop[k])]) : std::hypot(way[k * 3] - x, way[k * 3 + 1] - y);
      x = way[k * 3], y = way[k * 3 + 1];
    }
    if (l > 2 * d + 20) continue;
    route_.swap(way);
    route_jump_.clear();
    for (int j : hop) route_jump_.push_back(j < 0 ? 0 : 2 + j);
    route_i_ = 0;
    if (now_ - above_told_ > 10000) LOGI("[bot %s] goes up to %.1f %.1f %.1f, right over %08x", cfg_.name.c_str(), double(e[0]), double(e[1]), double(e[2]), player);
    above_told_ = now_;
    return true;
  }
  above_until_ = 0;
  return false;
}

// A target that runs: to where it will be, if we get there first. Behind it nobody catches up, both are as fast.
bool Peer::cut_off(const float* q, uint32_t player) {
  auto it = drifts_.find(player);
  if (it == drifts_.end() || !it->second.known(now_) || it->second.pace() < 3 || !running_) return false;
  const float d = std::hypot(q[0] - body_.x, q[1] - body_.y);
  if (d < 4 || d > 60) return false;
  const Drift& m = it->second;
  auto ahead = run_ahead(nav_map().graph(), q, m.vx(), m.vy(), 30);
  const std::vector<NavShut> shut = no_way();
  // It can't run on through a wall, a closed gate or the edge of Deathmatch, and neither can we.
  for (size_t k = 0; k < ahead.size(); k++) {
    const float *a = k ? ahead[k - 1].at.data() : q, *b = ahead[k].at.data();
    if (!nav_shut(&shut, a, b) && !nav_map().leaves(a, b)) continue;
    ahead.resize(k);
    break;
  }
  const float me[3] = {body_.x, body_.y, body_.z};
  std::vector<float> way;
  const int i = meet_at(ahead, m.pace(), kSprintPace * 0.95f, [&](const float* p) {
    if (std::hypot(p[0] - me[0], p[1] - me[1]) > 45 || !nav_map().walk_route(me, p, way, &shut)) return -1.0f;
    float l = 0, x = me[0], y = me[1];
    for (size_t k = 0; k < way.size(); k += 3) l += std::hypot(way[k] - x, way[k + 1] - y), x = way[k], y = way[k + 1];
    return l;
  });
  if (i < 0 || !nav_go(ahead[size_t(i)].at.data())) return false;
  // From there towards it.
  if (route_jump_.empty())
    for (int k = i - 1; k >= 0; k--) route_.insert(route_.end(), ahead[size_t(k)].at.begin(), ahead[size_t(k)].at.end());
  if (now_ - cut_told_ > 5000) LOGI("[bot %s] cuts off %08x at %.1f %.1f, %.0f m ahead of it", cfg_.name.c_str(), player, double(ahead[size_t(i)].at[0]), double(ahead[size_t(i)].at[1]), double(ahead[size_t(i)].metres));
  cut_told_ = now_;
  return true;
}

// Everybody's shortest way to the same player soon is the same way, one behind the other. So a bot that has another
// one nearer to the target on its side goes round: to a spot beside it, always closer, until it is near.
bool Peer::nav_approach(const float* q, uint32_t player) {
  if (cut_off(q, player) || from_above(q, player)) return true;
  float ax = body_.x - q[0], ay = body_.y - q[1], d = std::hypot(ax, ay);
  if (d < 2 || d > 45) return nav_go(q);
  float mine = std::atan2(ay, ax), shift = 0;
  std::vector<float> taken;
  for (const Peer* o : all_peers()) {
    if (o == this || !o->placed_ || o->dead_ || !o->chasing_ || o->contract_target_ != player) continue;
    float ox = o->body_.x - q[0], oy = o->body_.y - q[1], od = std::hypot(ox, oy);
    if (od < d || (od == d && o->cfg_.pid < cfg_.pid)) taken.push_back(std::atan2(oy, ox));
  }
  auto clear_of = [&](float a) {
    for (float t : taken)
      if (std::fabs(std::remainder(a - t, 2 * 3.14159265f)) < 0.9f) return false;
    return true;
  };
  if (clear_of(mine)) return nav_go(q);
  float side = cfg_.pid % 2 ? 1.0f : -1.0f;
  for (float turn : {0.9f, 1.4f, 1.9f, 2.4f, 2.9f}) {
    for (float s : {side, -side}) {
      shift = mine + s * turn;
      if (!clear_of(shift)) continue;
      for (float r : {std::max(1.5f, std::min(9.0f, 0.6f * d)), std::max(1.5f, std::min(5.0f, 0.4f * d))}) {
        float p[3] = {q[0] + r * std::cos(shift), q[1] + r * std::sin(shift), q[2]}, h;
        if (!nav_map().height(p[0], p[1], p[2], 1.2f, &h)) continue;
        p[2] = h;
        if (!nav_walkable(nav_map().graph(), p, q, 0.2f) || !nav_go(p)) continue;
        // Not halfway round the map for it.
        float way = 0, x = body_.x, y = body_.y;
        for (size_t k = route_i_; k * 3 < route_.size(); k++) way += std::hypot(route_[k * 3] - x, route_[k * 3 + 1] - y), x = route_[k * 3], y = route_[k * 3 + 1];
        if (way > 2 * d + 6) continue;
        if (route_jump_.empty()) route_.insert(route_.end(), q, q + 3);
        return true;
      }
    }
  }
  return nav_go(q);
}

// With two ways about equally long, a target that moves a little would make the bot turn round at every new
// plan. So it only turns back for a way that is clearly shorter; else it goes on and adds the new end.
bool Peer::keep_route(const float* me, const float* to, const std::vector<float>& way, const std::vector<NavShut>& shut) {
  size_t i = size_t(route_i_) * 3, n = route_.size();
  if (i >= n || way.size() < 3) return false;
  float ox = route_[i] - me[0], oy = route_[i + 1] - me[1], nx = way[0] - me[0], ny = way[1] - me[1];
  if (ox * nx + oy * ny > 0.3f * std::hypot(ox, oy) * std::hypot(nx, ny)) return false;  // not a turn
  auto length = [&](const float* p, size_t count) {
    float l = std::hypot(p[0] - me[0], p[1] - me[1]);
    for (size_t k = 3; k < count; k += 3) l += std::hypot(p[k] - p[k - 3], p[k + 1] - p[k - 2]);
    return l;
  };
  const float* end = &route_[n - 3];
  float now_len = length(&route_[i], n - i) + std::hypot(to[0] - end[0], to[1] - end[1]);
  if (length(way.data(), way.size()) < 0.8f * now_len || !nav_walkable(nav_map().graph(), end, to, 0.2f)) return false;
  for (size_t k = i; k < n; k += 3)
    if (nav_shut(&shut, k == i ? me : &route_[k - 3], &route_[k])) return false;
  route_.insert(route_.end(), to, to + 3);
  return true;
}

// Somewhere to stroll to: 12-60 m away, within the `bot near` distance of the host, and rather ahead than behind.
bool Peer::nav_new_goal(uint64_t now) {
  goal_at_ = now;
  route_.clear();
  route_i_ = 0;
  // The highest setting takes every climb it can, for tests and for fun.
  if (roll(my_skill().climbs >= 100 ? 100 : my_skill().climbs / 8) && go_climb(now, nullptr)) return true;
  float p[3];
  for (int i = no_compass_ ? -30 : 0; i < 10; i++) {
    if (!nav_spot(5, near_ > 0 ? near_ : 1000.0f, p)) return false;
    float d = std::hypot(p[0] - body_.x, p[1] - body_.y);
    if (d < 12 || (d > 60 && i < 4)) continue;
    // Without a compass: where people are. The part of the map that isn't in play has none.
    if (no_compass_ && crowd_.size() > 20 && i < 9 && crowd_.near_to(p[0], p[1], 10, now).empty()) continue;
    if (!nav_go(p)) continue;
    float dx = route_[0] - body_.x, dy = route_[1] - body_.y;
    if (i >= 8 || dx * body_.fx + dy * body_.fy > -0.2f * std::hypot(dx, dy)) return true;
  }
  return !route_.empty();
}

// Walks along with a group of civilians, or stands among them, as players do to disappear: about a metre from the next one, at
// their pace. Looks for one within `reach` of (x, y), if (wx, wy) is given only for one that goes that way. False = none.
bool Peer::mingle(uint64_t now, float x, float y, float reach, float wx, float wy) {
  if (now - mingle_at_ < 500 && route_i_ * 3 < route_.size()) return true;
  mingle_at_ = now;
  const float me[3] = {body_.x, body_.y, body_.z};
  float best[3] = {0, 0, 0}, least = 1e9f;
  bool found = false;
  for (auto& g : crowd_.groups(x, y, reach, now)) {
    const float v = std::hypot(g.vx, g.vy), w = std::hypot(wx, wy);
    if (w > 0 && (v < 0.5f || g.vx * wx + g.vy * wy < 0.6f * v * w)) continue;
    bool taken = false;  // one bot per group
    for (const Peer* o : all_peers())
      taken |= o != this && o->placed_ && !o->dead_ && now - o->mingle_at_ < 1500 && std::hypot(o->body_.x - g.x, o->body_.y - g.y) < 3 &&
               std::hypot(o->body_.x - g.x, o->body_.y - g.y) < std::hypot(me[0] - g.x, me[1] - g.y);
    if (taken) continue;
    const float ahead = std::min(3.0f, 0.8f + std::hypot(g.x - me[0], g.y - me[1]) / 2);  // where it is by the time we get there
    for (float ring : {0.9f, 1.4f, 2.0f})
      for (int k = 0; k < 8; k++) {
        const float a = float(k) * 0.7854f, px = g.x + ring * std::cos(a), py = g.y + ring * std::sin(a);
        float next = 1e9f, h;
        for (auto& p : g.who) next = std::min(next, float(std::hypot(p.x - px, p.y - py)));
        if (next < 0.8f || next > 1.8f) continue;
        const float q[3] = {px + g.vx * ahead, py + g.vy * ahead, body_.z}, cost = std::hypot(q[0] - me[0], q[1] - me[1]);
        if (cost >= least || !nav_map().height(q[0], q[1], q[2], 1.5f, &h)) continue;
        const float on[3] = {q[0], q[1], h};
        if (!nav_walkable(nav_map().graph(), me, on, 0.2f) || nav_shut_any(me, on)) continue;
        least = cost, found = true;
        std::copy(on, on + 3, best);
        // Its pace, a little more or less until the place in it is reached.
        const float gap = v > 0.3f ? ((px - me[0]) * g.vx + (py - me[1]) * g.vy) / v : 0, off = std::hypot(px - me[0], py - me[1]);
        mingle_pace_ = v <= 0.3f || off > 3 ? 0 : std::max(0.6f, v + 0.5f * gap);
      }
  }
  if (!found) return false;
  route_jump_.clear(), route_i_ = 0;
  if (least < 0.35f) route_.clear();
  else route_.assign(best, best + 3);
  if (now - mingle_told_ > 30000) LOGI("[bot %s] walks along with a group of civilians at %.1f %.1f", cfg_.name.c_str(), double(best[0]), double(best[1]));
  mingle_told_ = now;
  return true;
}

bool Peer::nav_shut_any(const float* a, const float* b) const {
  const std::vector<NavShut> shut = shut_places();
  return nav_shut(&shut, a, b) || nav_map().leaves(a, b);
}

bool Peer::enemy_near(const float* at, float reach, float* where) const {
  float p[3];
  for (auto& t : teams_) {
    if (std::find(t.players.begin(), t.players.end(), player_) != t.players.end()) continue;
    for (uint32_t e : t.players)
      if (player_pos(e, p) && !hidden_.count(e) && std::hypot(p[0] - at[0], p[1] - at[1]) < reach && std::fabs(p[2] - at[2]) < 5) {
        if (where) std::copy(p, p + 3, where);
        return true;
      }
  }
  return false;
}

bool Peer::mate_near(const float* at, float reach) const {
  float p[3];
  for (auto& t : teams_) {
    if (std::find(t.players.begin(), t.players.end(), player_) == t.players.end()) continue;
    for (uint32_t m : t.players)
      if (m != player_ && player_pos(m, p) && std::hypot(p[0] - at[0], p[1] - at[1]) < reach && std::fabs(p[2] - at[2]) < 5) return true;
  }
  return false;
}

// Chased: run, or turn round and stun it? Decided once for each chase. With a mate beside us sooner than alone, and only
// when it is close and there is just the one.
bool Peer::stands_ground(uint64_t now, const float* from) {
  if (faced_ != chaser_) {
    faced_ = chaser_, stand_until_ = 0;
    const float me[3] = {body_.x, body_.y, body_.z}, d = std::hypot(from[0] - me[0], from[1] - me[1]);
    int hunters = 0;
    for (auto& c : contracts_) hunters += c.second == player_;
    if (attacks() && !muted(now) && hunters < 2 && d < 9 && std::fabs(from[2] - me[2]) < 1.5f && in_view(from) &&
        roll((mate_near(me, 12) ? 65 : 25) * my_skill().notice / 60)) {
      stand_until_ = now + 5000;
      LOGI("[bot %s] turns on its pursuer %08x instead of running", cfg_.name.c_str(), chaser_);
    }
  }
  return now < stand_until_;
}

// Whether the next metres of our way lead up to somebody at q.
bool Peer::runs_into(const float* q) const {
  const float d = std::hypot(q[0] - body_.x, q[1] - body_.y), room = std::min(4.0f, 0.7f * d);
  float x = body_.x, y = body_.y, z = body_.z, gone = 0;
  for (size_t i = route_i_; i * 3 < route_.size() && gone < d + 6; i++) {
    const float* w = &route_[i * 3];
    const float l = std::hypot(w[0] - x, w[1] - y);
    for (float s = 0; s < l && gone + s < d + 6; s += 1) {
      const float px = x + (w[0] - x) * s / l, py = y + (w[1] - y) * s / l, pz = z + (w[2] - z) * s / l;
      if (std::hypot(px - q[0], py - q[1]) < room && std::fabs(pz - q[2]) < 2.5f) return true;
    }
    x = w[0], y = w[1], z = w[2], gone += l;
  }
  return false;
}

// Runs from `from`: of the places 25-70 m away, and the roofs nearby, the one whose way gains the most distance, soon
// gets out of its sight and doesn't lead past it.
bool Peer::nav_flee(uint64_t now, const float* from) {
  goal_at_ = now;
  running_ = true;  // ways over roofs count as for a runner
  if (roll(my_skill().hide) && nav_hide(from)) return true;
  if (roll(my_skill().breakers) && nav_breaker(from)) return true;
  if (go_climb(now, from)) return true;
  NavMap& nm = nav_map();
  const float ax = body_.x - from[0], ay = body_.y - from[1], al = std::max(0.1f, float(std::hypot(ax, ay)));
  struct Place {
    float p[3], score;
  };
  std::vector<Place> places;
  const bool up = nm.levels() && roll(my_skill().climbs);
  for (int i = 0; i < 200; i++) {
    Place c;
    // A way up takes a few seconds: only with a lead, and one that starts on our side.
    const bool roof = up && al > 7 && i % 4 == 3 && nm.random_roof(seed_, body_.x + ax / al * 10, body_.y + ay / al * 10, 14, c.p);
    if (!roof && !nm.random_point(seed_, c.p, climb_ && i % 2)) break;
    const float dx = c.p[0] - body_.x, dy = c.p[1] - body_.y, d = std::max(0.1f, float(std::hypot(dx, dy)));
    if (!roof && (d < 25 || d > 70)) continue;
    const float away = (dx * ax + dy * ay) / (d * al);  // 1 straight away from it, -1 back past it
    c.score = float(std::hypot(c.p[0] - from[0], c.p[1] - from[1])) + 30.0f * away + (roof ? 35.0f : 0.0f);
    if (team_mode_) {  // towards our own people: they wait for whoever follows us
      if (mate_near(c.p, 12)) c.score += 25;
      if (artifacts_.size() == 2 && own_artifact_ && std::hypot(c.p[0] - artifact(true)->home[0], c.p[1] - artifact(true)->home[1]) < 30) c.score += 20;
    }
    places.push_back(c);
  }
  std::sort(places.begin(), places.end(), [](const Place& a, const Place& b) { return a.score > b.score; });
  std::vector<float> best;
  std::vector<int> best_jump;
  float top = -1e9f;
  int tried = 0;
  for (auto& c : places) {
    if (tried == 6) break;
    route_.clear(), route_jump_.clear(), route_i_ = 0;
    if (!nav_go(c.p) || route_.size() < 3) continue;
    tried++;
    float score = c.score - (runs_into(from) ? 60.0f : 0.0f), x = body_.x, y = body_.y, z = body_.z, gone = 0;
    if (nm.solids_known())
      for (size_t i = 0; i * 3 < route_.size() && gone < 25; i++) {  // the sooner a wall is between us, the better
        const float *w = &route_[i * 3], eye[3] = {from[0], from[1], from[2] + 1.6f};
        gone += std::hypot(w[0] - x, w[1] - y);
        x = w[0], y = w[1], z = w[2];
        const float chest[3] = {x, y, z + 1.3f};
        if (!nm.blocked(eye, chest)) continue;
        score += 25 - gone;
        break;
      }
    if (score > top) top = score, best = route_, best_jump.assign(route_jump_.begin(), route_jump_.end());
  }
  route_i_ = 0;
  route_.swap(best);
  route_jump_.assign(best_jump.begin(), best_jump.end());
  return !route_.empty();
}

float Peer::top_pace(uint64_t now) const {
  if (teleport_step_ || gun_step_) return 0;
  float top = knifed_step_ ? knifed_speed(now - knifed_at_, knifed_ms_) : 100;
  if (throwing(now) && throw_knives_) top = std::min(top, 3.0f);
  // Poisoned: a recorded victim ran on as before, then staggered on the spot for the last 2.1 s.
  if (drops_at_ && now + 2100 >= drops_at_ && now < drops_at_ + 1500) top = 0;
  return top;
}

// A recorded player walking turns 170 degrees a second at times, and 620 at the most. The path itself stays exact.
void Peer::face(float dx, float dy, float dt) {
  if (std::hypot(dx, dy) < 1e-3f) return;
  float now = std::atan2(body_.fy, body_.fx), turn = std::remainder(std::atan2(dy, dx) - now, 2 * 3.14159265f);
  float most = std::max(2.5f, 6 * std::fabs(turn)) * dt;  // quick at first, then settling
  now += std::max(-most, std::min(most, turn));
  body_.fx = std::cos(now), body_.fy = std::sin(now);
}

// Who runs doesn't stop dead: a step or two more, or the others' games let the body go on by themselves and turn it round to
// walk back to where it stopped.
void Peer::coast(float pace, float fx, float fy, float dt) {
  if (!on_nav_ || busy_hitting(now_) || climbing_ || leaping_ || hide_step_ || stun_step_ || gun_step_ || charge_at_ || teleport_step_ || out_of_action(now_) ||
      top_pace(now_) <= 0 || (throwing(now_) && !throw_knives_)) return;  // an animation stops the body at once
  const float v = std::max(0.0f, pace - 9.0f * dt), s = v * dt;
  if (v < 0.4f) return;
  const float me[3] = {body_.x, body_.y, body_.z}, on[3] = {me[0] + fx * s, me[1] + fy * s, me[2]}, ahead[3] = {me[0] + fx * (s + 0.4f), me[1] + fy * (s + 0.4f), me[2]};
  // The navmesh may lead through a wall, and a wall is often why it stops at all.
  const float chest[3] = {me[0], me[1], me[2] + 1.1f}, beyond[3] = {ahead[0], ahead[1], ahead[2] + 1.1f};
  if (nav_map().blocked(chest, beyond)) return;
  float h;
  if (!nav_walkable(nav_map().graph(), me, ahead, 0.2f) || nav_shut_any(me, ahead) || !nav_map().height(on[0], on[1], on[2], 0.6f, &h)) return;
  auto close = [&](float x, float y) { return std::hypot(x - on[0], y - on[1]) < 0.9f && (x - me[0]) * fx + (y - me[1]) * fy > 0; };
  for (auto& p : crowd_.near_to(on[0], on[1], 0.9f, now_))
    if (close(p.x, p.y)) return;
  for (const Peer* o : all_peers())
    if (o != this && o->placed_ && !o->dead_ && close(o->body_.x, o->body_.y)) return;
  float q[3];
  if (host_player_ && player_pos(host_player_, q) && close(q[0], q[1])) return;
  for (auto& [id, o] : others_)
    if (player_pos(id, q) && close(q[0], q[1])) return;
  pace_ = v;
  body_.x = on[0], body_.y = on[1], body_.z = h;
  body_.fx = fx, body_.fy = fy;
  body_.speed = v < 2.5f ? kWalkSpeed * v / kWalkPace : kRunSpeed * v / kRunPace;
  body_.gait = v < 2.5f ? 0x08 : 0x00;
}

void Peer::stand() {
  pace_ = 0;
  body_.speed = 0;
  body_.gait = 0x08;
}

// A kill or stun carries its attacker into the victim's place and back out, as the animation does in the game.
void Peer::hit_step(uint64_t now) {
  stand();
  const HitMotion& m = hit_motion_;
  float dx = hit_to_[0] - hit_from_[0], dy = hit_to_[1] - hit_from_[1], d = std::hypot(dx, dy);
  if (!m.reach_ms || d < 0.05f) return;
  uint64_t t = now - hit_at_;
  float s = hit_offset(m, d, t);
  if (m.drop) {
    if (t >= 1030 && !landed_) landed_ = true, send_msgs({rmc_call(0x3007, player_, 41, unhex("010081"))});
    if (t < m.reach_ms) {
      body_.x = hit_from_[0] + dx / d * s, body_.y = hit_from_[1] + dy / d * s;
      body_.z = drop_height(hit_from_[2], hit_to_[2], t);
      return;
    }
  }
  float x = hit_from_[0] + dx / d * s, y = hit_from_[1] + dy / d * s;
  float z = hit_from_[2] + (hit_to_[2] - hit_from_[2]) * std::max(0.0f, std::min(1.0f, s / d)), h;
  if (on_nav_) {
    if (nav_map().height(x, y, z, 1.2f, &h)) z = h;
    else if (t >= m.leave_ms) return;  // no ground there
  }
  body_.x = x, body_.y = y, body_.z = z;
}

// Somebody is about to be in the way: walks round them, on the side that costs less. True when the way is clear or
// has been laid round them; false when there is no room for that.
bool Peer::steer_clear(uint64_t now, float pace, uint32_t prey) {
  if (now - steered_at_ < 150) return steered_;
  steered_at_ = now;
  steered_ = true;
  const float look = std::max(3.5f, pace);
  auto who = crowd_.near_to(body_.x, body_.y, look + 5, now);
  // Civilians on another floor don't matter; their messages don't say which one they are on.
  who.erase(std::remove_if(who.begin(), who.end(), [&](const Passer& p) {
    float h;
    return !nav_map().height(p.x, p.y, body_.z, 1.5f, &h);
  }), who.end());
  for (const Peer* o : all_peers())
    if (o != this && o->placed_ && !o->dead_ && o->player_ != prey && !o->hide_step_ && std::fabs(o->body_.z - body_.z) < 1.5f)
      who.push_back({o->body_.x, o->body_.y, o->body_.fx * o->pace_, o->body_.fy * o->pace_});
  auto add = [&](uint32_t player) {
    float p[3];
    if (player && player != prey && player != player_ && real_player(player) && !hidden_.count(player) && player_pos(player, p) && std::fabs(p[2] - body_.z) < 1.5f)
      who.push_back({p[0], p[1], 0, 0});
  };
  add(host_player_);
  for (auto& o : others_) add(o.first);
  float me[3] = {body_.x, body_.y, body_.z};
  const float* way = &route_[route_i_ * 3];
  size_t points = route_.size() / 3 - route_i_;
  for (size_t k = 0; k < points && route_i_ + k < route_jump_.size(); k++)
    if (route_jump_[route_i_ + k]) points = k;  // only up to where it climbs
  Bump b;
  if (!first_bump(me, way, points, pace, look, who, &b)) return true;
  auto shut = no_way();
  const NavGraph* g = nav_map().graph();
  float best[6], least = 1e9f;
  size_t best_next = 0;
  // Back on the way right behind them, or further on when more people stand there.
  for (float behind : {1.3f, 2.6f}) {
    float back[3] = {me[0], me[1], me[2]}, left = b.at + behind;
    size_t next = 0;
    for (; next < points; next++) {
      const float* w = way + next * 3;
      float d = std::hypot(w[0] - back[0], w[1] - back[1]);
      if (d >= left) {
        for (int i = 0; i < 3; i++) back[i] += (w[i] - back[i]) * left / d;
        break;
      }
      left -= d;
      std::copy(w, w + 3, back);
    }
    for (float side : {-1.0f, 1.0f, -1.5f, 1.5f, -2.2f, 2.2f}) {  // on the right first: two that meet both give way to it
      float p[3] = {b.hit.x - b.uy * side, b.hit.y + b.ux * side, me[2]}, h;
      float off = std::hypot(p[0] - b.x, p[1] - b.y);
      if (off + 0.1f >= least || !nav_map().height(p[0], p[1], p[2], 1.2f, &h)) continue;
      p[2] = h;
      if (!nav_walkable(g, me, p, 0.3f) || !nav_walkable(g, p, back, 0.3f) || nav_shut(&shut, me, p) || nav_shut(&shut, p, back) || nav_map().leaves(me, p)) continue;
      float round[6] = {p[0], p[1], p[2], back[0], back[1], back[2]};
      Bump again;
      if (first_bump(me, round, 2, pace, look + 2, who, &again)) continue;
      least = off, best_next = next;
      std::copy(round, round + 6, best);
    }
    if (least < 1e8f) break;
  }
  if (least > 1e8f) {
    slow_until_ = now + 300;
    return steered_ = false;
  }
  std::vector<float> laid(best, best + 6);
  laid.insert(laid.end(), route_.begin() + long((route_i_ + best_next) * 3), route_.end());
  if (!route_jump_.empty()) {
    std::vector<int> jump(2, 0);
    if (route_i_ + best_next < route_jump_.size()) jump.insert(jump.end(), route_jump_.begin() + long(route_i_ + best_next), route_jump_.end());
    route_jump_.swap(jump);
  }
  route_.swap(laid);
  route_i_ = 0;
  return true;
}

// Says once why a bot has been standing for 5 s, so that one that is stuck can be told from one that waits.
void Peer::note_stall(uint64_t now) {
  bool still = spawned_ && placed_ && on_nav_ && !dead_ && !stun_step_ && !hide_step_ && !climbing_ && !leaping_ && !break_ &&
               std::hypot(body_.x - still_[0], body_.y - still_[1]) < 0.3f;
  if (!still) {
    still_since_ = now, still_told_ = false;
    still_[0] = body_.x, still_[1] = body_.y;
    return;
  }
  if (gun_step_ || blended_) still_since_ = now;  // aiming, or among people who stand
  if (still_told_ || now - still_since_ < 5000) return;
  still_told_ = true;
  float q[3];
  bool seen = player_pos(contract_target_, q);
  LOGI("[bot %s] has stood at %.1f, %.1f for 5 s: %zu of %zu points of its way left, target %08x %.1f m away%s%s%s%s%s", cfg_.name.c_str(),
       body_.x, body_.y, route_.size() / 3 - std::min(route_i_, route_.size() / 3), route_.size() / 3, contract_target_,
       seen ? double(std::hypot(q[0] - body_.x, q[1] - body_.y)) : -1.0, waits_ ? ", waits its turn" : "",
       now < idle_until_ ? ", stands about" : "", shut_ahead(now) ? ", closed gate ahead" : "", chaser_ ? ", chased" : "",
       busy_hitting(now) ? ", attacking" : "");
}

// One movement step. A bot called with `bot come` runs to the host; a bot with a contract goes
// to its target (running while far); the others stroll near the host.
void Peer::nav_step(uint64_t now, float dt) {
  float q[3];
  // The attack or throw animation, or blind in a cloud of smoke: stay where it happens.
  if (busy_hitting(now)) {
    hit_step(now);
    return;
  }
  if (!climbing_ && !leaping_ && !hide_step_ && ((throwing(now) && !throw_knives_) || out_of_action(now) || teleport_step_)) {
    stand();
    return;
  }
  if (charge_at_) {
    charge_step(now, dt);
    return;
  }
  if (gun_step_ == 1) {
    if (player_pos(gun_victim_, q)) face(q[0] - body_.x, q[1] - body_.y, dt);
    stand();
    return;
  }
  if (hide_step_) {
    hide_step(now);
    return;
  }
  if (climbing_) {
    if (!drop_kill(now) && !grab_kill(now)) climb_step(now);
    return;
  }
  if (leaping_) {
    leap_step(dt);
    return;
  }
  bool flee = chaser_ && player_pos(chaser_, q);
  if (!chaser_) faced_ = 0;
  if (flee && stands_ground(now, q)) flee = false, counter_ = chaser_, counter_until_ = stand_until_;
  bool come = !flee && now < coming_until_ && player_pos(host_player_, q);
  if (now < revive_until_ && !flee) {  // kneeling by a teammate
    stand();
    return;
  }
  if (now < aim_until_ && !flee && !come) {
    face(aim_[0], aim_[1], dt);
    stand();
    return;
  }
  pick_counter(now);
  pick_finish(now);
  if (finish_ && (flee || come || counter_)) finish_ = 0;
  pick_revive(now, flee || come || counter_ || finish_);
  // Whom to go up to: a pursuer to stun, else a body to finish, else a teammate to help up, else the target.
  if (float at[3]; chaser_ && player_pos(chaser_, at)) drifts_[chaser_].see(at, now);
  uint32_t prey = counter_ ? counter_ : finish_ ? finish_ : revive_ ? revive_ : contract_target_ ? contract_target_ : stalked_;
  bool direct = counter_ || finish_ || revive_;
  if (float at[3]; prey && player_pos(prey, at)) drifts_[prey].see(at, now);
  bool hunt = !flee && !come && (finish_ || player_pos(prey, q));
  if (auto it = decoys_.find(prey); hunt && !direct && it != decoys_.end() && it->second) {
    // Close to it everybody sees that it is only a civilian.
    float w[3];
    if (!player_pos(it->second, w) || std::hypot(w[0] - body_.x, w[1] - body_.y) < 2.5f) it->second = 0;
    else std::copy(w, w + 3, q);
  }
  // Killed or stunned: nothing to stand and wait for beside it.
  if (auto d = down_until_.find(prey); hunt && !direct && d != down_until_.end() && now + 1500 < d->second) hunt = false;
  if (finish_) {
    const Spot& b = fallen_[finish_].body.at;
    q[0] = b.x, q[1] = b.y, q[2] = b.z;
  }
  if (hunt && !direct && body_.z - q[2] > 3 && drop_kill(now)) return;  // it stands right below us
  bool run = false;
  float work[3];
  ArtifactJob job = come ? ArtifactJob::None : artifact_work(now, work);
  if (job == ArtifactJob::Bring) flee = hunt = false;
  if (escort_ && hunt && !direct && !guards(prey, q, now)) hunt = false;
  if (no_compass_ && hunt && !direct && !looks_for(prey, q, now)) hunt = false;
  if (job != ArtifactJob::None && hunt && !direct) {
    // Beside our own artifact the compass is no help: only a target we can see, or just saw.
    const float* home = artifact(true)->home;
    float d = std::hypot(q[0] - body_.x, q[1] - body_.y);
    const uint32_t holder = artifact(true)->state.holder;
    if (gives_away(prey, q, std::hypot(home[0] - q[0], home[1] - q[1]) < 5, now) || holder == prey) prey_seen_ = now;
    // Not halfway across the map after one who got away: that's what others wait for.
    if (job == ArtifactJob::Guard && holder != prey && std::hypot(home[0] - q[0], home[1] - q[1]) > 32) hunt = false;
    if (std::hypot(home[0] - body_.x, home[1] - body_.y) < kArtifactJam && now - prey_seen_ > 5000) hunt = false;
    // A thief only turns aside for somebody close by, or for who has our artifact.
    if (job == ArtifactJob::Steal && d > 15 && artifact(true)->state.holder != prey) hunt = false;
  }
  if (flee || come || direct || job == ArtifactJob::Bring) checking_ = false;
  else consider_spots(now);
  auto lost = hidden_.find(prey);
  bool searching = hunt && !checking_ && lost != hidden_.end() && !lost->second.saw &&
                   std::hypot(q[0] - body_.x, q[1] - body_.y) < 12;
  if (checking_) {
    chasing_ = false;
    run = true;
    float d = std::hypot(check_.x - body_.x, check_.y - body_.y);
    bool done = route_i_ * 3 >= route_.size();
    if (!muted(now) && (d < 2.2f || (done && d < 4))) {
      jump_in(now);
      return;
    }
    if (done && now - goal_at_ >= 1000) {
      goal_at_ = now;
      float c[3] = {check_.x, check_.y, check_.z};
      if (now > check_until_ || !nav_go(c)) checking_ = false;
    }
  } else if (searching) {
    // The target is hiding close by, but this bot didn't see where: look around.
    chasing_ = false;
    if (route_i_ * 3 >= route_.size() && now - goal_at_ >= 1500) {
      goal_at_ = now;
      float p[3];
      for (int i = 0; i < 300; i++) {
        if (!nav_map().random_point(seed_, p)) break;
        if (std::hypot(p[0] - q[0], p[1] - q[1]) > 15 || std::hypot(p[0] - body_.x, p[1] - body_.y) < 4) continue;
        nav_go(p);
        break;
      }
    }
  } else if (flee) {
    chasing_ = false;
    run = true;
    bool done = route_i_ * 3 >= route_.size();
    if (hiding_) {
      float d = std::hypot(check_.x - body_.x, check_.y - body_.y);
      if (!muted(now) && (d < 2.2f || (done && d < 4))) {
        hiding_ = false;
        if (!in_view(q)) {
          tucked_ = true;
          LOGI("[bot %s] hides at %.1f %.1f", cfg_.name.c_str(), check_.x, check_.y);
          jump_in(now);
          return;
        }
        done = true, goal_at_ = 0;  // its pursuer would see it: run on
        route_.clear();
        route_i_ = 0;
      } else if (done) {
        hiding_ = false;
      }
    }
    if (!done && now - dodged_at_ >= 700) {
      dodged_at_ = now;
      if (runs_into(q)) {  // it cuts us off
        hiding_ = false;
        done = true, goal_at_ = 0;
        LOGI("[bot %s] turns away from its pursuer, who is in its way", cfg_.name.c_str());
      } else if (!hiding_ && now - hide_tried_ >= 3000 && !in_view(q) && std::hypot(q[0] - body_.x, q[1] - body_.y) > 8) {
        hide_tried_ = now;  // out of its sight: the moment to disappear
        if (roll(my_skill().hide)) done = nav_hide(q) ? false : done;
        // Or among people, as long as it doesn't come round the corner.
        if (!hiding_ && roll(my_skill().stealth) && mingle(now, body_.x, body_.y, 9)) mingle_until_ = now + 12000;
      }
    }
    if (now < mingle_until_ && !hiding_) {
      if (in_view(q) || !mingle(now, body_.x, body_.y, 5)) mingle_until_ = 0, done = true;
      else run = false, done = false;
    }
    if (done && now - goal_at_ >= 500) nav_flee(now, q);
  } else if (come || hunt) {
    float d = std::hypot(q[0] - body_.x, q[1] - body_.y);
    // A pursuer that walks up to us needn't be met: players stop, often with their back to it, and turn at the last moment.
    if (counter_ && prey == counter_ && d > 2.2f && d < 9 && !in_our_smoke(counter_)) {
      const Drift& m = drifts_[counter_];
      if (m.known(now) && m.pace() > 0.8f && m.vx() * (body_.x - q[0]) + m.vy() * (body_.y - q[1]) > 0.8f * m.pace() * d) {
        route_.clear(), route_i_ = 0;
        if (d < 3.5f) face(q[0] - body_.x, q[1] - body_.y, dt);
        running_ = false;
        stand();
        return;
      }
    }
    // Bots after the same player stop in a row, not inside each other.
    float stop = (attacks() && !come) || direct ? 1.2f : 2.5f;
    // Two at a time are enough for one target. The others stroll about near it until it is their turn.
    int closer = 0;
    if (!come && !direct && !focus_)
      for (const Peer* o : all_peers())
        if (o != this && o->placed_ && !o->dead_ && o->chasing_ && !o->stun_step_ && o->contract_target_ == prey) {
          float od = std::hypot(o->body_.x - q[0], o->body_.y - q[1]) + (o->waits_ ? 3.0f : 0.0f), md = d + (waits_ ? 3.0f : 0.0f);
          closer += od < md || (od == md && o->cfg_.pid < cfg_.pid);
        }
    // One that may not attack doesn't stand in front of its target either.
    bool waits = (closer >= 2 || (!attacks() && !come && !direct)) && d < (waits_ ? 24.0f : 16.0f);
    if (waits != waits_) waits_ = waits, route_.clear(), route_i_ = 0, goal_at_ = 0;
    if (waits_) {
      chasing_ = true;
      if (now < mingle_until_ || (route_i_ * 3 >= route_.size() && roll(my_skill().stealth / 2) && mingle(now, q[0], q[1], 14))) {
        if (now >= mingle_until_) roll(1), mingle_until_ = now + 8000 + (seed_ >> 16) % 8000;
        if (!mingle(now, q[0], q[1], 16)) mingle_until_ = 0;
      } else if (route_i_ * 3 >= route_.size() && now >= wait_until_) {
        float p[3];
        for (int i = 0; i < 300; i++) {
          if (!nav_map().random_point(seed_, p)) break;
          float r = std::hypot(p[0] - q[0], p[1] - q[1]);
          if (r < 7 || r > 18 || std::hypot(p[0] - body_.x, p[1] - body_.y) < 4) continue;
          nav_go(p);
          break;
        }
        roll(1);
        wait_until_ = now + 5000 + (seed_ >> 16) % 3000;  // the walk and a rest at its end
      }
    }
    for (const Peer* o : all_peers())
      if (!direct && o != this && o->placed_ && !o->dead_ && o->chasing_ && o->contract_target_ == prey &&
          // ... only where they come from the same side
          (o->body_.x - q[0]) * (body_.x - q[0]) + (o->body_.y - q[1]) * (body_.y - q[1]) >
              0.6f * d * std::hypot(o->body_.x - q[0], o->body_.y - q[1]) &&
          (focus_ ? std::hypot(o->body_.x - q[0], o->body_.y - q[1]) + 0.3f < d : o->cfg_.pid < cfg_.pid) &&
          std::hypot(o->goal_[0] - q[0], o->goal_[1] - q[1]) < 6)
        stop += 1.3f;
    if (!waits_ && d < stop && std::fabs(q[2] - body_.z) < (nav_map().levels() ? 1.7f : 3.0f)) {  // there: stand and face them
      if (come) coming_until_ = 0;
      route_.clear();
      route_i_ = 0;
      if (d > 0.3f) face(q[0] - body_.x, q[1] - body_.y, dt);
      stand();
      return;
    }
    // Running gives a pursuer away: only out of the target's view, or when it runs off right in front of us.
    // One that takes no care (the stealth dial) runs all the way, and is easy to notice.
    if (now - careful_at_ > 10000) careful_at_ = now, careful_ = roll(my_skill().stealth * 2);
    bool seen = !come && !finish_ && careful_ && target_sees(prey, q), far = d > (running_ ? 20.0f : 30.0f);
    run = come     ? d > 8
          : direct ? d > 2
                   : (!careful_ && attacks() && d > 3) || (far && !seen) ||
                         (attacks() && d > 3 && runs(prey) && in_view(q) && (!seen || d < 8)) ||
                         (focus_ && attacks() && d > 3 && real_player(prey));
    // The last metres: walking right up to somebody who watches gets one stunned, so often in a rush.
    if (!come && !direct && attacks()) {
      if (burst_prey_ != prey || now - burst_at_ > 25000) {
        burst_prey_ = prey, burst_at_ = now;
        burst_from_ = roll(60) ? 3.5f + float((seed_ >> 16) % 300) / 100 : 0;
      }
      if (d < burst_from_ && std::fabs(q[2] - body_.z) < 1.5f && in_view(q)) run = true;
    }
    // Now and then a stop to look round, as players do a lot: a longer one beside others who stand there, else only for a
    // moment, since alone in the street it soon looks stuck.
    if (!come && !direct && !focus_ && !run && d > 5 && d < 40 && now - idle_at_ > 7000) {
      idle_at_ = now;
      bool company = false;
      for (auto& p : crowd_.near_to(body_.x, body_.y, 3.5f, now)) company |= p.vx == 0 && p.vy == 0;
      if (roll(company ? 60 : 35)) roll(1), idle_until_ = now + (company ? 2000 + (seed_ >> 16) % 5000 : 700 + (seed_ >> 16) % 1300);
    }
    if (waits_) run = false;
    if (now < idle_until_ && !run) {
      stand();
      return;
    }
    // In its view, but with people who go the same way: with them, until it is near.
    if (!come && !direct && !focus_ && !waits_ && seen && !run && d > 8 && d < 25 && route_jump_.empty() && mingle(now, body_.x, body_.y, 7, q[0] - body_.x, q[1] - body_.y)) {
      chasing_ = true;
      goal_at_ = 0;
    } else {
    // Plan again when the target has moved off the end of the route, at most once a second.
    float moved = std::hypot(q[0] - goal_[0], q[1] - goal_[1]) + (std::fabs(q[2] - goal_[2]) > 1.5f ? 100.0f : 0.0f);  // or up or down
    bool done = route_i_ * 3 >= route_.size();
    if (climb_next_ && climb_to_ != prey) climb_next_.reset(), done = true;
    if (!waits_ && !climb_next_ && now - goal_at_ >= 1000 && (done || moved > std::max(2.0f, d * 0.15f) || !chasing_)) {
      goal_at_ = now;
      if (come || direct ? nav_go(q) : nav_approach(q, prey)) goal_[0] = q[0], goal_[1] = q[1], goal_[2] = q[2];
      if (!come && !direct && !focus_ && d > 15 && route_jump_.empty() && std::fabs(q[2] - body_.z) < 3) go_climb(now, nullptr, q);
    }
    }
    chasing_ = true;
  } else if (job != ArtifactJob::None) {
    if (chasing_) route_.clear(), route_i_ = 0, goal_at_ = 0;
    chasing_ = false;
    if (artifact_step(now, job, work, dt, &run)) {
      stand();
      return;
    }
  } else {
    if (chasing_) route_.clear(), route_i_ = 0, goal_at_ = 0;
    chasing_ = false;
    bool done = route_i_ * 3 >= route_.size();
    bool still = false;
    if (prize_step(now, &run) || chest_step(now, &run, &still) || escort_step(now, &run, &still)) {
      if (still) {
        running_ = false;
        stand();
        return;
      }
    } else if (now < mingle_until_ && mingle(now, body_.x, body_.y, 10)) {
      if (route_.empty()) {  // among people who stand
        running_ = false;
        stand();
        return;
      }
    } else if (now >= mingle_next_ && roll(my_skill().stealth) && mingle(now, body_.x, body_.y, done ? 20 : 14)) {
      roll(1);  // people come by: some of the way with them
      mingle_until_ = now + 12000 + (seed_ >> 16) % 25000, mingle_next_ = mingle_until_ + 10000;
    } else if ((done && now - goal_at_ > 1500) || now - goal_at_ > 60000) {
      nav_new_goal(now);
    }
    if (now >= mingle_next_) mingle_next_ = now + 2000;
  }
  running_ = run;
  if (climb_next_) {
    const float* f = climb_next_->from;
    if (come || checking_ || (hunt && climb_to_ != prey) || (!hunt && climb_to_)) {
      climb_next_.reset();
    } else if (std::hypot(f[0] - body_.x, f[1] - body_.y) < 0.15f && std::fabs(f[2] - body_.z) < 1) {
      climbing_ = climb_next_;
      climb_next_.reset();
      tried_.insert(climbing_.get());
      climb_at_ = now;
      climb_i_ = 0;
      route_.clear();
      route_i_ = 0;
      LOGI("[bot %s] climbing at %.1f, %.1f, as a player did", cfg_.name.c_str(), f[0], f[1]);
      climb_step(now);
      return;
    } else if (route_i_ * 3 >= route_.size()) {
      climb_next_.reset();
    }
  }
  if (route_i_ * 3 >= route_.size()) {
    stand();
    return;
  }
  if (top_pace(now) > 0 && !shut_ahead(now) && no_headway(now)) {
    find_other_way(now, "gets nowhere");
    stand();
    return;
  }
  float heading = std::max(pace_, run ? kRunPace : kWalkPace);
  if (!steer_clear(now, heading, hunt ? prey : 0)) {
    // No room to go round: another bot goes first (for a moment, so nobody blocks for good); among civilians it
    // slows down and squeezes past, as players do.
    bool blocked = false;
    for (const Peer* o : all_peers()) {
      if (o == this || !o->placed_ || o->dead_ || o->cfg_.pid > cfg_.pid) continue;
      float dx = o->body_.x - body_.x, dy = o->body_.y - body_.y;
      blocked |= std::hypot(dx, dy) < 1.2f && dx * body_.fx + dy * body_.fy > 0 && std::fabs(o->body_.z - body_.z) < 2;
    }
    if (now - blocked_at_ > 6000) blocked_at_ = 0;
    if (blocked && !blocked_at_) blocked_at_ = now;
    if (blocked && now - blocked_at_ < 800) {
      stand();
      return;
    }
  }
  if (shut_ahead(now)) {
    // Closed just now, in front of us: look for another way, else wait.
    if (route_.size() >= 3 && now - shut_try_ >= 1500) {
      shut_try_ = now;
      float end[3];
      std::copy(route_.end() - 3, route_.end(), end);
      nav_go(end);
    }
    stand();
    return;
  }
  float top = top_pace(now);
  bool limping = knifed_step_ && top < kWalkPace;
  if (limping) run = false;  // firecrackers only blind: they slow nobody down
  bool sprint = run && (flee || (hunt && runs(prey)));
  float want = std::min(top, sprint ? kSprintPace : run ? kRunPace : kWalkPace);
  if (!sprint) {
    // Slow down in time for the end of the way.
    float rest = 0, x = body_.x, y = body_.y;
    for (size_t i = route_i_; i * 3 < route_.size() && rest < 3; i++) {
      rest += std::hypot(route_[i * 3] - x, route_[i * 3 + 1] - y);
      x = route_[i * 3], y = route_[i * 3 + 1];
    }
    want = std::min(want, std::max(0.8f, std::sqrt(2 * 5.0f * rest)));
  }
  if (now - mingle_at_ < 600 && mingle_pace_ > 0 && !run) want = std::min(want, mingle_pace_);
  if (now < slow_until_ && !flee) want = std::min(want, 1.0f);
  if (top <= 0) pace_ = 0;
  if (muted(now)) want *= kMutedSpeed;
  pace_ = std::min(top, change_speed(pace_, want, dt));
  float left = pace_ * dt;
  const std::vector<NavShut> shut = shut_places();
  while (left > 1e-4f && route_i_ * 3 < route_.size()) {
    const float* w = &route_[route_i_ * 3];
    float dx = w[0] - body_.x, dy = w[1] - body_.y, d = std::hypot(dx, dy);
    if (route_i_ < route_jump_.size() && route_jump_[route_i_]) {
      if (limping) break;
      leaping_ = true;
      leap_s_ = 0;
      hop_.reset();
      if (route_jump_[route_i_] >= 2) {
        size_t i = size_t(route_jump_[route_i_] - 2);
        if (i >= nav_map().graph()->hops.size()) {  // the map was read again
          leaping_ = false;
          route_.clear(), route_jump_.clear(), route_i_ = 0;
          return;
        }
        if (auto& up = nav_map().graph()->hops[i]; (up.kind != NavHop::Leap && up.by_object() && !lift_free(up.lift, now)) || (up.kind == NavHop::Leap && !hay_free(up))) {
          leaping_ = false;  // somebody is on its rope, round its corner or in the hay: a moment
          stand();
          return;
        }
        hop_ = nav_map().graph()->hops[i];
        hop_said_ = 0, hop_air_ = hop_beam_ = false;
      }
      leap_from_[0] = body_.x, leap_from_[1] = body_.y, leap_from_[2] = body_.z;
      std::copy(w, w + 3, leap_to_);
      route_i_++;
      if (hop_ && hop_->kind == NavHop::Drop) fit_drop(*hop_);
      leap_step(dt * std::min(1.0f, left / (kWalkPace * dt)));
      return;
    }
    if (d < 0.02f) {
      route_i_++;
      continue;
    }
    // Short sub-steps, each put on the ground: ramps and stairs are not straight between corners.
    float s = std::min({left, d, 0.2f});
    face(dx, dy, s / std::max(0.5f, pace_));
    float me[3] = {body_.x, body_.y, body_.z}, on[3] = {me[0] + dx / d * (s + 0.3f), me[1] + dy / d * (s + 0.3f), me[2]};
    if (std::any_of(shut.begin(), shut.end(), [&](const NavShut& g) { return nav_through(g, me, on); })) {
      stand();  // up against a closed gate; shut_ahead looks for another way
      return;
    }
    float h;
    if (nav_map().solids_known()) {
      // The navmesh lets us through, but is there a wall? Once met it is known, and passed only if there is no other way.
      float eye[3] = {me[0], me[1], me[2] + 1.1f}, next[3] = {me[0] + dx / d * (s + 0.15f), me[1] + dy / d * (s + 0.15f), me[2]};
      if (nav_map().height(next[0], next[1], next[2], 1.2f, &h)) next[2] = h;
      auto& met = walls_met();
      float chest[3] = {next[0], next[1], next[2] + 1.1f}, n[3];
      if (nav_map().blocked(eye, chest, n) && std::none_of(met.begin(), met.end(), [&](const NavShut& o) { return nav_through(o, me, next); })) {
        // All of that wall, to both sides, or it would be met again a step further on.
        float tx = -n[1], ty = n[0], l = std::hypot(tx, ty), ends[2] = {0, 0};
        if (l > 0.1f) tx /= l, ty /= l;
        else tx = -dy / d, ty = dx / d;
        for (int side = 0; side < 2; side++)
          for (float k = 0.4f; k <= 15; k += 0.4f) {
            float by = side ? k : -k, a[3] = {eye[0] + tx * by, eye[1] + ty * by, eye[2]}, b[3] = {chest[0] + tx * by, chest[1] + ty * by, chest[2]};
            if (!nav_map().blocked(a, b)) break;
            ends[side] = by;
          }
        float mx = (me[0] + next[0]) / 2, my = (me[1] + next[1]) / 2;
        NavShut wall{mx, my, me[2], 0};
        wall.wall[0] = mx + tx * (ends[0] - 0.1f), wall.wall[1] = my + ty * (ends[0] - 0.1f);
        wall.wall[2] = mx + tx * (ends[1] + 0.1f), wall.wall[3] = my + ty * (ends[1] + 0.1f);
        wall.h = 2;
        met.push_back(wall);
        LOGI("[bot %s] meets a wall at %.1f, %.1f, %.1f, %.1f m long: looks for another way", cfg_.name.c_str(), double(mx), double(my), double(me[2]),
             double(ends[1] - ends[0]));
        plan_again();
        stand();
        return;
      }
    }
    body_.x += dx / d * s, body_.y += dy / d * s;
    float z = body_.z + (w[2] - body_.z) * s / d;
    if (nav_map().height(body_.x, body_.y, body_.z, 1.2f, &h))
      body_.z += std::max(-0.15f, std::min(0.15f, h - body_.z));  // a high step is climbed over a few frames
    else
      body_.z = z;
    left -= s;
    pass_breakers(now, run);
  }
  // Players' games send what the player asks for, also while an animation holds the body back.
  body_.speed = sprint ? kSprintSpeed : run ? kRunSpeed : limping ? 0.185f : kWalkSpeed;
  body_.gait = sprint ? 0x04 : run ? 0x00 : 0x08;
}

// Who steps off an edge comes down 1 to 2 m out from it. The players' games draw that arc by themselves, so a landing right
// at the foot of the wall would look like a body that hangs in the air and then snaps down.
void Peer::fit_drop(NavHop& p) {
  const float dx = p.to[0] - p.from[0], dy = p.to[1] - p.from[1], across = std::hypot(dx, dy);
  if (across < 0.05f || p.from[2] - p.to[2] <= 1 || (across > 1.5f && across < 2.5f)) return;
  const NavGraph* g = nav_map().graph();
  const std::vector<NavShut> shut = shut_places();
  const bool more = route_i_ * 3 < route_.size() && !(route_i_ < route_jump_.size() && route_jump_[route_i_]);
  for (float d : {1.7f, 1.5f, 1.3f, 1.1f}) {
    if (d <= across && across <= 1.5f) return;
    float on[3] = {p.from[0] + dx / across * d, p.from[1] + dy / across * d, p.to[2]};
    if (!nav_map().height(on[0], on[1], on[2], 0.5f, &on[2]) || !nav_walkable(g, p.to, on, 0.2f) || nav_shut(&shut, p.to, on) || nav_map().leaves(p.to, on)) continue;
    const float over[3] = {on[0], on[1], p.from[2] + 0.8f}, chest[3] = {on[0], on[1], on[2] + 0.8f}, edge[3] = {p.from[0], p.from[1], p.from[2] + 0.8f};
    if (nav_map().blocked(edge, over) || nav_map().blocked(over, chest)) continue;
    if (across > 1.5f) {  // nearer than planned: it walks the rest
      route_.insert(route_.begin() + long(route_i_ * 3), p.to, p.to + 3);
      if (!route_jump_.empty()) route_jump_.insert(route_jump_.begin() + long(std::min(route_i_, route_jump_.size())), 0);
    } else if (more && !nav_walkable(g, on, &route_[route_i_ * 3], 0.2f)) {
      continue;
    }
    std::copy(on, on + 3, p.to);
    return;
  }
}

// ---- climbs learned from players ----

std::string Peer::climb_dir_;

static std::string climb_file(const std::string& dir) {
  return (std::filesystem::path(dir) / nav_map().name).string();
}

static bool same_climb(const std::vector<std::shared_ptr<const LearnedClimb>>& known, const LearnedClimb& c) {
  for (auto& k : known)
    if (std::hypot(k->from[0] - c.from[0], k->from[1] - c.from[1]) < 1.5f &&
        std::hypot(k->to[0] - c.to[0], k->to[1] - c.to[1]) < 1.5f)
      return true;
  return false;
}

// Shared by all bots, one list per map: those that come with the server, and those players here showed them. Kept in <data_dir>/climbs, in a file named like the map's navmesh dump.
static std::vector<std::shared_ptr<const LearnedClimb>>& learned_climbs(const std::string& dir) {
  static std::map<std::string, std::vector<std::shared_ptr<const LearnedClimb>>> maps;
  auto [it, first] = maps.try_emplace(nav_map().path());
  if (first) {
    std::string text = learned_before(nav_map().world());
    if (!dir.empty()) {
      std::ifstream f(climb_file(dir), std::ios::binary);
      text.append(std::istreambuf_iterator<char>(f), {});
    }
    auto straight = [](const float* a, const float* b) {
      return nav_map().graph() && nav_walkable(nav_map().graph(), a, b, 0.2f);
    };
    for (auto& c : read_climbs(text))
      if (tidy_climb(&c, straight); worth_climbing(c) && !same_climb(it->second, c)) it->second.push_back(std::make_shared<LearnedClimb>(c));
    if (!it->second.empty()) LOGI("[bot] %zu climbs known on this map from before", it->second.size());
  }
  return it->second;
}

void Peer::watch_climb(uint32_t player, float x, float y, float z) {
  if (!learn_climbs_ || !on_nav_) return;
  LearnedClimb c;
  if (!watches_[player].on_position(now_, x, y, z, nav_map().on_main(x, y, z), &c)) return;
  tidy_climb(&c, [](const float* a, const float* b) { return nav_walkable(nav_map().graph(), a, b, 0.2f); });
  if (!worth_climbing(c)) return;
  auto& known = learned_climbs(climb_dir_);
  if (same_climb(known, c) || known.size() >= 200) return;
  known.push_back(std::make_shared<LearnedClimb>(c));
  if (!climb_dir_.empty()) {
    std::error_code ec;
    std::filesystem::create_directories(climb_dir_, ec);
    std::ofstream f(climb_file(climb_dir_), std::ios::app | std::ios::binary);
    f << climb_text(c);
    if (!f) LOGW("[bot %s] could not save the climb in %s", cfg_.name.c_str(), climb_dir_.c_str());
  }
  LOGI("[bot %s] learned a climb from %.1f, %.1f to %.1f, %.1f: %.0f m up, %.0f s (%zu known)", cfg_.name.c_str(),
       c.from[0], c.from[1], c.to[0], c.to[1], double(c.top - c.from[2]), c.ms() / 1000.0, known.size());
  if (!contract_target_ && !chaser_ && !climbing_ && !leaping_) route_.clear(), route_i_ = 0;  // try it next
}

// Picks a learned climb and goes to its start, when the way over the roofs is worth it. Fleeing: one it reaches first
// and that ends far from whoever is after it. After a target: one that gets it there clearly sooner than the street.
// Strolling (seldom): one that leads somewhere, first those it hasn't tried yet. The `climbs` dial says how willing
// it is; no bot climbs again soon, and no two take the same one shortly after each other.
bool Peer::go_climb(uint64_t now, const float* away_from, const float* toward) {
  if (!learn_climbs_ || (climbed_at_ && now - climbed_at_ < (away_from ? 25000u : 60000u))) return false;
  if ((away_from || toward) && now - climb_asked_ < 8000) return false;
  climb_asked_ = now;
  if ((away_from || toward) && !roll(my_skill().climbs)) return false;
  auto length = [&]() {
    float l = 0, x = body_.x, y = body_.y;
    for (size_t k = size_t(route_i_) * 3; k + 2 < route_.size(); k += 3) l += std::hypot(route_[k] - x, route_[k + 1] - y), x = route_[k], y = route_[k + 1];
    return l;
  };
  roll(1);
  bool any = (seed_ >> 16) % 4 == 0;
  float street_s = toward ? length() / kWalkPace : 0, best_s = 0.75f * street_s;
  std::shared_ptr<const LearnedClimb> best;
  float near_by = away_from ? 20.0f : my_skill().climbs >= 100 ? 60.0f : 40.0f;
  static std::map<const LearnedClimb*, uint64_t> taken;  // when a bot last set out for it
  for (auto& c : learned_climbs(climb_dir_)) {
    if (auto t = taken.find(c.get()); t != taken.end() && now - t->second < 120000) continue;
    float d = std::hypot(c->from[0] - body_.x, c->from[1] - body_.y);
    if (d > near_by || (no_compass_ && !(nav_map().playable(c->from[0], c->from[1], c->from[2]) && nav_map().playable(c->to[0], c->to[1], c->to[2])))) continue;
    if (toward) {
      float s = (d + std::hypot(c->to[0] - toward[0], c->to[1] - toward[1])) * 1.2f / kWalkPace + float(c->ms()) / 1000;
      if (s < best_s) best_s = s, best = c;
      continue;
    }
    if (away_from) {
      if (d + 3 > std::hypot(c->from[0] - away_from[0], c->from[1] - away_from[1]) ||
          std::hypot(c->to[0] - away_from[0], c->to[1] - away_from[1]) < 15)
        continue;
    } else {
      if (!any && tried_.count(c.get())) continue;
      if (my_skill().climbs < 100 && std::hypot(c->to[0] - c->from[0], c->to[1] - c->from[1]) < 6 && std::fabs(c->to[2] - c->from[2]) < 2.5f) continue;
      if (near_ > 0 && std::hypot(c->to[0] - host_pos_.x, c->to[1] - host_pos_.y) > near_ + 20) continue;
    }
    near_by = d, best = c;
  }
  auto old = route_;
  auto old_jump = route_jump_;
  auto old_i = route_i_;
  if (!best || !nav_go(best->from) || (toward && (length() + 1) / kWalkPace + float(best->ms()) / 1000 > 0.9f * street_s)) {
    route_ = old, route_jump_ = old_jump, route_i_ = old_i;
    return false;
  }
  // To the very spot, not only to the ground nearest to it.
  const float* end = route_.size() >= 3 ? &route_[route_.size() - 3] : nullptr;
  if (route_jump_.empty() && end && std::hypot(end[0] - best->from[0], end[1] - best->from[1]) < 1.5f)
    route_.insert(route_.end(), best->from, best->from + 3);
  climb_next_ = best;
  climb_to_ = toward ? contract_target_ : 0;
  taken[best.get()] = now;
  climbed_at_ = now;
  LOGI("[bot %s] takes the climb at %.1f, %.1f %s", cfg_.name.c_str(), best->from[0], best->from[1],
       away_from ? "to get away" : toward ? "as a short cut to its target" : "on a stroll");
  return true;
}

void Peer::climb_step(uint64_t now) {
  const auto c = climbing_;
  uint32_t at = uint32_t(now - climb_at_);
  // The messages that are due, with our own times and numbers.
  std::vector<std::vector<uint8_t>> out;
  for (; climb_i_ < c->steps.size() && c->steps[climb_i_].ms <= at; climb_i_++) {
    const ClimbStep& s = c->steps[climb_i_];
    if (s.method == 41) {
      out.push_back(rmc_call(0x3007, player_, 41, s.args));
    } else if (s.method == 21) {
      out.push_back(transition(s.args[6], session_time(now), {s.args.begin() + 12, s.args.end()}));
    } else if (s.method == 22) {
      std::vector<uint8_t> a;
      put32(a, uint32_t(session_time(now) * 1000.0f));
      put32(a, 0);
      uint32_t hit;
      std::memcpy(&hit, &hit_time_, 4);
      put32(a, hit);
      a.push_back(transitions_++);
      a.insert(a.end(), s.args.begin() + 13, s.args.end());
      transition_at_ = session_time(now);
      out.push_back(rmc_call(0x807, player_, 22, a));
    }
  }
  if (!out.empty()) send_msgs(out);
  // Where the player was at this moment.
  const ClimbStep *a = nullptr, *b = nullptr;
  for (auto& s : c->steps) {
    if (s.method) continue;
    if (s.ms <= at) a = &s;
    else if (!b) b = &s;
  }
  float ox = body_.x, oy = body_.y;
  if (!a && b) {
    float f = b->ms ? float(at) / b->ms : 1;
    body_.x = c->from[0] + (b->x - c->from[0]) * f, body_.y = c->from[1] + (b->y - c->from[1]) * f;
    body_.z = c->from[2] + (b->z - c->from[2]) * f;
  } else if (a) {
    float f = b && b->ms > a->ms ? float(at - a->ms) / (b->ms - a->ms) : 0;
    const ClimbStep& e = b ? *b : *a;
    body_.x = a->x + (e.x - a->x) * f, body_.y = a->y + (e.y - a->y) * f, body_.z = a->z + (e.z - a->z) * f;
    float pace = b && b->ms > a->ms ? std::hypot(e.x - a->x, e.y - a->y) * 1000.0f / (b->ms - a->ms) : 0;
    climb_ground_ = a->ground;
    body_.speed = pace > 3 ? kRunSpeed : pace > 0.3f ? kWalkSpeed : 0;
    body_.gait = pace > 3 ? 0x00 : 0x08;
  }
  if (!a) climb_ground_ = false;
  float dx = body_.x - ox, dy = body_.y - oy, d = std::hypot(dx, dy);
  if (d > 0.02f) body_.fx = dx / d, body_.fy = dy / d;
  if (climb_i_ >= c->steps.size()) {
    climbing_.reset();
    goal_at_ = 0;
  }
}

// ---- climbing and freerunning ----

// The navmesh says where a climb, jump or drop starts and ends, not what lies between. No recording has a
// climb either, so the paces are guesses and the bot is sent as running: a climb goes to the wall, up
// it, and over the edge; a drop over the edge, then down; a jump in an arc.
void Peer::leap_step(float dt) {
  if (hop_) {
    hop_step(dt);
    return;
  }
  const float kUpPace = 2.5f, kDownPace = 7.0f;
  float dx = leap_to_[0] - leap_from_[0], dy = leap_to_[1] - leap_from_[1], dz = leap_to_[2] - leap_from_[2];
  float across = std::hypot(dx, dy), high = std::fabs(dz);
  bool level = high < 0.6f;
  float edge = dz > 0 ? 0.6f : 0.4f;  // how far across the wall is
  float t1 = level ? 0 : across * edge / kRunPace, t2 = level ? 0 : high / (dz > 0 ? kUpPace : kDownPace);
  float t3 = (level ? across : across * (1 - edge)) / kRunPace;
  leap_s_ += dt;
  float s = std::min(leap_s_, t1 + t2 + t3), f, h;
  if (level) {
    f = t3 > 0 ? s / t3 : 1;
    h = f * dz + 0.6f * across * f * (1 - f);
  } else if (s < t1) {
    f = edge * s / t1, h = 0;
  } else if (s < t1 + t2) {
    f = edge, h = dz * (s - t1) / t2;
  } else {
    f = t3 > 0 ? edge + (1 - edge) * (s - t1 - t2) / t3 : 1, h = dz;
  }
  body_.x = leap_from_[0] + dx * f;
  body_.y = leap_from_[1] + dy * f;
  body_.z = leap_from_[2] + h;
  if (across > 0.05f) body_.fx = dx / across, body_.fy = dy / across;
  body_.speed = kRunSpeed;
  body_.gait = 0x00;
  if (leap_s_ >= t1 + t2 + t3) {
    leaping_ = false;
    body_.x = leap_to_[0], body_.y = leap_to_[1], body_.z = leap_to_[2];
  }
}

// Over a hop, as the recorded players got over theirs: up a wall with the messages of a run up (always the same ones;
// only the place of the hands, in cm, and the way to the wall differ), down and across with those of a landing.
// Lifts take one at a time. Shared by all bots: when each was last cut loose, by bots or by players.
static std::map<uint32_t, uint64_t>& lifts_used() {
  static std::map<uint32_t, uint64_t> used;
  return used;
}

void Peer::use_lift(uint32_t lift, uint64_t now) { lifts_used()[lift] = now; }

bool Peer::lift_free(uint32_t lift, uint64_t now) {
  auto it = lifts_used().find(lift);
  return it == lifts_used().end() || now < it->second || now - it->second > 3000;
}

static float far_from(const HidingSpot& s, float x, float y) { return std::hypot(s.x - x, s.y - y); }

// Nobody else on the beam or in the hay below it.
bool Peer::hay_free(const NavHop& leap) const {
  for (const Peer* o : all_peers())
    if (o != this && ((o->leaping_ && o->hop_ && o->hop_->kind == NavHop::Leap && o->hop_->lift == leap.lift) ||
                      (o->hide_step_ && far_from(o->check_, leap.lift_at[0], leap.lift_at[1]) < 1.5f)))
      return false;
  for (auto& h : hidden_)
    if (float q[3]; player_pos(h.first, q) && std::hypot(q[0] - leap.lift_at[0], q[1] - leap.lift_at[1]) < 1.5f) return false;
  return true;
}

// Off the end of a beam into the hay below, message for message as in two recorded leaps.
void Peer::leap_hop(float t) {
  const NavHop& p = *hop_;
  const HayPlace hay{p.lift, {p.lift_at[0], p.lift_at[1], p.lift_at[2]}, {p.lift_x[0], p.lift_x[1]}};
  const float *d = p.wall, edge[3] = {p.beam[0] + d[0] * kLeapEdge, p.beam[1] + d[1] * kLeapEdge, p.beam[2]};
  const float way = std::hypot(edge[0] - p.from[0], edge[1] - p.from[1]), pace = 1.378f;
  const float off = way / pace, land = off + leap_time(edge[2] - hay.at[2]);
  auto say = [&](size_t n, float at, uint8_t type, const std::function<std::vector<uint8_t>()>& what) {
    if (hop_said_ != n || t < at) return;
    if (!n) send_msgs({rmc_call(0x3007, player_, 41, unhex("010001"))});
    hop_said_++, send_msgs({transition(type, session_time(now_), what())});
  };
  say(0, 0, 1, [&] { return leap_step_on(p.beam, d); });
  say(1, 0.25f, 2, [&] { return unhex("0a2901"); });
  say(2, off, 3, [&] { return leap_off(hay, edge); });
  say(3, land, 1, [&] { return leap_land(hay, edge); });
  hop_beam_ = t < off, hop_air_ = !hop_beam_;
  body_.beam_speed = pace;
  body_.speed = 0;
  body_.gait = 0x08;
  if (hop_beam_) {
    const float f = t / off, up = std::min(1.0f, t * pace / 0.5f);
    body_.x = p.from[0] + (edge[0] - p.from[0]) * f, body_.y = p.from[1] + (edge[1] - p.from[1]) * f;
    body_.z = p.from[2] + (edge[2] - p.from[2]) * up;
    body_.fx = d[0], body_.fy = d[1];
    return;
  }
  leap_place(t - off, edge, d, hay.at, &body_.x);
  const float dx = hay.at[0] - edge[0], dy = hay.at[1] - edge[1], l = std::max(0.1f, std::hypot(dx, dy));
  body_.fx = dx / l, body_.fy = dy / l;
  if (t < land + kLeapSettle) return;
  // In the hay. From here on it is like any other hiding spot, only that one doesn't stay.
  send_msgs({transition(0, session_time(now_), leap_in_hay())});
  check_ = {hay.at[0], hay.at[1], hay.at[2], hide_enter(hay.id)};
  tucked_ = hiding_;
  hiding_ = checking_ = pushed_ = false;
  hide_step_ = 2;
  hide_at_ = now_;
  seed_ = seed_ * 1103515245u + 12345u;
  hide_stay_ = tucked_ ? 10000 + (seed_ >> 16) % 10000 : 300 + (seed_ >> 16) % 900;
  std::copy(p.to, p.to + 3, hide_from_);
  leaping_ = hop_air_ = false;
  hop_.reset();
}

// Onto a beam, off it to a lantern at the corner, and round to the next beam and down, or straight on past it. Message
// for message as in four recorded turns and one extended jump.
void Peer::lantern_hop(float t) {
  const NavHop& p = *hop_;
  const HayPlace lantern{p.lift, {p.lift_at[0], p.lift_at[1], p.lift_at[2]}, {p.lift_x[0], p.lift_x[1]}};
  const NavGrab &touch = p.grabs[0], &edge = p.grabs[1];
  const bool turns = p.kind == NavHop::Turn && p.grabs.size() > 2;
  const float* in = edge.wall;
  const auto& places = nav_map().graph()->places;
  NavPlace at;
  at.m[0] = at.m[4] = at.m[8] = 1;
  if (touch.place >= 0 && touch.place < int(places.size())) at = places[size_t(touch.place)];
  const EdgePoint reach{{touch.at[0], touch.at[1], touch.at[2]}, {-touch.wall[0], -touch.wall[1]}, at.id, at.m, false};
  float hands[3];
  lantern_hands(lantern, hands);
  // Falls and jumps: up a quarter of a second, then down.
  auto fall_time = [](const float* a, const float* b) {
    return std::max(0.25f + std::sqrt(std::max(0.0f, a[2] - b[2]) / 7.4f), std::hypot(b[0] - a[0], b[1] - a[1]) / kRunPace);
  };
  auto fall_place = [&](const float* a, const float* b, float s, float time) {
    const float f = std::max(0.0f, std::min(1.0f, s / time)), high = b[2] - a[2];
    body_.x = a[0] + (b[0] - a[0]) * f, body_.y = a[1] + (b[1] - a[1]) * f;
    body_.z = a[2] + (high < 0 ? high * f * f : high * f) + 0.8f * f * (1 - f);
  };
  auto face = [&](float dx, float dy) {
    if (const float l = std::hypot(dx, dy); l > 0.01f) body_.fx = dx / l, body_.fy = dy / l;
  };
  auto stand_on = [&](const NavGrab& g) {
    float a[3], b[3];
    for (int k = 0; k < 2; k++) {
      const float right = k ? -g.wall[0] : g.wall[1];
      a[k] = g.at[k] - right * g.left, b[k] = g.at[k] + right * g.right;
    }
    a[2] = b[2] = g.at[2];
    return beam_stand(g.at, a, b);
  };
  size_t n = 0;
  auto say = [&](float when, uint8_t type, const std::function<std::vector<uint8_t>()>& what) {
    if (hop_said_ == n && t >= when) hop_said_++, send_msgs({transition(type, session_time(now_), what())});
    n++;
  };
  if (t <= 0 || !hop_said_) send_msgs({rmc_call(0x3007, player_, 41, unhex("010001"))}), use_lift(p.lift, now_);
  const float on = fall_time(p.from, touch.at), off = on + (turns ? 0.1f : 0.5f);
  const float under[3] = {hands[0], hands[1], hands[2] - kLanternBody};
  const float pass = off + std::hypot(under[0] - edge.at[0], under[1] - edge.at[1]) / kLanternPace;
  say(0, 1, [&] { return beam_jump(reach); });
  say(on, 1, [&] { return beam_reached(reach); });
  if (!turns) {
    say(on + 0.1f, 1, [&] { return stand_on(edge); });
    say(on + 0.3f, 2, [&] { return unhex("0a2902"); });
  }
  say(off, turns ? 1 : 3, [&] { return lantern_grab(lantern, edge.at, !turns); });
  body_.speed = body_.beam_speed = 0;
  body_.gait = 0x08;
  hop_beam_ = false;
  if (t < on) {
    fall_place(p.from, touch.at, t, on);
    face(touch.at[0] - p.from[0], touch.at[1] - p.from[1]);
  } else if (t < off) {
    const float f = (t - on) / (off - on);
    for (int k = 0; k < 3; k++) (&body_.x)[k] = touch.at[k] + (edge.at[k] - touch.at[k]) * f;
    face(in[0], in[1]);
    hop_beam_ = !turns && t >= on + 0.1f;
  } else if (t < pass) {
    const float f = (t - off) / (pass - off);
    for (int k = 0; k < 3; k++) (&body_.x)[k] = edge.at[k] + (under[k] - edge.at[k]) * f;
    face(in[0], in[1]);
  }
  float end;
  if (!turns) {
    const float land = pass + far_time(hands[2] - p.to[2]);
    say(pass + 0.03f, 1, [&] { return lantern_far(lantern, edge.at, in); });
    if (t >= pass) {
      far_place(std::min(t, land) - pass, hands, in, &body_.x);
      body_.z = std::max(body_.z, p.to[2]);
    }
    end = land;
  } else {
    const NavGrab& next = p.grabs[2];
    const float aim[3] = {next.at[0] - next.wall[0] * 0.1f, next.at[1] - next.wall[1] * 0.1f, next.at[2]};
    const float stands = pass + 1.35f, leaves = pass + 2.0f, fall = fall_time(next.at, p.to);
    say(pass, 0, [] { return unhex("060d"); });
    say(pass + kTurnLeave, 1, [&] { return lantern_leave(aim, next.wall); });
    say(pass + 1.23f, 0, [] { return unhex("060e"); });
    say(stands, 1, [&] { return stand_on(next); });
    say(stands + 0.2f, 2, [] { return unhex("0a2902"); });
    say(leaves, 3, [&] { return beam_off(p.to); });
    if (t >= pass && t < leaves) {
      const float was[2] = {body_.x, body_.y};
      turn_place(t - pass, hands, in, next.wall, aim, &body_.x);
      face(body_.x - was[0], body_.y - was[1]);
      if (t >= stands) std::copy(next.at, next.at + 3, &body_.x);
      if (t >= pass + kTurnLand) face(next.wall[0], next.wall[1]);
      hop_beam_ = t >= stands;
    } else if (t >= leaves) {
      fall_place(next.at, p.to, t - leaves, fall);
      face(p.to[0] - next.at[0], p.to[1] - next.at[1]);
    }
    end = leaves + fall;
  }
  hop_air_ = !hop_beam_ && t < end;
  if (hop_said_ == n && t >= end) {
    hop_said_++;
    send_msgs({rmc_call(0x3007, player_, 41, unhex("010081")), transition(1, session_time(now_), unhex("060a0e08000900000000000000"))});
  }
  if (t < end + 0.3f) return;
  std::copy(p.to, p.to + 3, &body_.x);
  leaping_ = hop_air_ = hop_beam_ = false;
  hop_.reset();
}

// A message for the climbing part of a move (S2C_TransitionToLedgeClimb).
std::vector<uint8_t> Peer::ledge_message(const std::vector<uint8_t>& state) {
  std::vector<uint8_t> a;
  put32(a, uint32_t(session_time(now_) * 1000.0f));
  put32(a, 0);
  uint32_t hit;
  std::memcpy(&hit, &hit_time_, 4);
  put32(a, hit);
  a.push_back(transitions_++);
  a.insert(a.end(), state.begin(), state.end());
  transition_at_ = session_time(now_);
  return rmc_call(0x807, player_, 22, a);
}

// A jump at a pole, a moment of hanging, and a swing off it, message for message as recorded.
void Peer::pole_hop(float t) {
  const NavHop& p = *hop_;
  const HayPlace pole{p.lift, {p.lift_at[0], p.lift_at[1], p.lift_at[2]}, {p.lift_x[0], p.lift_x[1]}};
  float hands[3];
  pole_hands(pole, hands);
  const float caught = pole_jump_time(p.from, hands), off = caught + kPoleHang, land = off + pole_swing_time(hands, p.to);
  size_t n = 0;
  auto say = [&](float when, const std::function<std::vector<std::vector<uint8_t>>()>& what) {
    if (hop_said_ == n && t >= when) hop_said_++, send_msgs(what());
    n++;
  };
  say(0, [&]() -> std::vector<std::vector<uint8_t>> {
    use_lift(p.lift, now_);
    return {rmc_call(0x3007, player_, 41, unhex("010001")), transition(1, session_time(now_), pole_jump(pole, p.wall, false))};
  });
  say(caught, [&]() -> std::vector<std::vector<uint8_t>> { return {ledge_message(pole_catch(pole, p.wall))}; });
  say(off, [&]() -> std::vector<std::vector<uint8_t>> {
    auto hang = ledge_message(pole_hang());
    return {hang, transition(1, session_time(now_), pole_swing(p.to))};
  });
  say(land, [&]() -> std::vector<std::vector<uint8_t>> {
    return {rmc_call(0x3007, player_, 41, unhex("010081")), transition(1, session_time(now_), unhex("060a0e08000900000000000000"))};
  });
  body_.speed = body_.beam_speed = 0;
  body_.gait = 0x08;
  body_.fx = p.wall[0], body_.fy = p.wall[1];
  hop_beam_ = false, hop_air_ = t < land;
  if (t < off) pole_jump_place(t, p.from, hands, &body_.x);
  else pole_swing_place(t - off, hands, p.to, &body_.x);
  if (t < land + 0.3f) return;
  std::copy(p.to, p.to + 3, &body_.x);
  leaping_ = hop_air_ = false;
  hop_.reset();
}

// Over a rope between two roofs, at a run. On it nothing but the movement itself is sent. How players step off it onto a
// roof wasn't recorded: that is what they say when they stand on an edge they jumped to.
void Peer::rope_hop(float t) {
  const NavHop& p = *hop_;
  constexpr float kStep = 1.35f, kNext = 0.757f, kPace = 3.9f;  // recorded
  std::vector<const float*> way{p.from};
  for (auto& g : p.grabs) way.push_back(g.at);
  way.push_back(p.to);
  auto part = [&](size_t i) { return std::hypot(way[i][0] - way[i - 1][0], way[i][1] - way[i - 1][1]); };
  // The place this far along it.
  auto place = [&](float d, float* out) {
    size_t i = 1;
    for (; i + 1 < way.size() && d > part(i); i++) d -= part(i);
    const float f = std::max(0.0f, std::min(1.0f, d / std::max(0.01f, part(i))));
    for (int k = 0; k < 3; k++) out[k] = way[i - 1][k] + (way[i][k] - way[i - 1][k]) * f;
  };
  float all = 0;
  for (size_t i = 1; i < way.size(); i++) all += part(i);
  const float first = part(1), last = part(way.size() - 1), on = first / kPace, off = (all - last) / kPace, end = all / kPace;
  size_t n = 0;
  auto say = [&](float when, const std::function<std::vector<std::vector<uint8_t>>()>& what) {
    if (hop_said_ == n && t >= when) hop_said_++, send_msgs(what());
    n++;
  };
  say(0, [&]() -> std::vector<std::vector<uint8_t>> {
    float at[3], next[3];
    place(first + kStep, at), place(first + kStep + kNext, next);
    const float to[3] = {next[0] - at[0], next[1] - at[1], 0};
    use_lift(p.lift, now_ + uint64_t(end * 1000));
    return {rmc_call(0x3007, player_, 41, unhex("010001")), transition(1, session_time(now_), rope_step_on(at, to))};
  });
  say(0.17f, [&]() -> std::vector<std::vector<uint8_t>> { return {transition(2, session_time(now_), unhex("0a2901"))}; });
  say(off, [&]() -> std::vector<std::vector<uint8_t>> {
    return {rmc_call(0x3007, player_, 41, unhex("010081")), transition(1, session_time(now_), unhex("0a0b350300000102"))};
  });
  float ahead[3], here[3];
  place(t * kPace, here), place(t * kPace + 0.3f, ahead);
  std::copy(here, here + 3, &body_.x);
  if (const float dx = ahead[0] - here[0], dy = ahead[1] - here[1], l = std::hypot(dx, dy); l > 0.05f) body_.fx = dx / l, body_.fy = dy / l;
  hop_beam_ = t >= std::min(on, 0.1f) && t < off, hop_air_ = false;
  body_.beam_speed = kPace, body_.beam_run = hop_beam_;
  body_.speed = hop_beam_ ? 0 : kRunSpeed;
  body_.gait = hop_beam_ ? 0x08 : 0;
  if (t < end) return;
  std::copy(p.to, p.to + 3, &body_.x);
  leaping_ = hop_beam_ = body_.beam_run = false;
  hop_.reset();
}

void Peer::hop_step(float dt) {
  if (hop_->kind == NavHop::Rope) {
    leap_s_ += dt;
    rope_hop(leap_s_);
    return;
  }
  if (hop_->kind == NavHop::Pole) {
    leap_s_ += dt;
    pole_hop(leap_s_);
    return;
  }
  if (hop_->kind == NavHop::Leap) {
    leap_s_ += dt;
    leap_hop(leap_s_);
    return;
  }
  if (hop_->kind == NavHop::Turn || hop_->kind == NavHop::Far) {
    leap_s_ += dt;
    lantern_hop(leap_s_);
    return;
  }
  const NavHop& p = *hop_;
  const float high = p.to[2] - p.from[2], across = std::hypot(p.to[0] - p.from[0], p.to[1] - p.from[1]);
  leap_s_ += dt;
  const float t = leap_s_;
  bool done = false;
  auto say = [&](size_t n, float at, const std::function<void()>& what) {
    if (hop_said_ == n && t >= at) hop_said_++, what();
  };
  auto let_go = [&](bool back) { send_msgs({rmc_call(0x3007, player_, 41, unhex(back ? "010081" : "010001"))}); };
  // The place and direction of a climbing move: x, y, z in cm, towards the wall, up. Walls are upright.
  auto put_aim = [](std::vector<uint8_t>& a, const float* at, const float* wall) {
    for (int k = 0; k < 3; k++) put16(a, uint16_t(int16_t(std::lround(at[k] * 100))));
    for (float v : {wall[0], wall[1], 0.0f, 0.0f, 0.0f, 1.0f}) a.push_back(uint8_t(int8_t(std::lround(v * 127))));
  };
  auto climb_msg = [&](const std::string& head, const std::vector<uint8_t>& middle, const std::string& tail) {
    std::vector<uint8_t> a;
    put32(a, uint32_t(session_time(now_) * 1000.0f));
    put32(a, 0);
    uint32_t hit;
    std::memcpy(&hit, &hit_time_, 4);
    put32(a, hit);
    a.push_back(transitions_++);
    auto h = unhex(head.c_str()), e = unhex(tail.c_str());
    a.insert(a.end(), h.begin(), h.end());
    a.insert(a.end(), middle.begin(), middle.end());
    a.insert(a.end(), e.begin(), e.end());
    transition_at_ = session_time(now_);
    send_msgs({rmc_call(0x807, player_, 22, a)});
  };
  if (p.kind == NavHop::Climb || p.kind == NavHop::Down) {
    // From hold to hold. Every move, its data and its timing is that of recorded climbs, where all hands lay on the
    // map's holds within a centimetre: the body hangs half a metre in front of the wall, 1.1 m below its hands.
    const auto& places = nav_map().graph()->places;
    auto body = [](const NavGrab& g, float* o) { o[0] = g.at[0] - g.wall[0] * 0.5f, o[1] = g.at[1] - g.wall[1] * 0.5f, o[2] = g.at[2] - 1.1f; };
    auto contact = [&](std::vector<uint8_t>& a, const NavGrab& g, float right, float down, bool foot) {
      NavPlace none;
      none.m[0] = none.m[4] = none.m[8] = 1;
      const NavPlace& at = g.place >= 0 && g.place < int(places.size()) ? places[size_t(g.place)] : none;
      float side = foot ? right : std::max(-g.left, std::min(g.right, right));
      float w[3] = {g.at[0] + g.wall[1] * side - at.m[9], g.at[1] - g.wall[0] * side - at.m[10], g.at[2] - down - at.m[11]};
      for (int k = 0; k < 3; k++) put16(a, uint16_t(int16_t(std::lround((w[0] * at.m[k * 3] + w[1] * at.m[k * 3 + 1] + w[2] * at.m[k * 3 + 2]) * 100))));
      for (int k = 0; k < 3; k++) a.push_back(uint8_t(int8_t(std::lround(-(g.wall[0] * at.m[k * 3] + g.wall[1] * at.m[k * 3 + 1]) * 127))));
      put32(a, at.id);
      a.push_back(foot ? 2 : 1);
    };
    auto feet = [&](std::vector<uint8_t>& a, const NavGrab& g) { contact(a, g, -0.19f, 0.9f, true), contact(a, g, 0, 1.1f, true); };
    // One hand after the other: both are told to go to the new hold, from the old one.
    auto hands = [&](std::vector<uint8_t>& a, const NavGrab& to, const NavGrab& from) {
      for (auto* g : {&to, &to, &from, &from}) contact(a, *g, 0, 0, false);
    };
    size_t n = 0;
    float pos[3] = {p.from[0], p.from[1], p.from[2]};
    // The body goes on to `to` between `start` and `stop`.
    auto go = [&](const float* to, float start, float stop) {
      float f = std::max(0.0f, std::min(1.0f, (t - start) / (stop - start)));
      for (int k = 0; k < 3; k++) pos[k] += (to[k] - pos[k]) * f;
    };
    float h[3] = {p.from[0], p.from[1], p.from[2] + 1.0f};
    const NavGrab& first = p.grabs.front();
    float over;
    if (p.kind == NavHop::Down) {
      // Recorded: turning round over the edge into a hang, one hold down after the other, then letting go.
      float at = 0.55f;
      h[0] = first.at[0] - first.wall[0] * 0.5f, h[1] = first.at[1] - first.wall[1] * 0.5f, h[2] = p.from[2];
      say(n++, 0, [&] {
        let_go(false);
        std::vector<uint8_t> a;
        put_aim(a, h, first.wall);
        climb_msg("80bde8060000000700000000000000803f00ffffffff000000008988083f", a, "0d");
      });
      go(h, 0, 0.533f);
      const float out[3] = {first.at[0] - first.wall[0], first.at[1] - first.wall[1], first.at[2] - 0.8f};
      say(n++, at, [&] {
        std::vector<uint8_t> a;
        put_aim(a, out, first.wall);
        contact(a, first, -0.25f, 0, false), contact(a, first, 0.25f, 0, false);
        climb_msg("538c2f080000001f00000000000000803f00ffffffff000000008988083e", a, "0d");
      });
      go(out, at, at + 0.133f);
      at += 0.1f;
      body(first, h);
      say(n++, at, [&] {
        std::vector<uint8_t> a;
        put_aim(a, h, first.wall);
        contact(a, first, -0.25f, 0, false), contact(a, first, 0.25f, 0, false);
        feet(a, first);
        climb_msg("81bde8060000007f00000000000000803f00ffffffff0000000014c1063e", a, "1df806");
      });
      go(h, at, at + 0.133f);
      at += 0.183f;
      // Going down was only recorded from hanging by the hands, so that comes first.
      std::string state = "35281249";
      say(n++, at, [&] { climb_msg("9fa32d010001007a13cdcc4c3e0000c03f10" + state + "000000000b", {}, ""); });
      for (size_t i = 1; i < p.grabs.size(); i++) {
        const NavGrab &g = p.grabs[i], *below = i + 1 < p.grabs.size() ? &p.grabs[i + 1] : nullptr;
        at += 0.4f;
        body(g, h);
        say(n++, at, [&] {
          std::vector<uint8_t> a;
          contact(a, g, 0, 0, false), contact(a, g, 0, 0, false);
          for (int k = 0; k < 2; k++)
            if (below) contact(a, *below, 0, 0, false);
            else contact(a, g, 0, 1.2f, true);
          climb_msg("462812490000007e17000000000000803f60ffffffff00000000", a, "0b462812494728124948281249");
        });
        at += 0.35f;
        say(n++, at, [&] {
          std::vector<uint8_t> a;
          put_aim(a, h, g.wall);
          climb_msg("472812490000007b17000000000000803f00ffffffff00000000abaaaa3e", a, "0b");
        });
        go(h, at, at + 0.333f);
        at += 0.333f;
        state = "48281249";
        say(n++, at, [&] { climb_msg("9fa32d010001007a17cdcc4c3e0000c03f10" + state + "000000000b", {}, ""); });
      }
      at += p.grabs.size() > 1 ? 0.25f : 0.4f;
      say(n++, at, [&] { send_msgs({transition(1, session_time(now_), unhex("060708000223000500000080"))}); });
      // The fall: 4.2 m in 0.75 s after 0.1 s.
      const float fall = std::sqrt(std::max(0.05f, h[2] - p.to[2]) / 7.4f), f = std::max(0.0f, std::min(1.0f, (t - at - 0.1f) / fall));
      for (int k = 0; k < 2; k++) pos[k] += (p.to[k] - pos[k]) * f;
      pos[2] += (p.to[2] - pos[2]) * f * f;
      over = at + 0.1f + fall;
      say(n++, over, [&] {
        let_go(true);
        send_msgs({transition(1, session_time(now_), unhex("060a0e08000900000000000000"))});
      });
      over -= 0.1f;
    } else {
      say(n++, 0, [&] {
        let_go(false);
        std::vector<uint8_t> a;
        put_aim(a, h, first.wall);
        climb_msg("440000000000000500000000000000803f00ffffffff000000008988083e", a, "0e");
      });
      go(h, 0, 0.16f);
      say(n++, 0.1f, [&] { climb_msg("224100010000000000000000000000803f00ffffffff000000000e", {}, ""); });
      say(n++, 0.17f, [&] { climb_msg("450000000000000000000000000000803f00ffffffff000000000e", {}, ""); });
      float at = 0.3f;
      body(first, h);
      say(n++, at, [&] {
        std::vector<uint8_t> a;
        put_aim(a, h, first.wall);
        contact(a, first, -0.23f, 0, false), contact(a, first, 0.23f, 0, false);
        feet(a, first);
        climb_msg("14ec71500000007d00000000000000803f00ffffffff00000000bcbbbb3e", a, "2400ff00");
      });
      go(h, at, at + 0.36f);
      at += 0.383f;
      bool stands = true, rested = false;  // the feet are on the wall; after a leap one hangs still for a moment
      std::string state, hand;             // what the last reach ended in
      for (size_t i = 0; i < p.grabs.size(); i++) {
        const NavGrab& g = p.grabs[i];
        const NavGrab* next = i + 1 < p.grabs.size() ? &p.grabs[i + 1] : nullptr;
        if (i == 0 && (!next || next->move != NavGrab::Leap)) {
          say(n++, at, [&] {
            std::vector<uint8_t> a;
            put_aim(a, h, g.wall);
            contact(a, g, 0.23f, 0, false);
            feet(a, g);
            climb_msg("13ec71500000007700000000000000803f20ffffffff00000000bcbbbb3e", a, "0d13ec7150");
          });
          at += next ? 0.05f : 0.17f;
        }
        if (!next) break;
        float to[3];
        body(*next, to);
        if (next->move == NavGrab::Leap && rested) {
          // One leap after the other, as recorded: with other moves than the first, and quicker off the wall.
          at += 0.45f;
          say(n++, at, [&] {
            std::vector<uint8_t> a;
            contact(a, g, 0.23f, 0, false);
            feet(a, g);
            climb_msg("524c9e380000007400cdcc4c3e0000803f11ffffffff00000000", a, "0d");
          });
          at += 0.19f;
          say(n++, at, [&] {
            std::vector<uint8_t> a;
            put_aim(a, to, next->wall);
            contact(a, *next, -0.23f, 0, false), contact(a, *next, 0.23f, 0, false);
            feet(a, *next);
            climb_msg("554c9e380000007f00000000000000803f60ffffffff00000000efeeee3e", a, "0d524c9e38554c9e38594c9e38");
          });
          go(to, at, at + 0.45f);
          at += 0.45f;
          say(n++, at, [&] { climb_msg("e8f206010000007a00cdcc4c3e0000803f10594c9e38000000000d", {}, ""); });
        } else if (next->move == NavGrab::Leap) {
          say(n++, at, [&] {
            std::vector<uint8_t> a;
            contact(a, g, 0.23f, 0, false);
            feet(a, g);
            climb_msg("f3eb71500000007600cdcc4c3e0000803f11ffffffff00000000", a, "0d");
          });
          at += 0.565f;
          say(n++, at, [&] {
            std::vector<uint8_t> a;
            put_aim(a, to, next->wall);
            contact(a, *next, -0.23f, 0, false), contact(a, *next, 0.23f, 0, false);
            feet(a, *next);
            climb_msg("f2eb71500000007f00000000000000803f60ffffffff000000000000003f", a, "0df3eb7150f2eb7150f1eb7150");
          });
          go(to, at, at + 0.5f);
          at += 0.517f;
          say(n++, at, [&] { climb_msg("e8f206010000007a00cdcc4c3e0000803f10f1eb7150000000000d", {}, ""); });
          rested = true;
        } else if (next->move == NavGrab::Side) {
          // Hand over hand along the edge: the hands go first and stay a step apart, the body hangs between them.
          say(n++, at, [&] { climb_msg("9fa32d010001007a13cdcc4c3e0000c03f10" + state + "00000000" + hand, {}, ""); });
          at += kSideSettle;
          const float dx = next->at[0] - g.at[0], dy = next->at[1] - g.at[1];
          const bool right = dx * g.wall[1] - dy * g.wall[0] > 0;
          const int steps = nav_side_steps(std::hypot(dx, dy));
          for (int k = 0; k <= steps; k++) {
            NavGrab old = g, now = *next;
            for (int j = 0; j < 3; j++) {
              float all = next->at[j] - g.at[j];
              old.at[j] = g.at[j] + all * float(k) / float(steps), now.at[j] = g.at[j] + all * float(std::min(k + 1, steps)) / float(steps);
            }
            float a1[3], a2[3], mid[3];
            body(old, a1), body(now, a2);
            for (int j = 0; j < 3; j++) mid[j] = (a1[j] + a2[j]) / 2;
            say(n++, at, [&] {
              std::vector<uint8_t> a;
              put_aim(a, mid, g.wall);
              const NavGrab &l = right ? old : now, &r = right ? now : old;
              contact(a, l, 0, 0, false), contact(a, r, 0, 0, false), contact(a, l, 0, 1.2f, true), contact(a, r, 0, 1.2f, true);
              const char* from = k == steps ? (right ? "f267a201" : "f067a201") : k ? (right ? "f367a201" : "f167a201") : right ? "f6059a01" : "f5059a01";
              climb_msg(std::string(k == steps ? "9fa32d01" : "a2a32d01") + "0001007f17cdcc4c3e0000803f10" + from + "000000008988083f", a, k == 0 || k == steps ? "13ff" : "0b");
            });
            go(mid, at, at + kSideStep);
            at += kSideStep;
          }
          say(n++, at, [&] { climb_msg("b68e844a0000007a17000000000000803f00ffffffff000000000b", {}, ""); });
          at += kSideEnd;
          state = "35281249", hand = "0b";
        } else if (g.move == NavGrab::Side) {
          // Up again from there.
          say(n++, at, [&] {
            std::vector<uint8_t> a;
            hands(a, *next, g);
            climb_msg("332812490000007e17000000000000803f60ffffffff00000000", a, "0b332812493428124935281249");
          });
          at += 0.217f;
          say(n++, at, [&] {
            std::vector<uint8_t> a;
            put_aim(a, to, next->wall);
            climb_msg("342812490000007b17000000000000803f00ffffffff00000000cdcccc3e", a, "0b");
          });
          go(to, at, at + 0.4f);
          at += 0.433f;
          state = "35281249", hand = "0b";
        } else if (stands && rested) {
          at += 0.05f;
          say(n++, at, [&] {
            std::vector<uint8_t> a;
            hands(a, *next, g);
            climb_msg("ae2812490000007e00000000000000803f60ffffffff00000000", a, "0dae281249af281249b0281249");
          });
          at += 0.2f;
          say(n++, at, [&] {
            std::vector<uint8_t> a;
            put_aim(a, to, next->wall);
            climb_msg("af2812490000007b13000000000000803f00ffffffff00000000cdcccc3e", a, "0b");
          });
          go(to, at, at + 0.36f);
          at += 0.383f;
          stands = false, state = "b0281249", hand = "0b";
        } else {
          // Left and right hand take turns.
          const bool one = stands, other = !stands && state != "2f281249";
          const std::string name = one ? "f0725fd6" : other ? "b58870cc" : "b48870cc";
          state = one || other ? "2f281249" : "35281249", hand = one ? "0b" : "0a";
          if (one) to[0] += next->wall[1] * 0.12f, to[1] -= next->wall[0] * 0.12f;
          say(n++, at, [&] {
            std::vector<uint8_t> a;
            put_aim(a, to, next->wall);
            hands(a, *next, g);
            climb_msg(name + "0000007f13000000000000803f40ffffffff00000000abaa2a3f", a, hand + name + state);
          });
          go(to, at, at + 0.6f);
          at += 0.667f;
          stands = false;
        }
        std::copy(to, to + 3, h);
      }
      // Over the edge: with the feet on the wall a quick pull up, else a longer one.
      const NavGrab& last = p.grabs.back();
      if (stands) {
        h[2] = p.to[2];
        say(n++, at, [&] {
          std::vector<uint8_t> a;
          put_aim(a, h, last.wall);
          climb_msg("c5d206010000007900000000000000c03f00ffffffff00000000abaaaa3e", a, "1dfd01");
        });
        go(h, at, at + 0.32f);
        go(p.to, at + 0.34f, at + 0.75f);
        over = at + 0.65f;
      } else {
        if (last.move != NavGrab::Side) {
          say(n++, at, [&] { climb_msg("9fa32d010001007a13cdcc4c3e0000c03f10" + state + "00000000" + hand, {}, ""); });
          at += 0.45f;
        }
        h[0] = last.at[0], h[1] = last.at[1];
        const float up[3] = {pos[0], pos[1], p.to[2]}, edge[3] = {h[0], h[1], p.to[2]};
        say(n++, at, [&] {
          std::vector<uint8_t> a;
          put_aim(a, edge, last.wall);
          climb_msg("af115f030000007904000000000000c03f00ffffffffaf115f039a99193f", a, "0d");
        });
        go(up, at + 0.07f, at + 0.21f);
        go(edge, at + 0.21f, at + 0.5f);
        go(p.to, at + 0.5f, at + 0.8f);
        over = at + 0.51f;
      }
      say(n++, over, [&] { send_msgs({transition(0, session_time(now_), unhex("071c"))}); });
      say(n++, over + 0.1f, [&] {
        let_go(true);
        send_msgs({transition(1, session_time(now_), unhex("0a0b350300000101"))});
      });
    }
    std::copy(pos, pos + 3, &body_.x);
    size_t now_at = 0;
    while (now_at + 1 < p.grabs.size() && (p.kind == NavHop::Down ? body_.z < p.grabs[now_at].at[2] - 1.2f : body_.z > p.grabs[now_at].at[2] - 1.0f)) now_at++;
    body_.fx = p.grabs[now_at].wall[0], body_.fy = p.grabs[now_at].wall[1];
    hop_air_ = t < over + 0.1f;
    body_.speed = hop_air_ ? 0 : kWalkSpeed;
    body_.gait = 0x08;
    done = t >= over + 0.3f;
  } else if (p.kind == NavHop::Lift) {
    // As in ten recorded rides: a jump at the foot of the lift, a cut, and up on the rope. The higher the roof, the later
    // one lets go of the rope: 1.06 s after the cut with a roof 7.4 m up, 1.22 s with one 10.9 m up. The body is 1.5 m
    // below the roof then, and the other games play the vault from there: 1.3 to 1.8 m over the edge 0.6 s later, down 0.3 s
    // after that. Higher roofs go by the same lines (not recorded).
    auto lift_msg = [&](uint8_t type, const char* tail) { send_msgs({transition(type, session_time(now_), unhex(tail))}); };
    auto putf = [](std::vector<uint8_t>& a, float v) {
      uint32_t u;
      std::memcpy(&u, &v, 4);
      put32(a, u);
    };
    auto put_way = [](std::vector<uint8_t>& a, float x, float y, float z) {
      for (float v : {x, y, z}) a.push_back(uint8_t(int8_t(std::lround(v * 127))));
    };
    const float back[2] = {-p.wall[0], -p.wall[1]};  // the side one jumps at faces this way
    float on[3] = {p.from[0] + p.wall[0] * 1.3f, p.from[1] + p.wall[1] * 1.3f, p.lift_at[2] + 0.96f};
    const float dx = on[0] - p.lift_at[0], dy = on[1] - p.lift_at[1];
    say(0, 0, [&] { let_go(false); });
    say(1, 0.03f, [&] {
      auto a = unhex("0447026100010000000000008000");
      for (float v : on) putf(a, v);
      putf(a, dx * p.lift_x[0] + dy * p.lift_x[1]), putf(a, dy * p.lift_x[0] - dx * p.lift_x[1]), putf(a, 0.96f);
      put_way(a, 0, 0, 1), put_way(a, back[0], back[1], 0);
      put_way(a, back[0] * p.lift_x[0] + back[1] * p.lift_x[1], back[1] * p.lift_x[0] - back[0] * p.lift_x[1], 0);
      for (uint8_t v : unhex("02040100000000")) a.push_back(v);
      put32(a, p.lift);
      a.resize(a.size() + 33);
      for (uint8_t v : unhex("0101000000000000000000")) a.push_back(v);
      send_msgs({transition(1, session_time(now_), a)});
    });
    say(2, 0.3f, [&] {
      auto a = unhex("060918450000080001");
      for (float v : on) putf(a, v);
      put_way(a, back[0], back[1], 0);
      a.push_back(0);
      put32(a, p.lift);
      a.push_back(1);
      a.resize(a.size() + 44);
      send_msgs({transition(1, session_time(now_), a)});
    });
    const float cut = 0.35f, rise = std::max(7.0f, p.to[2] - p.lift_at[2]);
    const float loose = cut + 1.06f + 0.046f * (rise - 7.4f), land = std::max(cut + 2.07f, loose + 0.84f + 0.045f * (rise - 7.4f));
    say(3, cut, [&] {
      auto a = unhex("0a03070700011800");
      put32(a, p.lift);
      send_msgs({transition(1, session_time(now_), a), update(player_, 2, unhex("8b80"))});  // hangs on a lift
      use_lift(p.lift, now_);
    });
    say(4, cut + 0.61f, [&] { lift_msg(0, "1c01"); });
    say(5, loose, [&] { lift_msg(0, "1c02"); });
    say(6, land, [&] {
      lift_msg(0, "1c03");
      let_go(true);
      send_msgs({update(player_, 2, unhex("8b00"))});
    });
    say(7, land + 0.047f, [&] { lift_msg(1, "060a0e08000900000000000000"); });
    float pos[3] = {p.from[0], p.from[1], p.from[2]};
    auto go = [&](float x, float y, float z, float start, float stop) {
      float f = std::max(0.0f, std::min(1.0f, (t - start) / (stop - start)));
      pos[0] += (x - pos[0]) * f, pos[1] += (y - pos[1]) * f, pos[2] += (z - pos[2]) * f;
    };
    const float rope[2] = {p.lift_at[0] - p.lift_x[1] * 1.35f, p.lift_at[1] + p.lift_x[0] * 1.35f}, foot = p.lift_at[2], peak = p.to[2] + std::min(2.2f, 1.26f + 0.137f * (rise - 7.4f));
    go(on[0], on[1], on[2], 0.03f, 0.3f);
    go(rope[0], rope[1], foot + 1.1f, cut, cut + 0.3f);
    go(rope[0], rope[1], foot + 2.1f, cut + 0.3f, cut + 0.58f);
    go(rope[0], rope[1], p.to[2] - 1.5f, cut + 0.58f, loose);
    go(rope[0], rope[1], peak, loose, loose + 0.6f);
    go(p.to[0], p.to[1], pos[2], loose + 0.4f, land - 0.1f);
    go(p.to[0], p.to[1], p.to[2], loose + 0.62f, land);
    std::copy(pos, pos + 3, &body_.x);
    body_.fx = p.wall[0], body_.fy = p.wall[1];
    hop_air_ = t < land;
    body_.speed = 0;
    body_.gait = 0x08;
    done = t >= land + 0.25f;
  } else if (p.kind == NavHop::Run) {
    auto move = [&](const std::string& head, const float* hands, const std::string& tail) {
      std::vector<uint8_t> a;
      if (hands) put_aim(a, hands, p.wall);
      climb_msg(head, a, tail);
    };
    // The hop ends 0.4 m behind the edge. Where the body goes: up half a metre in front of the wall, over the edge, on.
    const float edge[3] = {p.to[0] - p.wall[0] * 0.3f, p.to[1] - p.wall[1] * 0.3f, p.to[2]};
    const float foot[2] = {edge[0] - p.wall[0] * 0.6f, edge[1] - p.wall[1] * 0.6f};
    const float catch_at = 0.383f;
    const float over = catch_at + 0.4f, end = over + 0.4f;
    say(0, 0, [&] {
      let_go(false);
      float hands[3] = {foot[0], foot[1], p.from[2] + 1.0f};
      move("440000000000000500000000000000803f00ffffffff000000008988083e", hands, "0e");
    });
    say(1, 0.1f, [&] { move("224100010000000000000000000000803f00ffffffff000000000e", nullptr, ""); });
    say(2, 0.2f, [&] { move("450000000000000000000000000000803f00ffffffff000000000e", nullptr, ""); });
    say(3, catch_at, [&] { move("c2cf06010000000100000000000000803f00ffffffffc2cf0601dedddd3e", edge, "1400"); });
    say(4, over, [&] { send_msgs({transition(0, session_time(now_), unhex("071c"))}); });
    say(5, over + 0.117f, [&] {
      let_go(true);
      send_msgs({transition(1, session_time(now_), unhex("0a0b350300000101"))});
    });
    auto between = [](float v, float a, float b) { return std::max(0.0f, std::min(1.0f, (v - a) / (b - a))); };
    const float low = std::min(1.65f, high / 2);
    float up = t < 0.15f ? t / 0.15f : t < 0.383f ? 1 + (low - 1) * between(t, 0.15f, 0.383f)
             : t < catch_at ? low + (high - 1.55f - low) * between(t, 0.383f, catch_at)
                            : high - (high > 3.2f ? 1.55f : high - low) * (1 - between(t, catch_at, catch_at + 0.3f));
    float in = between(t, catch_at + 0.12f, over), on = between(t, over + 0.1f, end);
    for (int k = 0; k < 2; k++) (&body_.x)[k] = p.from[k] + (foot[k] - p.from[k]) * between(t, 0, 0.15f) + (edge[k] - foot[k]) * in + (p.to[k] - edge[k]) * on;
    body_.z = p.from[2] + up;
    body_.fx = p.wall[0], body_.fy = p.wall[1];
    hop_air_ = t < over + 0.117f;
    body_.speed = on > 0 ? kWalkSpeed : 0;
    body_.gait = 0x08;
    done = t >= end;
  } else {
    if (across > 0.05f) body_.fx = (p.to[0] - p.from[0]) / across, body_.fy = (p.to[1] - p.from[1]) / across;
    const float pace = running_ ? kRunPace : kWalkPace;
    const bool step = high > 0.6f || (std::fabs(high) <= 1.0f && across < 1.3f);
    float f;
    if (step) {  // a big step, up or down
      float time = std::max(0.2f, (across + std::fabs(high)) / pace);
      f = std::min(1.0f, t / time);
      float s = high > 0 ? std::min(1.0f, f / 0.6f) : std::max(0.0f, (f - 0.4f) / 0.6f);
      body_.z = p.from[2] + high * s;
      done = t >= time;
    } else {
      const float fall = nav_fall_time(-high), lead = high > -1 ? 0 : 0.15f, time = std::max({0.35f, fall + lead, across / kRunPace});
      // Walking or running, players leap off, and fall 0.11 to 0.22 s later. Further out than 2 m it is the
      // leap over a gap, down to where they land. With more way ahead whoever runs rolls and runs on.
      const bool gap = high > -1, roll = running_ && -high > 3 && route_i_ * 3 < route_.size();
      const float wait = roll || -high < 3 ? 0.03f : 0.45f, dir[2] = {body_.fx, body_.fy};
      say(0, 0, [&] {
        let_go(false);
        send_msgs({transition(1, session_time(now_), gap || across > 2.5f ? gap_jump(p.to) : drop_off(p.from, dir))});
      });
      say(1, time, [&] {
        let_go(true);
        send_msgs({transition(1, session_time(now_), drop_land(-high, roll))});
        pace_ = roll ? 3.0f : -high < 3 ? std::min(pace_, 3.0f) : 0;
      });
      f = std::min(1.0f, t / time);
      if (high > -0.7f) body_.z = p.from[2] + high * f + 1.2f * f * (1 - f);  // over a gap
      else body_.z = std::max(p.to[2], p.from[2] - nav_fallen(t - (time - fall)));
      hop_air_ = t < time;
      done = t >= time + wait;
    }
    body_.x = p.from[0] + (p.to[0] - p.from[0]) * f, body_.y = p.from[1] + (p.to[1] - p.from[1]) * f;
    body_.speed = f >= 1 ? 0 : running_ ? kRunSpeed : kWalkSpeed;
    body_.gait = running_ ? 0x00 : 0x08;
  }
  if (done) {
    std::copy(p.to, p.to + 3, &body_.x);
    leaping_ = false, hop_air_ = hop_beam_ = false;
    hop_.reset();
  }
}

// ---- chase breakers ----

// How long one stays shut for whoever comes after. The map's data has 6.0 s for all 42 on Knights Hospital (a field
// of ChaseBreakerComponent, counted from the end of the closing move), plus closing and opening.
static const uint64_t kShutMs = 6500;

void Peer::on_trigger(uint32_t obj, uint32_t sender, const std::vector<uint8_t>& args) {
  Trigger t;
  if (sender == my_station_ || !read_trigger(args, t)) return;
  breakers_[obj] = t.id;
  Breaker b;
  b.id = t.id;
  b.world = t.world;
  float p[3];
  if (!find_breaker(t.id)) {
    // Not reported by a game: it is where the player is.
    if (t.step != 0 || !player_pos(t.player, p)) return;
    b.x = p[0], b.y = p[1], b.z = p[2];
    LOGI("[bot %s] learned a chase breaker at %.1f, %.1f", cfg_.name.c_str(), b.x, b.y);
  }
  learn_breaker(b);
  if (t.step == 3) {
    Breaker* k = find_breaker(t.id);
    if (now_ - k->closed_at > 1000) LOGI("[bot %s] %08x closed the chase breaker at %.1f, %.1f", cfg_.name.c_str(), t.player, k->x, k->y);
    k->closed_at = now_;
    k->closed_by = t.player;
  }
}

void Peer::send_trigger(uint32_t obj, uint32_t step) {
  Breaker* b = find_breaker(breakers_[obj]);
  if (!b) return;
  send_msgs({rmc_call(0x3007, obj, kOnTrigger, trigger_args({my_station_ & 0x3fffff, step, b->world, b->id, player_}))});
  if (step != 3) return;
  b->closed_at = now_;
  b->closed_by = player_;
  LOGI("[bot %s] closed the chase breaker at %.1f, %.1f behind it", cfg_.name.c_str(), b->x, b->y);
}

// How far a point is from a breaker's passage: from the gate's line when that is known.
static float breaker_away(const Breaker& b, float x, float y) {
  if (b.h <= 0) return std::hypot(b.x - x, b.y - y);
  float wx = b.wall[2] - b.wall[0], wy = b.wall[3] - b.wall[1];
  float f = ((x - b.wall[0]) * wx + (y - b.wall[1]) * wy) / (wx * wx + wy * wy);
  f = std::max(0.0f, std::min(1.0f, f));
  return std::hypot(b.wall[0] + wx * f - x, b.wall[1] + wy * f - y);
}

static bool breaker_side(const Breaker& b, float x, float y) {
  return (x - b.wall[0]) * (b.wall[3] - b.wall[1]) > (y - b.wall[1]) * (b.wall[2] - b.wall[0]);
}

static NavShut shut_place(const Breaker& b) {
  NavShut s{b.x, b.y, b.z, 1.0f};
  std::copy(b.wall, b.wall + 4, s.wall);
  s.h = b.h;
  return s;
}

void Peer::pass_breakers(uint64_t now, bool run) {
  auto away = [&](uint32_t obj) {
    auto it = breakers_.find(obj);
    Breaker* b = it == breakers_.end() ? nullptr : find_breaker(it->second);
    return b && b->world && std::fabs(b->z - body_.z) < 2.5f ? breaker_away(*b, body_.x, body_.y) : 1e9f;
  };
  if (passed_ && away(passed_) > 2) passed_ = 0;
  if (passing_) {
    float d = away(passing_);
    passing_run_ &= run && d < 2;  // not when it died in there and is back somewhere else
    passing_d_ = std::min(passing_d_, d);
    // Players were in the passage for 60 to 170 ms running, 310 to 410 ms walking.
    if (d < passing_d_ + 0.3f || now - passing_at_ < 60) return;
    send_trigger(passing_, 2);
    const Breaker* b = find_breaker(breakers_[passing_]);  // it closes behind who went through, not who turned back
    if (passing_run_ && b && (b->h <= 0 || breaker_side(*b, body_.x, body_.y) != passing_side_)) send_trigger(passing_, 3);
    passed_ = passing_;
    passing_ = 0;
    return;
  }
  for (auto& e : breakers_) {
    if (e.first == passed_ || away(e.first) > 0.6f) continue;
    const Breaker* b = find_breaker(e.second);
    if (b->h > 0 && b->closed_at && now - b->closed_at <= kShutMs) continue;  // up against the closed gate
    passing_side_ = breaker_side(*b, body_.x, body_.y);
    passing_ = e.first;
    passing_run_ = run;
    passing_d_ = away(e.first);
    passing_at_ = now;
    send_trigger(passing_, 0);
    return;
  }
}

std::vector<NavShut> Peer::shut_places() const {
  std::vector<NavShut> shut;
  // Whoever got out of Deathmatch's part of the map may come back through its walls.
  const float me[3] = {body_.x, body_.y, body_.z};
  if (!nav_map().outside(me)) shut = nav_map().limits();
  for (auto& e : breakers_) {
    const Breaker* b = find_breaker(e.second);
    if (b && b->closed_at && now_ - b->closed_at <= kShutMs && (b->h > 0 || e.first != passing_)) shut.push_back(shut_place(*b));
  }
  return shut;
}

bool Peer::shut_ahead(uint64_t now) const {
  for (auto& e : breakers_) {
    const Breaker* b = find_breaker(e.second);
    if (!b || !b->closed_at || now - b->closed_at > kShutMs) continue;
    if (b->h > 0) {
      float me[3] = {body_.x, body_.y, body_.z}, on[3] = {body_.x + body_.fx * 0.9f, body_.y + body_.fy * 0.9f, body_.z};
      if (nav_through(shut_place(*b), me, on)) return true;
      continue;
    }
    if (e.first == passing_) continue;
    float dx = b->x - body_.x, dy = b->y - body_.y, d = std::hypot(dx, dy);
    if (d < 1.5f && d > 0.3f && std::fabs(b->z - body_.z) < 2.5f && (dx * body_.fx + dy * body_.fy) / d > 0.6f) return true;
  }
  return false;
}

bool Peer::nav_breaker(const float* from) {
  const Breaker* best = nullptr;
  float me[3] = {body_.x, body_.y, body_.z}, top = 30, on[3];
  for (auto& e : breakers_) {
    const Breaker* b = find_breaker(e.second);
    if (!b || !b->world || (b->closed_at && now_ - b->closed_at < 2 * kShutMs)) continue;
    float d = std::hypot(b->x - me[0], b->y - me[1]);
    // Only one we reach well before whoever is after us.
    if (no_compass_ && !nav_map().playable(b->x, b->y, b->z)) continue;  // those at the edge lead out of the area
    if (d < 3 || d > top || d + 3 > std::hypot(b->x - from[0], b->y - from[1])) continue;
    top = d, best = b;
  }
  if (!best || !nav_map().nearest_main(best->x, best->y, best->z, on) || std::hypot(on[0] - best->x, on[1] - best->y) > 2)
    return false;
  float at[3] = {best->x, best->y, best->z};
  std::vector<float> in;
  if (!nav_map().walk_route(me, at, in) || in.size() < 3) return false;
  // The way in, to go on in the same direction and not back out.
  size_t n = in.size();
  float px = n >= 6 ? in[n - 6] : me[0], py = n >= 6 ? in[n - 5] : me[1];
  float ix = best->x - px, iy = best->y - py, il = std::max(0.1f, float(std::hypot(ix, iy)));
  for (int i = 0; i < 60; i++) {
    float p[3];
    if (!nav_map().random_point(seed_, p)) return false;
    float dx = p[0] - best->x, dy = p[1] - best->y, d = std::hypot(dx, dy);
    if (d < 12 || d > 50) continue;
    std::vector<float> out;
    if (!nav_map().walk_route(at, p, out) || out.size() < 3) continue;
    float ox = out[0] - best->x, oy = out[1] - best->y, ol = std::max(0.1f, float(std::hypot(ox, oy)));
    if ((ix * ox + iy * oy) / (il * ol) < 0.3f) continue;
    // Out on the other side: it doesn't close behind who only turns about in it.
    if (best->h > 0 && breaker_side(*best, px, py) == breaker_side(*best, out[0], out[1])) continue;
    in.insert(in.end(), {at[0], at[1], at[2]});
    in.insert(in.end(), out.begin(), out.end());
    route_.swap(in);
    route_jump_.clear();
    route_i_ = 0;
    LOGI("[bot %s] running for the chase breaker at %.1f, %.1f", cfg_.name.c_str(), best->x, best->y);
    return true;
  }
  return false;
}

// ---- hiding spots ----

// The spots of this map from its file, and those players used, also in earlier matches; shared by all bots.
// The second kind is kept in `dir`, in a file named like the map's navmesh dump.
static std::vector<HidingSpot>& hiding_spots(const std::string& dir) {
  static std::vector<HidingSpot> spots;
  static std::string map;
  if (map != nav_map().path()) {
    map = nav_map().path(), spots.clear();
    for (auto& h : nav_map().hay()) spots.push_back({h.x, h.y, h.z, hide_enter(h.id)});
    size_t used = 0;
    for (auto& s : read_spots(learned_before(nav_map().world()))) add_spot(spots, s), used++;
    if (!dir.empty() && !map.empty()) {
      std::ifstream f((std::filesystem::path(dir) / nav_map().name).string(), std::ios::binary);
      for (auto& s : read_spots({std::istreambuf_iterator<char>(f), {}})) add_spot(spots, s), used++;
    }
    if (!spots.empty()) LOGI("[bot] %zu hiding spots known on this map, %zu seen in use before", spots.size(), used);
  }
  return spots;
}


// Near enough, and nothing between our eyes and their chest. Without the map's walls: clear ground between us.
bool Peer::in_view(const float* p) const {
  float me[3] = {body_.x, body_.y, body_.z}, d = std::hypot(p[0] - me[0], p[1] - me[1]);
  if (on_nav_ && nav_map().solids_known()) {
    float eye[3] = {me[0], me[1], me[2] + 1.6f}, chest[3] = {p[0], p[1], p[2] + 1.3f};
    return d < 30 && !nav_map().blocked(eye, chest);
  }
  return d < 4 || (d < 30 && (!on_nav_ || nav_walkable(nav_map().graph(), me, p)));
}

// Another player gets into a hiding spot or out of one.
void Peer::on_hide_move(uint32_t player, const std::vector<uint8_t>& args) {
  std::vector<uint8_t> jump;
  float p[3];
  switch (read_hide_move(args, &jump)) {
    case HideMove::Enter: {
      // Into the spot we are in: whoever is inside gets pushed out.
      if (hide_step_ && hide_step_ < 3 && player_pos(player, p) && far_from(check_, p[0], p[1]) < 5 && same_object(jump, check_.jump))
        pushed_ = true;
      Hidden h;
      h.jump = jump;
      if (placed_ && !dead_ && player_pos(player, p) && in_view(p)) {
        float dx = p[0] - body_.x, dy = p[1] - body_.y;
        h.saw = std::hypot(dx, dy) < 4 || dx * body_.fx + dy * body_.fy > 0;
      }
      auto n = noticed_.find(player);
      h.pursuer = n != noticed_.end() && n->second;
      hidden_[player] = h;
      if (h.saw) LOGI("[bot %s] saw %08x jump into a hiding spot", cfg_.name.c_str(), player);
      break;
    }
    case HideMove::Inside: {
      auto it = hidden_.find(player);
      if (it == hidden_.end() || !player_pos(player, p)) return;
      it->second.inside = true;
      auto& known = hiding_spots(spot_dir_);
      HidingSpot s{p[0], p[1], p[2], it->second.jump};
      if (!add_spot(known, s)) return;
      LOGI("[bot %s] learned a hiding spot at %.1f %.1f %.1f (%zu known)", cfg_.name.c_str(), p[0], p[1], p[2], known.size());
      if (!on_nav_ || spot_dir_.empty()) return;  // without the map's navmesh we can't tell which map it is
      std::error_code ec;
      std::filesystem::create_directories(spot_dir_, ec);
      std::ofstream f((std::filesystem::path(spot_dir_) / nav_map().name).string(), std::ios::app | std::ios::binary);
      f << spot_text(s);
      if (!f.flush()) LOGW("[bot %s] could not save the hiding spot in %s", cfg_.name.c_str(), spot_dir_.c_str());
      break;
    }
    case HideMove::Leave:
    case HideMove::Out:
      hidden_.erase(player);
      break;
    default:
      break;
  }
}

// Whether to look into a hiding spot now. Most of the time bots don't: only when a pursuer they had noticed
// jumped in before their eyes, or when their target must be close but is nowhere to be seen.
void Peer::consider_spots(uint64_t now) {
  if (checking_ || now - considered_at_ < 4000 || !on_nav_ || hiding_spots(spot_dir_).empty()) return;
  considered_at_ = now;
  const HidingSpot* pick = nullptr;
  float q[3];
  if (attacks()) {
    for (auto& e : hidden_) {
      Hidden& h = e.second;
      if (!h.saw || !h.pursuer || !h.inside || h.considered || !player_pos(e.first, q)) continue;
      h.considered = true;
      if (!roll(my_skill().check)) continue;
      for (auto& s : hiding_spots(spot_dir_))
        if (far_from(s, q[0], q[1]) < 1.5f && in_play(s)) pick = &s;
    }
  }
  if (!pick && player_pos(contract_target_, q)) {
    auto h = hidden_.find(contract_target_);
    bool hides = h != hidden_.end();
    float d = std::hypot(q[0] - body_.x, q[1] - body_.y);
    bool unsure = hides ? !h->second.saw : !in_view(q);
    if (!hides || d >= 15) looks_ = 0;
    if (unsure && d < 15 && (roll(hides ? my_skill().check : my_skill().check / 5) || (hides && my_skill().check >= 50 && ++looks_ >= 3))) {
      looks_ = 0;
      // Any known spot nearby will do: the bot doesn't know which one.
      std::vector<const HidingSpot*> near;
      for (auto& s : hiding_spots(spot_dir_))
        if (far_from(s, body_.x, body_.y) < 20 && in_play(s)) near.push_back(&s);
      seed_ = seed_ * 1103515245u + 12345u;
      if (!near.empty()) pick = near[(seed_ >> 16) % near.size()];
    }
  }
  if (!pick) return;
  check_ = *pick;
  checking_ = true;
  check_until_ = now + 20000;
  goal_at_ = 0;
  route_.clear();
  route_i_ = 0;
  LOGI("[bot %s] checks the hiding spot at %.1f %.1f", cfg_.name.c_str(), check_.x, check_.y);
}

// Not beyond the border: some hay stands right behind it.
bool Peer::in_play(const HidingSpot& s) const {
  const float at[3] = {s.x, s.y, s.z};
  return !nav_map().outside(at);
}

// Chased: heads for a hiding spot it reaches well before whoever is after it.
bool Peer::nav_hide(const float* from) {
  const HidingSpot* best = nullptr;
  float top = 40;
  for (auto& s : hiding_spots(spot_dir_)) {
    float d = far_from(s, body_.x, body_.y);
    if (d < 5 || d > top || d + 8 > far_from(s, from[0], from[1]) || !in_play(s)) continue;
    bool taken = false;
    float p[3];
    for (auto& h : hidden_) taken |= player_pos(h.first, p) && far_from(s, p[0], p[1]) < 1.5f;
    for (const Peer* o : all_peers()) taken |= o != this && (o->hide_step_ || o->hiding_) && far_from(s, o->check_.x, o->check_.y) < 1.5f;
    if (!taken) top = d, best = &s;
  }
  if (!best) return false;
  float at[3] = {best->x, best->y, best->z};
  if (!nav_go(at)) return false;
  check_ = *best;
  hiding_ = true;
  LOGI("[bot %s] running for the hiding spot at %.1f %.1f", cfg_.name.c_str(), check_.x, check_.y);
  return true;
}

// Jumps into check_. Whoever is inside gets pushed out: its own game does that when it sees us come in.
void Peer::jump_in(uint64_t now) {
  checking_ = pushed_ = false;
  hide_step_ = 1;
  hide_at_ = now;
  hide_from_[0] = body_.x, hide_from_[1] = body_.y, hide_from_[2] = body_.z;
  route_.clear();
  route_i_ = 0;
  float dx = check_.x - body_.x, dy = check_.y - body_.y, d = std::hypot(dx, dy);
  if (d > 0.1f) body_.fx = dx / d, body_.fy = dy / d;
  send_msgs({rmc_call(0x3007, player_, 41, unhex("010001")), transition(1, session_time(now), check_.jump)});
}

// In (1 s), a look round (1.5-4 s) or a stay out of sight (10-20 s), and out again on the side it came from.
void Peer::hide_step(uint64_t now) {
  body_.speed = 0;
  body_.gait = 0x08;
  uint64_t t = now - hide_at_;
  auto between = [&](const float* a, const float* b, float f) {
    f = std::max(0.0f, std::min(1.0f, f));
    body_.x = a[0] + (b[0] - a[0]) * f, body_.y = a[1] + (b[1] - a[1]) * f, body_.z = a[2] + (b[2] - a[2]) * f;
  };
  float spot[3] = {check_.x, check_.y, check_.z};
  if (hide_step_ == 1) {
    between(hide_from_, spot, float(t) / float(kHideInMs));
    if (t < kHideInMs) return;
    hide_step_ = 2;
    hide_at_ = now;
    seed_ = seed_ * 1103515245u + 12345u;
    hide_stay_ = tucked_ ? 10000 + (seed_ >> 16) % 10000 : 1500 + (seed_ >> 16) % 2500;
    send_msgs({transition(0, session_time(now), hide_inside())});
  } else if (hide_step_ == 2) {
    if (pushed_) hide_stay_ = std::min(hide_stay_, t + 200), pushed_ = false, seen_at_ = now;  // as the Deck did
    if (t < hide_stay_) return;
    hide_step_ = 3;
    hide_at_ = now;
    float dx = hide_from_[0] - spot[0], dy = hide_from_[1] - spot[1], d = std::hypot(dx, dy);
    if (d < 0.1f) dx = 1, dy = 0, d = 1;
    dx /= d, dy /= d;
    hide_from_[0] = spot[0] + dx * kHideOutMetres, hide_from_[1] = spot[1] + dy * kHideOutMetres;
    body_.fx = dx, body_.fy = dy;
    send_msgs({transition(1, session_time(now), hide_leave(dx, dy))});
  } else {
    between(spot, hide_from_, (float(t) - 100) / float(kHideOutMs - 100));
    if (t < kHideOutMs) return;
    hide_step_ = 0;
    tucked_ = false;
    goal_at_ = 0;
    send_msgs({rmc_call(0x3007, player_, 41, unhex("010081")), transition(0, session_time(now), hide_out())});
  }
}

// ---- attacking ----

// Is this player close enough for a hit, and up?
bool Peer::can_hit(uint32_t player, uint64_t now, float reach, float* at, bool stun) const {
  auto h = hidden_.find(player);  // in a hiding spot: only a kill, and only by who saw it go in
  if (h != hidden_.end() && (stun || !h->second.saw || !h->second.inside)) return false;
  auto it = down_until_.find(player);
  if (it != down_until_.end() && now < it->second) return false;
  if (!player_pos(player, at)) return false;
  if (muted(now)) return false;
  if (player == host_player_ && (host_pos_.acting || now - host_pos_at_ > 1000)) return false;
  auto other = others_.find(player);
  if (other != others_.end() && (other->second.pos.acting || now - other->second.at > 1000)) return false;
  for (const Peer* o : all_peers())
    if (o->player_ == player && (o->stun_step_ || o->hide_step_ || !o->spawned_)) return false;
  if (std::hypot(at[0] - body_.x, at[1] - body_.y) > reach || std::fabs(at[2] - body_.z) >= 1) return false;
  // Not through a closed chase breaker, nor through a wall. Off the navmesh (hay, a ledge) walls aren't known.
  float me[3] = {body_.x, body_.y, body_.z}, z;
  if (nav_gate_between(shut_places(), me, at)) return false;
  return !on_nav_ || h != hidden_.end() || !nav_map().height(me[0], me[1], me[2], 1.2f, &z) ||
         !nav_map().height(at[0], at[1], at[2], 1.2f, &z) || nav_walkable(nav_map().graph(), me, at);
}

void Peer::hit(uint64_t now, uint32_t victim, const float* at, bool stun, float poison_s, bool charge) {
  float fx = host_fx_, fy = host_fy_;
  for (const Peer* o : all_peers())
    if (o->player_ == victim) fx = o->body_.fx, fy = o->body_.fy;
  if (others_.count(victim)) fx = others_[victim].fx, fy = others_[victim].fy;
  if (Passer w; crowd_.find(victim, now, &w) && (w.vx != 0 || w.vy != 0)) fx = w.vx, fy = w.vy;
  float dx = at[0] - body_.x, dy = at[1] - body_.y, d = std::hypot(dx, dy);
  if (d > 0.1f) body_.fx = dx / d, body_.fy = dy / d;
  hit_at_ = now;
  // The attacker's later transitions name this hit too, and its numbering runs on.
  hit_time_ = session_time(now);
  hit_victim_ = victim, hit_open_ = true;
  hit_stun_ = stun;
  // Where a hidden or poisoned victim's attacker moves wasn't recorded: it stays.
  hit_motion_ = hidden_.count(victim) || poison_s > 0 ? HitMotion{} : hit_motion(stun, from_behind({body_.x, body_.y, body_.z}, {at[0], at[1], at[2]}, fx, fy));
  hit_from_[0] = body_.x, hit_from_[1] = body_.y, hit_from_[2] = body_.z;
  std::copy(at, at + 3, hit_to_);
  stun_told_ = !stun;
  route_.clear();
  route_i_ = 0;
  goal_at_ = 0;
  Spot from{body_.x, body_.y, body_.z}, to{at[0], at[1], at[2]};
  send_msgs({rmc_call(0x207, player_, 40, charge ? charge_args(victim, session_time(now), from, to, fx, fy, stun)
                                                 : hit_args(victim, session_time(now), from, to, fx, fy, stun, hidden_.count(victim) != 0, poison_s))});
  LOGI("[bot %s] tries to %s %08x from %.1f m", cfg_.name.c_str(), stun ? "stun" : poison_s > 0 ? "poison" : "kill", victim, double(d));
}

bool Peer::real_player(uint32_t player) {
  for (const Peer* o : all_peers())
    if (o->player_ == player) return false;
  return player != 0 && player >> 22 != kClsNpc;
}

bool Peer::in_our_smoke(uint32_t player) const {
  float p[3];
  if (!player_pos(player, p)) return false;
  for (auto& e : clouds_) {
    const CloudSeen& s = e.second;
    if (s.cloud.user == player_ && s.cloud.kind == kSmokeCloud && now_ >= s.from && now_ < s.until &&
        std::hypot(p[0] - s.cloud.at.x, p[1] - s.cloud.at.y) <= s.cloud.radius)
      return true;
  }
  return false;
}

// A pursuer that stands in our smoke, or that we noticed close by: go and stun it. Whether a bot dares to without
// smoke is a matter of how alert it is (`notice`), decided once per meeting.
void Peer::pick_counter(uint64_t now) {
  float p[3];
  auto free = [&](uint32_t player) {
    auto it = down_until_.find(player);
    return !hidden_.count(player) && (it == down_until_.end() || now >= it->second) && player_pos(player, p) &&
           std::fabs(p[2] - body_.z) < 1.5f && in_view(p);
  };
  bool able = attacks() && contracts_ok_ && now - spawned_at_ >= 8000 && now - respawned_at_ >= 4000 && now >= dazzled_until_;
  if (counter_) {
    bool still = false;
    for (auto& c : contracts_) still |= c.first == counter_ && c.second == player_;
    if (able && still && now < counter_until_ && free(counter_) && std::hypot(p[0] - body_.x, p[1] - body_.y) < 10) return;
    counter_ = 0;
    route_.clear(), route_i_ = 0, goal_at_ = 0;
  }
  if (!able || now < counter_at_) return;
  float near = 8;
  bool smoked = false;
  for (auto& c : contracts_) {
    if (c.second != player_ || !free(c.first)) continue;
    bool smoke = in_our_smoke(c.first);
    if (!smoke && !(noticed_.count(c.first) && noticed_[c.first])) continue;
    float d = std::hypot(p[0] - body_.x, p[1] - body_.y);
    if (d < near) near = d, counter_ = c.first, smoked = smoke;
  }
  if (!counter_) return;
  counter_at_ = now + (smoked ? 1000 : 8000);
  if (!smoked && !roll(30 + my_skill().notice * 7 / 10)) {
    counter_ = 0;
    return;
  }
  counter_until_ = now + 6000;
  route_.clear(), route_i_ = 0, goal_at_ = 0;
  LOGI("[bot %s] goes to stun its pursuer %08x, %.0f m away%s", cfg_.name.c_str(), counter_, double(near), smoked ? " in our smoke" : "");
}

// A target of ours that somebody else just killed, near enough to finish the body while the host lets us. Nobody
// does it every time.
void Peer::pick_finish(uint64_t now) {
  auto walk = [&](const Fallen& f) { return std::hypot(f.body.at.x - body_.x, f.body.at.y - body_.y); };
  for (auto it = fallen_.begin(); it != fallen_.end();) it = now - it->second.at > 10000 ? fallen_.erase(it) : std::next(it);
  if (finish_) {
    auto f = fallen_.find(finish_);
    if (f != fallen_.end() && now < f->second.until && attacks()) return;
    finish_ = 0;
    route_.clear(), route_i_ = 0, goal_at_ = 0;
  }
  if (!attacks() || !contracts_ok_ || strike_at_ || now < poison_until_ || now < dazzled_until_ || now - respawned_at_ < 4000 || recovering(now)) return;
  for (auto& e : fallen_) {
    Fallen& f = e.second;
    if (f.considered || f.killer == player_ || now >= f.until || now - f.at < 700) continue;  // 0.7 s to see it
    f.considered = true;
    float to[3] = {f.body.at.x, f.body.at.y, f.body.at.z};
    if (std::fabs(to[2] - body_.z) > 1.5f || walk(f) / kRunPace + 1.0f > float(f.until - now) / 1000 || !in_view(to)) continue;
    bool taken = false;
    for (const Peer* o : all_peers()) taken |= o != this && o->finish_ == e.first;
    if (taken || !roll(focus_ ? 100 : 40 + my_skill().reaction * 6 / 10)) continue;
    finish_ = e.first;
    route_.clear(), route_i_ = 0, goal_at_ = 0;
    LOGI("[bot %s] goes to finish %08x, %.1f m away, killed by %08x", cfg_.name.c_str(), finish_, double(walk(f)), f.killer);
    return;
  }
}

// A teammate that was stunned, near enough to help up before it gets up by itself. One helper is enough.
void Peer::pick_revive(uint64_t now, bool busy) {
  constexpr uint64_t kDownMs = 6000;
  for (auto it = stunned_.begin(); it != stunned_.end();) it = now - it->second.at > kDownMs ? stunned_.erase(it) : std::next(it);
  float p[3];
  if (revive_) {
    if (!busy && stunned_.count(revive_) && player_pos(revive_, p)) return;
    revive_ = 0;
    route_.clear(), route_i_ = 0, goal_at_ = 0;
  }
  if (busy || !team_mode_ || busy_hitting(now) || now < dazzled_until_) return;
  for (auto& [player, s] : stunned_) {
    if (s.considered || player == player_ || !same_team(player, player_) || now - s.at < 500 || !player_pos(player, p)) continue;
    s.considered = true;
    float d = std::hypot(p[0] - body_.x, p[1] - body_.y);
    if (std::fabs(p[2] - body_.z) > 1.5f || uint64_t(1000 * (d / kRunPace + 0.8f)) + kReviveMs > kDownMs - (now - s.at) || !in_view(p)) continue;
    bool taken = false;
    for (const Peer* o : all_peers()) taken |= o != this && o->revive_ == player;
    if (taken || !roll(50 + my_skill().reaction / 2)) continue;
    revive_ = player;
    route_.clear(), route_i_ = 0, goal_at_ = 0;
    LOGI("[bot %s] goes to help its teammate %08x up, %.1f m away", cfg_.name.c_str(), player, double(d));
    return;
  }
}

// Next to it: M2All_WantsInteract {u32 whom, u16 9, u8 kind 0, f32 now, f32 when it is up}, as recorded.
void Peer::revive(uint64_t now) {
  float p[3];
  if (!revive_ || dead_ || muted(now) || stun_step_ || !player_pos(revive_, p)) return;
  if (std::hypot(p[0] - body_.x, p[1] - body_.y) > 1.5f || std::fabs(p[2] - body_.z) > 1) return;
  std::vector<uint8_t> a;
  put32(a, revive_);
  put16(a, 9);
  a.push_back(0);
  for (float t : {session_time(now), session_time(now) + kReviveMs / 1000.0f}) {
    uint32_t v;
    std::memcpy(&v, &t, 4);
    put32(a, v);
  }
  body_.fx = p[0] - body_.x, body_.fy = p[1] - body_.y;
  if (float l = std::hypot(body_.fx, body_.fy); l > 0.05f) body_.fx /= l, body_.fy /= l;
  else body_.fx = 1, body_.fy = 0;
  revive_until_ = now + kReviveMs + 200;
  LOGI("[bot %s] helps its teammate %08x up", cfg_.name.c_str(), revive_);
  stunned_.erase(revive_);
  revive_ = 0;
  route_.clear(), route_i_ = 0, goal_at_ = 0;
  send_msgs({rmc_call(0x3007, player_, 42, a)});
}

// On a roof with its target right below: jumps down onto it.
// Recorded once: the victim stood on a narrow ledge above, 1.5 m away. No walkable ground there, so only where the climb
// goes on past that spot; it continues from there afterwards.
bool Peer::grab_kill(uint64_t now) {
  float at[3], h;
  uint32_t t = contract_target_;
  if (!attacks() || muted(now) || !contracts_ok_ || !t || hidden_.count(t) || now - respawned_at_ < 8000 || (hit_at_ && now - hit_at_ < 5000) || recovering(now)) return false;
  if (auto d = down_until_.find(t); d != down_until_.end() && now < d->second) return false;
  if (!player_pos(t, at)) return false;
  for (const Peer* o : all_peers())
    if (o->player_ == t && (o->stun_step_ || o->hide_step_ || !o->spawned_)) return false;
  float dx = at[0] - body_.x, dy = at[1] - body_.y, d = std::hypot(dx, dy), up = at[2] - body_.z;
  float me[3] = {body_.x, body_.y, body_.z};
  if (nav_gate_between(shut_places(), me, at)) return false;
  if (d < 0.5f || d > 1.8f || up < -0.8f || up > 1.2f || nav_map().height(at[0], at[1], at[2], 0.6f, &h)) return false;
  const auto& steps = climbing_->steps;
  size_t on = climb_i_;
  for (; on < steps.size(); on++) {
    const ClimbStep& s = steps[on];
    if (s.method == 41 || s.ms > now - climb_at_ + 4000) return false;
    if (!s.method && std::hypot(s.x - at[0], s.y - at[1]) < 0.8f && std::fabs(s.z - at[2]) < 0.8f) break;
  }
  if (on == steps.size()) return false;
  float fx = host_fx_, fy = host_fy_;
  for (const Peer* o : all_peers())
    if (o->player_ == t) fx = o->body_.fx, fy = o->body_.fy;
  if (others_.count(t)) fx = others_[t].fx, fy = others_[t].fy;
  body_.fx = dx / d, body_.fy = dy / d;
  hit_at_ = now;
  hit_time_ = session_time(now);
  hit_victim_ = t, hit_open_ = true;
  hit_stun_ = false, stun_told_ = true;
  hit_motion_ = grab_motion();
  hit_from_[0] = body_.x, hit_from_[1] = body_.y, hit_from_[2] = body_.z;
  hit_to_[0] = steps[on].x, hit_to_[1] = steps[on].y, hit_to_[2] = steps[on].z;
  climb_i_ = on;
  climb_at_ = now + hit_motion_.end_ms - steps[on].ms;
  send_msgs({rmc_call(0x207, player_, 40, grab_args(t, hit_time_, {body_.x, body_.y, body_.z}, {at[0], at[1], at[2]}, fx, fy))});
  LOGI("[bot %s] kills %08x on a ledge, from the wall", cfg_.name.c_str(), t);
  return true;
}

bool Peer::drop_kill(uint64_t now) {
  float at[3], h;
  uint32_t t = contract_target_;
  if ((climbing_ && !climb_ground_) || !attacks() || muted(now) || !contracts_ok_ || !t || hidden_.count(t) || now - respawned_at_ < 8000 || (hit_at_ && now - hit_at_ < 5000) || recovering(now)) return false;
  if (auto d = down_until_.find(t); d != down_until_.end() && now < d->second) return false;
  if (!player_pos(t, at)) return false;
  for (const Peer* o : all_peers())
    if (o->player_ == t && (o->stun_step_ || o->hide_step_ || !o->spawned_)) return false;
  float dx = at[0] - body_.x, dy = at[1] - body_.y, d = std::hypot(dx, dy), up = body_.z - at[2];
  if (up < 3 || up > 9.5f || d < 1 || d > 4.5f || !nav_map().height(at[0], at[1], at[2], 1.2f, &h)) return false;
  const float eye[3] = {body_.x + dx / d * 0.5f, body_.y + dy / d * 0.5f, body_.z + 1.5f}, chest[3] = {at[0], at[1], at[2] + 1.2f};
  if (nav_map().blocked(eye, chest)) return false;
  // Nothing to land on in between.
  for (float f : {0.5f, 0.75f, 1.0f})
    if (nav_map().height(body_.x + dx * f, body_.y + dy * f, at[2] + up / 2 + 0.5f, up / 2 - 0.5f, &h)) return false;
  float fx = host_fx_, fy = host_fy_;
  for (const Peer* o : all_peers())
    if (o->player_ == t) fx = o->body_.fx, fy = o->body_.fy;
  if (others_.count(t)) fx = others_[t].fx, fy = others_[t].fy;
  climbing_.reset();
  above_until_ = 0;
  body_.fx = dx / d, body_.fy = dy / d;
  hit_at_ = now;
  hit_time_ = session_time(now);
  hit_victim_ = t, hit_open_ = true;
  hit_stun_ = false, stun_told_ = true, landed_ = false;
  hit_motion_ = drop_motion();
  hit_from_[0] = body_.x, hit_from_[1] = body_.y, hit_from_[2] = body_.z;
  std::copy(at, at + 3, hit_to_);
  route_.clear(), route_i_ = 0, goal_at_ = 0;
  send_msgs({rmc_call(0x207, player_, 40, drop_args(t, hit_time_, {body_.x, body_.y, body_.z}, {at[0], at[1], at[2]}, fx, fy)),
             rmc_call(0x3007, player_, 41, unhex("010001"))});
  LOGI("[bot %s] jumps down on %08x from %.1f m above", cfg_.name.c_str(), t, double(up));
  return true;
}

// At the body: the stab.
void Peer::finish(uint64_t now) {
  auto f = fallen_.find(finish_);
  if (f == fallen_.end() || now >= f->second.until || busy_hitting(now) || muted(now)) return;
  // Until then the body still falls and the killer is still at it: the stab isn't seen and does nothing. Players
  // finished one 3.3 to 5.3 s after the host's verdict, never sooner.
  if (now - f->second.at < 3300) return;
  const Body& b = f->second.body;
  float dx = b.at.x - body_.x, dy = b.at.y - body_.y, d = std::hypot(dx, dy);
  float me[3] = {body_.x, body_.y, body_.z}, at[3] = {b.at.x, b.at.y, b.at.z};
  if (d > 1.4f || std::fabs(b.at.z - body_.z) > 1 || nav_gate_between(shut_places(), me, at)) return;
  if (d > 0.1f) body_.fx = dx / d, body_.fy = dy / d;
  hit_at_ = now;
  hit_time_ = session_time(now);
  hit_victim_ = finish_;
  hit_stun_ = false, stun_told_ = true;
  hit_motion_ = finish_motion();
  std::copy(me, me + 3, hit_from_), std::copy(at, at + 3, hit_to_);
  route_.clear(), route_i_ = 0, goal_at_ = 0;
  // The recorded height is that of the body's hip, not of the ground.
  auto args = finish_args(finish_, hit_time_, {me[0], me[1], me[2]}, {at[0], at[1], at[2] + 0.19f}, b.fx, b.fy);
  send_msgs({rmc_call(0x207, player_, 40, args)});
  // Bots don't hear each other, and the host doesn't pass a finish on.
  for (Peer* o : all_peers())
    if (o != this && o->player_ == finish_) o->finished(player_, args);
  LOGI("[bot %s] finishes %08x on the ground from %.1f m", cfg_.name.c_str(), finish_, double(d));
  fallen_.erase(f);
  finish_ = 0;
}

// Which of our contracts to go after (choose_target).
void Peer::pick_target(uint64_t now) {
  target_picked_at_ = now;
  std::vector<TargetView> all;
  if (contracts_ok_)
    for (auto& c : contracts_) {
      if (c.first != player_) continue;
      TargetView t;
      t.player = c.second;
      float q[3];
      if (player_pos(t.player, q)) t.metres = std::hypot(q[0] - body_.x, q[1] - body_.y);
      auto it = down_until_.find(t.player);
      t.down = it != down_until_.end() && now < it->second;
      t.real = real_player(t.player);
      for (const Peer* o : all_peers()) {
        t.hunters += o != this && o->spawned_ && o->contract_target_ == t.player;
      }
      all.push_back(t);
    }
  bool acting = now < poison_until_ || strike_at_ != 0;
  uint32_t pick = 0;
  if (focus_) {
    float near = 1e9f;
    for (auto& t : all)
      if (t.real && !t.down && t.metres < near) near = t.metres, pick = t.player;
    // Nobody to kill: up to the real player who hunts us, for a stun.
    if (!pick && contracts_ok_)
      for (auto& c : contracts_) {
        float q[3];
        auto it = down_until_.find(c.first);
        if (c.second != player_ || !real_player(c.first) || (it != down_until_.end() && now < it->second) || !player_pos(c.first, q)) continue;
        float d = std::hypot(q[0] - body_.x, q[1] - body_.y);
        if (d < near) near = d, pick = c.first;
      }
  }
  if (!pick) pick = choose_target(all, contract_target_, acting, now, &target_until_, &seed_);
  if (pick == contract_target_) return;
  contract_target_ = pick;
  strike_at_ = 0;
  target_check_at_ = now + 1000;
  checking_ = false;
  if (all.size() > 1) LOGI("[bot %s] goes after %08x, one of %zu targets", cfg_.name.c_str(), pick, all.size());
}

// What there is to see of another player.
Sighting Peer::sight(uint32_t player, const float* at) const {
  Sighting s;
  s.at = {at[0], at[1], at[2]};
  float dx = at[0] - body_.x, dy = at[1] - body_.y, d = std::hypot(dx, dy);
  s.in_view = in_view(at) && !hidden_.count(player);
  s.ahead = d < 2 || dx * body_.fx + dy * body_.fy > 0;
  if (player == host_player_) {
    s.running = (host_bits_ & 0x04) != 0;
    s.blended = host_blended_;
    s.off_ground = on_nav_ && !nav_map().street(at[0], at[1], at[2], 1.2f);
  } else if (auto o = others_.find(player); o != others_.end()) {
    s.running = (o->second.bits & 0x04) != 0;
    s.blended = o->second.blended;
    s.off_ground = on_nav_ && !nav_map().street(at[0], at[1], at[2], 1.2f);
  } else {
    for (const Peer* p : all_peers())
      if (p->player_ == player) s.running = p->running_, s.blended = p->blended_;
  }
  return s;
}

// Assassinate: looks for players among the crowd by what they do, and locks the one it is surest of. The host then gives us
// the contract, and takes it back when we let go.
void Peer::lock_tick(uint64_t now) {
  float dt = std::min(0.5f, float(now - hunch_at_) / 1000.0f);
  if (now - hunch_at_ < 100) return;
  hunch_at_ = now;
  std::vector<uint32_t> all;
  if (host_player_) all.push_back(host_player_);
  for (auto& o : others_) all.push_back(o.first);
  for (const Peer* p : all_peers())
    if (p != this && p->player_ && !others_.count(p->player_)) all.push_back(p->player_);
  bool able = spawned_ && placed_ && !dead_ && attacks();
  std::vector<TargetLock::View> views;
  Spot me{body_.x, body_.y, body_.z};
  for (uint32_t p : all) {
    float at[3];
    auto down = down_until_.find(p);
    if (!able || (down != down_until_.end() && now < down->second) || !player_pos(p, at)) {
      hunches_.erase(p);
      continue;
    }
    Sighting s = sight(p, at);
    s.anybody = true;
    Suspicion& su = hunches_[p];
    su.see(s, me, dt * float(my_skill().notice) / 50.0f);
    views.push_back({p, su.level(), std::hypot(at[0] - me.x, at[1] - me.y), s.in_view});
  }
  // Up to whoever it takes for a player, near enough for a lock.
  float most = 0.6f, near = 1e9f;
  uint32_t suspect = 0;
  for (auto& v : views)
    if (v.in_view && v.sure >= most && (v.sure > most || v.metres < near)) most = v.sure, near = v.metres, suspect = v.player;
  if (suspect) stalked_ = suspect, stalked_at_ = now;
  else if (now - stalked_at_ > kLockLostMs) stalked_ = 0;
  bool free = able && !climbing_ && !leaping_ && !hide_step_ && !stun_step_ && !chaser_ && now - respawned_at_ >= 4000 && now - spawned_at_ >= 8000 &&
              !out_of_action(now) && now >= dazzled_until_ && !muted_until_;
  auto main_target = [&](uint32_t a, uint32_t b) {
    std::vector<uint8_t> d{0x8d};
    put32(d, a), put32(d, b);
    d.push_back(0);
    return update(player_, 2, d);
  };
  auto name = [&](const char* what) { LOGI("[bot %s] %s %08x", cfg_.name.c_str(), what, lock_.target()); };
  auto tell = [&](uint32_t target) {
    my_target_ = target;
    std::vector<uint8_t> d{0x8e};
    put32(d, target);
    d.push_back(0);
    send_msgs({update(player_, 2, d)});
  };
  switch (lock_.step(now, views, free)) {
    case TargetLock::Say::Look: name("thinks this is a player:"), send_msgs({main_target(0, lock_.target())}); break;
    case TargetLock::Say::Seen: send_msgs({main_target(lock_.target(), 0)}); break;
    case TargetLock::Say::Locked: name("locks"), tell(lock_.target()); break;
    case TargetLock::Say::LetGo: name("lets go of"), send_msgs({main_target(0, 0)}); break;
    case TargetLock::Say::Free: tell(0); break;
    case TargetLock::Say::Nothing: break;
  }
}

// Kills our contract target within reach, and stuns a pursuer within reach once we are sure who it is.
// Both take a moment, so a bot is never faster than a person.
void Peer::fight(uint64_t now) {
  // Whoever stuns also tells everyone the pursuer is out of it (the Deck, 1 s after its stun).
  if (!stun_told_ && now - hit_at_ >= 1000 && game_info_) {
    stun_told_ = true;
    send_msgs({rmc_call(0x3007, game_info_, 71, escape_args(hit_victim_, player_, 10, 0, session_time(now), 0))});
  }
  float dt = std::min(0.5f, float(now - fight_at_) / 1000.0f);
  if (now - fight_at_ < 100 || top_pace(now) <= 0) return;
  fight_at_ = now;
  if (!attacks() || !spawned_ || dead_ || stun_step_ || getting_up(now) || out_of_action(now) || now < dazzled_until_ || throwing(now) || hide_step_ || leaping_ || climbing_ || !placed_ || !contracts_ok_ || cfg_.pose != 0) {
    strike_at_ = 0;
    suspects_.clear();
    noticed_.clear();
    return;
  }
  if (charge_at_) return;
  if (finish_) {
    finish(now);
    return;
  }
  Spot me{body_.x, body_.y, body_.z};
  uint32_t victim = 0;
  bool stun = false;
  float at[3], best[3] = {0, 0, 0};
  std::set<uint32_t> hunters;
  for (auto& c : contracts_) {
    if (c.second != player_ || !player_pos(c.first, at)) continue;
    hunters.insert(c.first);
    Sighting s = sight(c.first, at);
    float d = std::hypot(at[0] - me.x, at[1] - me.y);
    Suspicion& su = suspects_[c.first];
    su.see(s, me, dt * float(my_skill().notice) / 50.0f);
    if (c.first == chaser_ || (focus_ && s.in_view && real_player(c.first))) su.chased();
    bool sure = su.level() >= 0.6f;
    if (sure != noticed_[c.first]) {
      noticed_[c.first] = sure;
      LOGI("[bot %s] %s its pursuer %08x (%.0f m away%s)", cfg_.name.c_str(), sure ? "noticed" : "lost track of",
           c.first, double(d), s.blended ? ", blended" : "");
    }
    if ((sure || c.first == counter_) && !victim && can_hit(c.first, now, 2.3f, at, true)) {
      victim = c.first, stun = true;
      std::copy(at, at + 3, best);
    }
  }
  for (auto it = suspects_.begin(); it != suspects_.end();) {
    if (hunters.count(it->first)) {
      ++it;
      continue;
    }
    noticed_.erase(it->first);
    it = suspects_.erase(it);
  }
  auto fooled = disguised_.find(contract_target_);
  if (!victim && contract_target_ && !hunters.count(contract_target_) &&
      (fooled == disguised_.end() || !fooled->second || runs(contract_target_)) &&
      can_hit(contract_target_, now, hidden_.count(contract_target_) ? 2.4f : 2.0f, at, false)) {
    victim = contract_target_;
    std::copy(at, at + 3, best);
  }
  // Not right after our own spawn or last attack.
  if (now - spawned_at_ < 8000 || now - respawned_at_ < (stun ? 4000 : 8000) || (hit_at_ && now - hit_at_ < (stun ? 2500 : 5000)) || (now < poison_until_ && !stun) ||
      recovering(now, stun) || just_landed(now))
    victim = 0;
  if (!victim) {
    strike_at_ = 0;
    return;
  }
  if (!strike_at_ || strike_victim_ != victim) {
    seed_ = seed_ * 1103515245u + 12345u;
    strike_victim_ = victim;
    strike_at_ = (focus_ && real_player(victim)) || (stun && in_our_smoke(victim)) ? now + 100 : now + uint64_t(float((stun ? 350 : running_ && burst_from_ > 0 ? 150 : 500) + (seed_ >> 16) % (running_ && burst_from_ > 0 && !stun ? 350 : 900)) * my_skill().delay());
    return;
  }
  if (now < strike_at_) return;
  strike_at_ = 0;
  if (stun || !poison(now, victim, best)) hit(now, victim, best, stun);
  if (stun) suspects_.erase(victim), noticed_.erase(victim);
}

// A kill of a target that is within reach, by poison if we have it: it drops only later, and nobody saw us do it.
bool Peer::poison(uint64_t now, uint32_t victim, const float* at) {
  for (auto& a : abilities_) {
    if (!a.info || a.info->id != kAbilityPoison || now < a.ready_at || hidden_.count(victim)) continue;
    if (std::hypot(at[0] - body_.x, at[1] - body_.y) > a.info->strength || !roll(my_skill().abilities)) continue;
    a.ready_at = now + cooldown_ms(*a.info);
    a.off_at = now + a.info->on_ms;
    poison_until_ = now + uint64_t(a.info->seconds * 1000) + 1000;  // the host's answer takes a moment
    hit(now, victim, at, false, a.info->seconds);
    send_msgs({rmc_call(0x587, ability_mgr_, 129, ability_args(kAbilityPoison, true, player_, {}, cfg_.craft))});
    return true;
  }
  return false;
}

// ---- abilities ----

constexpr float kThrowMetres = 2.1f;   // a smoke bomb or firecrackers land this far ahead of the thrower
constexpr float kKnifeMin = 3, kKnifeMax = 12;  // a guess: the recorded throws were all from close by

constexpr float kGunMin = 4;           // closer than that a blade is quicker
constexpr uint64_t kGunDrawMs = 580;   // before it aims

constexpr uint64_t kTrapMs = 60000;    // a guess: how long a tripwire bomb waits for somebody

// Looks for a use for one of them, five times a second.
void Peer::use_abilities(uint64_t now) {
  if (now - ability_at_ < 200 || top_pace(now) <= 0) return;
  ability_at_ = now;
  if (next_loadout_ && !abilities_[0].off_at && !abilities_[1].off_at && !abilities_[0].cloud && !abilities_[1].cloud) {
    cfg_.loadout = next_loadout_;
    next_loadout_ = nullptr;
  }
  if (!cfg_.loadout) return;
  for (int i = 0; i < 2; i++) abilities_[i].info = ability_info(cfg_.loadout->abilities[i], cfg_.craft);
  if (!attacks() || my_skill().abilities <= 0 || !spawned_ || dead_ || stun_step_ || hide_step_ || leaping_ || climbing_ || !placed_ ||
      !contracts_ok_ || cfg_.pose != 0 || muted(now) || gun_step_ || charge_at_ || throwing(now) || out_of_action(now) || now < dazzled_until_ || busy_hitting(now) ||
      now - spawned_at_ < 8000 || now - respawned_at_ < 8000 || recovering(now) || just_landed(now))
    return;
  float me[2] = {body_.x, body_.y};
  // The pursuer we know of (open chase, or noticed), else the target.
  uint32_t hunter = 0;
  float h[3] = {0, 0, 0}, t[3] = {0, 0, 0}, hd = 1e9f, td = 1e9f;
  auto usable = [&](uint32_t player, float* p) {
    auto down = down_until_.find(player);
    return player_pos(player, p) && !hidden_.count(player) && (down == down_until_.end() || now >= down->second) &&
           std::fabs(p[2] - body_.z) < 2.5f && in_view(p);
  };
  for (auto& c : contracts_) {
    float p[3];
    bool known = c.first == chaser_ || (noticed_.count(c.first) && noticed_[c.first]);
    if (!usable(c.first, p)) continue;
    if (float m[3]; c.second != player_ && team_mode_ && same_team(c.second, player_) && player_pos(c.second, m))  // after a mate, and it shows
      known = runs(c.first) && std::hypot(p[0] - m[0], p[1] - m[1]) < 10;
    else if (c.second != player_) continue;
    if (!known) continue;
    float d = std::hypot(p[0] - me[0], p[1] - me[1]);
    if (d < hd) hd = d, hunter = c.first, std::copy(p, p + 3, h);
  }
  bool hunting = contract_target_ && contract_target_ != hunter && usable(contract_target_, t);
  if (hunting) td = std::hypot(t[0] - me[0], t[1] - me[1]);
  bool flees = runs(contract_target_) || (focus_ && real_player(contract_target_));
  for (auto& a : abilities_) {
    if (!a.info || a.info->id == kAbilityPoison || now < a.ready_at || now < declined_[a.info->id]) continue;  // poison: in fight
    uint32_t at = 0;
    const float* where = nullptr;
    if (a.info->id == kAbilityKnives) {
      // Slows a target that runs away, or whoever chases us.
      if (hunting && flees && td > kKnifeMin && td < kKnifeMax) at = contract_target_, where = t;
      else if (chaser_ && hunter == chaser_ && hd > kKnifeMin && hd < 8) at = hunter, where = h;
    } else if (a.info->id == kAbilitySmoke) {
      // Stops a pursuer that is nearly there, or a target about to be killed that could still stun us.
      if (hunter && hd < (hunter == chaser_ ? 5 : 4)) at = hunter, where = h;
      else if (hunting && td < 4) at = contract_target_, where = t;
    } else if (a.info->id == kAbilityDisguise) {
      // Before anybody chases us: a pursuer looks for somebody else, a target sees nobody it knows.
      if (hunter && !chaser_ && hd > 6) at = hunter, where = h;
      else if (hunting && !flees && !chaser_ && td > 8 && td < 25) at = contract_target_, where = t;
    } else if (a.info->id == kAbilityDecoy) {
      // Leads a pursuer away that is after us, with a civilian beside us.
      if (hunter && hd > 3 && hd < 15 && crowd_.nearest(me[0], me[1], a.info->strength, now)) at = hunter, where = h;
    } else if (a.info->id == kAbilityBodyguard) {
      // Stuns whoever comes for us.
      if (hunter && hd > 3 && hd < 15 && crowd_.nearest(me[0], me[1], a.info->strength, now)) at = hunter, where = h;
    } else if (a.info->id == kAbilityCharge) {
      // Straight at a pursuer, for a stun, or at a target that is too far for a blade. In 2 s a charge gets 12 m far.
      float mine[3] = {body_.x, body_.y, body_.z};
      auto clear = [&](const float* p, float d) {
        return d > 2.5f && d < 9 && std::fabs(p[2] - body_.z) < 1 && !nav_gate_between(shut_places(), mine, p) && nav_walkable(nav_map().graph(), mine, p);
      };
      if (hunter && clear(h, hd)) at = hunter, where = h;
      else if (hunting && !hunter && clear(t, td)) at = contract_target_, where = t;
    } else if (a.info->id == kAbilityMorph) {
      // Hides us among people who look the same.
      if (hunter && !chaser_ && hd > 4 && hd < 15) at = hunter, where = h;
    } else if (a.info->id == kAbilityMute) {
      // Everybody around is hit. Best for a pursuer that is nearly there: it can't hit us for that long, and we get
      // away or stun it. Now and then for a target, that can't stun us then.
      if (hunter && hd < std::min(hunter == chaser_ ? 5.0f : 4.5f, a.info->strength)) at = hunter, where = h;
      else if (hunting && td < std::min(3.5f, a.info->strength)) {
        if (roll(60)) at = contract_target_, where = t;
        else declined_[a.info->id] = now + 5000;
      }
    } else if (a.info->id == kAbilityGun) {
      // From where nobody disturbs us, at a target too far for a blade.
      if (hunting && !hunter && !chaser_ && !counter_ && td > kGunMin && td < a.info->strength) at = contract_target_, where = t;
    } else if (a.info->id == kAbilityTeleport) {
      // Away from a pursuer that can't get here before we are gone.
      if (hunter && hd < 30 && hd > (chaser_ ? 6 * (a.info->seconds + 1) : 8) && find_landing(h, a.info->strength, landing_)) at = hunter, where = h;
    } else if (a.info->id == kAbilityTripwire) {
      // Left for a pursuer who is still far enough for it to be armed in time.
      if (hunter && !chaser_ && hd > 6 && hd < 20) at = hunter, where = h;
    } else if (a.info->id == kAbilityClosure) {
      // Shuts the way behind us, or in front of a target that runs.
      if (chaser_ && hunter == chaser_ && hd > 3) at = hunter, where = h;
      else if (hunting && flees && td > 4 && td < 20) at = contract_target_, where = t;
      if (at && open_breakers(a.info->strength).empty()) at = 0;
    } else {
      // Dazzles from further away.
      if (hunter && hd > 2 && hd < 9) at = hunter, where = h;
      else if (hunting && flees && td > 2 && td < 9) at = contract_target_, where = t;
    }
    if (!at) continue;
    // Nobody throws behind them: turn first, unless it lands close enough as it is.
    float dx = where[0] - me[0], dy = where[1] - me[1], d = std::hypot(dx, dy);
    bool ready = (!a.info->cloud_ms && a.info->id != kAbilityKnives && a.info->id != kAbilityGun && a.info->id != kAbilityCharge) || dx * body_.fx + dy * body_.fy > 0.8f * d ||
                 (a.info->id == kAbilitySmoke && std::hypot(dx - body_.fx * kThrowMetres, dy - body_.fy * kThrowMetres) < 2.2f);
    bool aiming = now < aim_until_ && aim_for_ == a.info->id;
    if (!aiming && !roll(my_skill().abilities)) {  // not this time: think again in a while
      declined_[a.info->id] = now + 3000;  // most chances are gone in a few seconds
      continue;
    }
    if (!ready) {
      if (!aiming) aim_until_ = now + 1200, aim_for_ = a.info->id;
      aim_[0] = dx / d, aim_[1] = dy / d;
      return;
    }
    if (a.info->cloud_ms || a.info->id == kAbilityKnives) throw_ability(now, a, at, where);
    else if (a.info->id == kAbilityGun) aim_gun(now, at, where);
    else if (a.info->id == kAbilityCharge) charge(now, a, at, where);
    else quiet_ability(now, a);
    return;
  }
}

// Bursts forward. It hits whoever it was meant for once that is in reach, or nobody.
void Peer::charge(uint64_t now, Ability& a, uint32_t target, const float* at) {
  float dx = at[0] - body_.x, dy = at[1] - body_.y, d = std::hypot(dx, dy);
  aim_until_ = strike_at_ = 0;
  if (d > 0.1f) body_.fx = dx / d, body_.fy = dy / d;
  charge_at_ = now, charge_for_ = target, charge_stun_ = target != contract_target_, charge_hit_ = false;
  a.ready_at = now + cooldown_ms(*a.info);
  a.off_at = now + a.info->on_ms;
  route_.clear(), route_i_ = 0, goal_at_ = 0;
  send_msgs({transition(1, session_time(now), charge_state(body_.fx, body_.fy)),
             rmc_call(0x587, ability_mgr_, 129, ability_args(kAbilityCharge, true, player_)),
             rmc_call(0x807, sound_, 128, ability_sound_args(kChargeSound, player_))});
  LOGI("[bot %s] charges at %08x, %.1f m away", cfg_.name.c_str(), target, double(d));
}

// Up against a wall, or nobody left to run at.
void Peer::end_charge(uint64_t now) {
  charge_for_ = 0;
  for (auto& a : abilities_)
    if (a.off_at && a.info->id == kAbilityCharge) a.off_at = now;
  stand();
}

// Four charges of a real player: from standing or walking 2.3 m/s after 0.2 s, 3.5 after 0.5 s, 5 to 6 after 0.8 s and
// 7.5 to 8.3 from 1.1 s on. That is a sprint times the ability's boost of 1.3. Whoever runs already is taken to keep that.
static const float kChargePace = 7.9f, kChargeGain = 6.5f;
void Peer::charge_step(uint64_t now, float dt) {
  float at[3], z;
  if (charge_hit_ || !charge_for_) {
    stand();
    return;
  }
  if (!player_pos(charge_for_, at)) {
    end_charge(now);
    return;
  }
  if (can_hit(charge_for_, now, 2.0f, at, charge_stun_)) {
    uint32_t victim = charge_for_;
    charge_for_ = 0, charge_hit_ = true;
    hit(now, victim, at, charge_stun_, 0, true);
    if (charge_stun_) suspects_.erase(victim), noticed_.erase(victim);
    return;
  }
  // It can steer a little, but not turn back.
  float dx = at[0] - body_.x, dy = at[1] - body_.y;
  if (dx * body_.fx + dy * body_.fy > 0) face(dx, dy, dt);
  float pace = std::min(kChargePace, std::max(1.0f, pace_) + kChargeGain * dt);
  float me[3] = {body_.x, body_.y, body_.z}, to[3] = {body_.x + body_.fx * pace * dt, body_.y + body_.fy * pace * dt, body_.z};
  if (nav_gate_between(shut_places(), me, to) || !nav_map().height(to[0], to[1], to[2], 1.2f, &z) || !nav_walkable(nav_map().graph(), me, to)) {
    end_charge(now);
    return;
  }
  body_.x = to[0], body_.y = to[1], body_.z = z;
  pace_ = pace;
  body_.speed = std::min(kSprintSpeed, kRunSpeed * pace / kRunPace);
  body_.gait = pace > kRunPace + 0.3f ? 0x04 : 0x00;
}

// It only aims now: nothing is used up until it shoots.
void Peer::aim_gun(uint64_t now, uint32_t target, const float* at) {
  aim_until_ = strike_at_ = 0;
  gun_step_ = 1, gun_at_ = now, gun_victim_ = target;
  route_.clear(), route_i_ = 0, goal_at_ = 0;
  send_msgs({transition(1, session_time(now), gun_aim_state(target))});
  LOGI("[bot %s] aims the hidden gun at %08x, %.1f m away", cfg_.name.c_str(), target, double(std::hypot(at[0] - body_.x, at[1] - body_.y)));
}

// As recorded: the hit, 67 ms later the shot, its sound and the ability's "on", 2 s later the gun is put away.
void Peer::gun_timer(uint64_t now) {
  if (!gun_step_) return;
  if (dead_ || stun_step_ || dazed_until_ > now) {
    gun_step_ = 0;
    return;
  }
  auto a = std::find_if(std::begin(abilities_), std::end(abilities_), [](const Ability& b) { return b.info && b.info->id == kAbilityGun; });
  if (a == std::end(abilities_)) {
    gun_step_ = 0;
    return;
  }
  if (gun_step_ == 1) {
    float p[3];
    auto down = down_until_.find(gun_victim_);
    bool there = gun_victim_ == contract_target_ && !hidden_.count(gun_victim_) && (down == down_until_.end() || now >= down->second) && player_pos(gun_victim_, p) &&
                 std::fabs(p[2] - body_.z) < 3 && std::hypot(p[0] - body_.x, p[1] - body_.y) < a->info->strength + 3 && in_view(p);
    if (!there || muted(now) || chaser_ || now < dazzled_until_ || now < coming_until_) {
      if (now - gun_at_ < 600) return;  // nobody lowers it sooner
      gun_step_ = 0;
      declined_[kAbilityGun] = now + 3000;
      send_msgs({transition(3, session_time(now), gun_lost_state()), transition(5, session_time(now), gun_away_state())});
      LOGI("[bot %s] lost %08x out of its aim", cfg_.name.c_str(), gun_victim_);
      return;
    }
    if (now - gun_at_ < kGunDrawMs + uint64_t(a->info->seconds * 1000)) return;
    float fx = host_fx_, fy = host_fy_;
    for (const Peer* o : all_peers())
      if (o->player_ == gun_victim_) fx = o->body_.fx, fy = o->body_.fy;
    if (others_.count(gun_victim_)) fx = others_[gun_victim_].fx, fy = others_[gun_victim_].fy;
    Spot me{body_.x, body_.y, body_.z}, at{p[0], p[1], p[2]};
    // Unlike a blade's, this hit is not one on us: our later moves go on naming the one before.
    hit_at_ = now, hit_victim_ = gun_victim_, hit_open_ = true, hit_stun_ = false, stun_told_ = true;
    hit_motion_ = HitMotion{};
    hit_from_[0] = me.x, hit_from_[1] = me.y, hit_from_[2] = me.z;
    std::copy(p, p + 3, hit_to_);
    gun_step_ = 2, gun_at_ = now;
    a->ready_at = now + cooldown_ms(*a->info);
    a->off_at = now + 67 + a->info->on_ms;
    // The shot's move goes out with the hit, as from a player who isn't the host.
    send_msgs({rmc_call(0x207, player_, 40, shot_args(gun_victim_, session_time(now), me, at, fx, fy)),
               transition(3, session_time(now), gun_shot_state(gun_victim_, {hit_to_[0], hit_to_[1], hit_to_[2] + 1.53f}))});
    LOGI("[bot %s] shoots %08x from %.1f m", cfg_.name.c_str(), gun_victim_, double(std::hypot(at.x - me.x, at.y - me.y)));
  } else if (gun_step_ == 2 && now - gun_at_ >= 67) {
    gun_step_ = 3;
    send_msgs({rmc_call(0x807, sound_, 128, ability_sound_args(kGunSound, player_)),
               rmc_call(0x587, ability_mgr_, 129, ability_args(kAbilityGun, true, player_, {}, cfg_.craft))});
  } else if (gun_step_ == 3 && now - gun_at_ >= 2066) {
    gun_step_ = 0;
    send_msgs({transition(5, session_time(now), gun_away_state())});
  }
}

std::vector<uint32_t> Peer::near_enemies(float reach) const {
  std::set<uint32_t> players{host_player_};
  for (auto& o : others_) players.insert(o.first);
  for (const Peer* o : all_peers()) players.insert(o->player_);
  std::vector<uint32_t> out;
  float p[3];
  for (uint32_t player : players)
    if (player != player_ && !same_team(player, player_) && player_pos(player, p) &&
        std::hypot(p[0] - body_.x, p[1] - body_.y) <= reach && std::fabs(p[2] - body_.z) < 3)
      out.push_back(player);
  return out;
}

bool Peer::runs(uint32_t player) const {
  uint8_t bits = player == host_player_ ? host_bits_ : 0;
  if (auto o = others_.find(player); o != others_.end()) bits = o->second.bits;
  for (const Peer* o : all_peers())
    if (o->player_ == player) bits = o->bits_;
  return (bits & 0x04) != 0;
}

std::vector<uint32_t> Peer::open_breakers(float reach) const {
  std::vector<uint32_t> ids;
  for (auto& e : breakers_) {
    const Breaker* b = find_breaker(e.second);
    if (b && b->world && !(b->closed_at && now_ - b->closed_at < kShutMs) && e.first != passing_ &&
        std::hypot(b->x - body_.x, b->y - body_.y) <= reach && ids.size() < 30)
      ids.push_back(b->id);
  }
  return ids;
}

bool Peer::find_landing(const float* from, float reach, float* out) {
  float p[3], best = -1e9f;
  for (int i = 0; i < 200; i++) {
    if (!nav_map().random_point(seed_, p)) break;
    float d = std::hypot(p[0] - body_.x, p[1] - body_.y);
    if (d < 15 || d > reach || player_near(p, 10, player_)) continue;
    // Best where the pursuer doesn't see it.
    float away = std::hypot(p[0] - from[0], p[1] - from[1]);
    if (away < 20) continue;
    if (!nav_walkable(nav_map().graph(), from, p)) away += 30;
    if (away > best) best = away, std::copy(p, p + 3, out);
  }
  return best > 0;
}

void Peer::bring(const float* at) {
  bring_until_ = now_ + 30000;
  bring_there_ = at != nullptr;
  if (at) std::copy(at, at + 3, bring_at_);
}

void Peer::bring_timer(uint64_t now) {
  if (!bring_until_) return;
  if (now > bring_until_ || !on_nav_ || cfg_.pose != 0) {
    LOGW("[bot %s] could not be teleported: %s", cfg_.name.c_str(), !on_nav_ || cfg_.pose != 0 ? "no navmesh for this map" : "it was busy all the time");
    bring_until_ = 0;
    return;
  }
  if (!spawned_ || !placed_ || dead_ || stun_step_ || hide_step_ || leaping_ || climbing_ || teleport_step_ || finish_ || !host_pos_.has_pos ||
      throwing(now) || out_of_action(now) || busy_hitting(now) || now - respawned_at_ < 2000)
    return;
  const float reach = bring_there_ ? 18.0f : near_ > 0 ? std::max(near_, 10.0f) : 25.0f;
  float to[3] = {host_pos_.x, host_pos_.y, host_pos_.z};
  if (bring_there_) std::copy(bring_at_, bring_at_ + 3, to);
  float p[3], best = -1e9f;
  for (int i = 0; i < 4000; i++) {
    if (!nav_map().random_point(seed_, p)) break;
    float d = std::hypot(p[0] - to[0], p[1] - to[1]);
    if (d < 4 || d > reach || player_near(p, 3, player_)) continue;
    // On the same level if there is one, and not all in one place.
    float sc = std::min(nearest_bot(p[0], p[1]), 25.0f) - 3 * std::fabs(p[2] - to[2]);
    if (sc > best) best = sc, std::copy(p, p + 3, landing_);
  }
  bring_until_ = 0;
  if (best < -1e8f) {
    LOGW("[bot %s] could not be teleported: no free ground within %.0f m of you", cfg_.name.c_str(), double(reach));
    return;
  }
  coming_until_ = 0;
  brought_ = true;
  teleport_step_ = 2, teleport_at_ = now;
}

// As recorded: 53 {3} when the time is up, one second later 53 {4}, and like a respawn at the new place.
// Killed or stunned before that, it is called off with 53 {0}.
void Peer::teleport_timer(uint64_t now) {
  if (!teleport_step_) return;
  if (dead_ || stun_step_ || break_) {
    if (teleport_step_ < 3 && !brought_) send_msgs({rmc_call(0x207, player_, 53, {0})});
    teleport_step_ = 0, brought_ = false;
    return;
  }
  if (now < teleport_at_) return;
  if (teleport_step_ == 1) {
    teleport_step_ = 2, teleport_at_ = now + 1000;
    send_msgs({rmc_call(0x207, player_, 53, {3})});
  } else if (teleport_step_ == 2) {
    teleport_step_ = 3, teleport_at_ = now + 170;
    body_.x = landing_[0], body_.y = landing_[1], body_.z = landing_[2];
    route_.clear(), route_jump_.clear(), route_i_ = 0, goal_at_ = 0;
    uint32_t ms = uint32_t(session_time(now) * 1000.0f);
    if (!brought_) send_msgs({rmc_call(0x207, player_, 53, {4})});
    send_msgs({rmc_call(0x3007, player_, 41, unhex("010001")),
               rmc_call(0x207, player_, 27, post_respawn_args(body_.x, body_.y, body_.z, body_.fx, body_.fy, ms, true)),
               rmc_call(0x807, player_, 25, getting_relevant_args(body_.x, body_.y, body_.z, transitions_, transitions_ ? transition_at_ : -1.0f))});
    LOGI("[bot %s] teleported to %.1f, %.1f, %.1f", cfg_.name.c_str(), body_.x, body_.y, body_.z);
  } else {
    teleport_step_ = 0, brought_ = false;
    send_msgs({rmc_call(0x3007, player_, 41, unhex("010081")), transition(1, session_time(now), unhex("060a0e08000900000000000000"))});
  }
}

bool Peer::player_near(const float* p, float reach, uint32_t except) const {
  auto near = [&](const float* q) { return std::hypot(p[0] - q[0], p[1] - q[1]) <= reach && std::fabs(p[2] - q[2]) < 3; };
  std::set<uint32_t> players{host_player_};
  for (auto& o : others_) players.insert(o.first);
  for (const Peer* o : all_peers())
    if (o != this && o->spawned_ && o->placed_ && !o->dead_) players.insert(o->player_);
  for (uint32_t player : players) {
    float q[3];
    if (player != except && player_pos(player, q) && near(q)) return true;
  }
  float me[3] = {body_.x, body_.y, body_.z};
  return player_ != except && spawned_ && placed_ && !dead_ && near(me);
}

void Peer::quiet_ability(uint64_t now, Ability& a) {
  uint32_t id = a.info->id;
  AbilityUse use;
  if (id == kAbilityDisguise) {
    // Somebody else of this match: that character is loaded in every game for sure.
    std::vector<uint8_t> faces;
    for (auto& u : skins_used_)
      if (u.skin != cfg_.skin && !u.players.empty()) faces.push_back(u.skin);
    if (faces.empty() || !cfg_.skin) {
      declined_[id] = now + 10000;
      return;
    }
    roll(1);
    costume_ = faces[(seed_ >> 16) % faces.size()];
    costume_on_ = true;
    costume_at_ = now + 340;
  } else if (id == kAbilityClosure) {
    use.now_s = session_time(now);
    use.breakers = open_breakers(a.info->strength);
    for (uint32_t b : use.breakers)
      if (Breaker* k = find_breaker(b)) k->closed_at = now, k->closed_by = player_;
  }
  if (id == kAbilityMute) use.now_s = session_time(now), use.players = near_enemies(a.info->strength);
  if (id == kAbilityDecoy || id == kAbilityBodyguard) {
    use.npc = crowd_.nearest(body_.x, body_.y, a.info->strength, now);
    if (!use.npc) return;
    (id == kAbilityDecoy ? my_decoy_ : my_guard_) = use.npc;
  }
  a.ready_at = now + cooldown_ms(*a.info);
  a.off_at = now + a.info->on_ms;
  std::vector<std::vector<uint8_t>> out;
  if (id == kAbilityDecoy || id == kAbilityBodyguard) {
    // The civilian is the host's: it is told to run, away from who is after us, or to guard us from them.
    uint32_t from = chaser_;
    for (auto& c : contracts_)
      if (!from && c.second == player_) from = c.first;
    out.push_back(rmc_call(0x587, use.npc, 63, civilian_args(id)));
    out.push_back(rmc_call(0x587, use.npc, 20, decoy_args(id, player_, from)));
  }
  out.push_back(rmc_call(0x587, ability_mgr_, 129, ability_args(id, true, player_, use, cfg_.craft)));
  if (id == kAbilityClosure) out.push_back(rmc_call(0x807, sound_, 128, ability_sound_args(kClosureSound, player_)));
  if (id == kAbilityTeleport) {
    teleport_step_ = 1, teleport_at_ = now + uint64_t(a.info->seconds * 1000);
    float until = session_time(now) + a.info->seconds;
    uint32_t v;
    std::memcpy(&v, &until, 4);
    std::vector<uint8_t> t;
    put32(t, v);
    out.push_back(rmc_call(0x207, player_, 55, t));
  }
  send_msgs(out);
  LOGI("[bot %s] uses %s", cfg_.name.c_str(), a.info->name);
}

// What everybody has switched on, as the host tells it with every change.
// Counts it towards our streaks, and tells the host what that switches on or off.
void Peer::streak(Streaks::Event e) {
  if (!streaks_) streaks_ = pick_streaks(cfg_.level, uint32_t(cfg_.pid) * 2654435761u + ability_mgr_);
  for (auto& [id, on] : streaks_->count(e)) {
    LOGI("[bot %s] %s streak bonus %s", cfg_.name.c_str(), id == streaks_->loss ? "loss" : "kill", on ? "on" : "over");
    later_.push_back({now_ + 110, rmc_call(0x587, ability_mgr_, 129, ability_args(id, on, player_))});
    if (on && id == kStreakCooldowns)
      for (auto& a : abilities_)
        if (a.ready_at > now_) a.ready_at = now_ + (a.ready_at - now_) / 2;
  }
}

uint64_t Peer::cooldown_ms(const AbilityInfo& a) const {
  const bool half = streaks_ && streaks_->loss_on && streaks_->loss == kStreakCooldowns;
  return uint64_t(a.cooldown * (half ? 500 : 1000));
}

void Peer::on_active_abilities(const std::vector<uint8_t>& ds2) {
  std::vector<ActiveAbility> list;
  if (!read_active_abilities(ds2, &list)) return;
  std::set<uint32_t> disguised, closing, decoys;
  for (auto& a : list) {
    if (a.user == player_) continue;
    if (a.id == kAbilityMute) {
      // The entry stays in the list until it is over; the first sight of it counts.
      if (a.at == mute_seen_ || !spawned_ || dead_ || same_team(a.user, player_)) continue;
      mute_seen_ = a.at;
      // Each player's own game decides whether it is hit, by the distance: the user's list left out a bot 10 m away
      // with a radius of 30, and a player at its edge who was silenced all the same (live 2026-12-26).
      float p[3];
      bool near = player_pos(a.user, p) && std::hypot(p[0] - body_.x, p[1] - body_.y, p[2] - body_.z) <= a.radius;
      if (!near && std::find(a.players.begin(), a.players.end(), player_) == a.players.end()) continue;
      float seconds = std::max(0.0f, std::min(a.seconds, 10.0f)) * shorter(kResilienceMute);
      LOGI("[bot %s] muted by %08x for %.1f s", cfg_.name.c_str(), a.user, double(seconds));
      if (!muted_until_) send_msgs({rmc_call(0x207, player_, 49, {0x80})});
      muted_until_ = now_ + uint64_t(seconds * 1000);
      strike_at_ = 0;
    } else if (a.id == kAbilityDisguise) {
      disguised.insert(a.user);
      if (!disguised_.count(a.user)) disguised_[a.user] = !roll(my_skill().notice);
    } else if (a.id == kAbilityDecoy) {
      decoys.insert(a.user);
      if (decoys_.count(a.user)) continue;
      bool fooled = a.npc && a.user == contract_target_ && !roll(my_skill().notice);
      decoys_[a.user] = fooled ? a.npc : 0;
      if (fooled) LOGI("[bot %s] runs after the decoy of %08x", cfg_.name.c_str(), a.user);
    } else if (a.id == kAbilityClosure) {
      closing.insert(a.user);
      if (closing_.count(a.user)) continue;
      for (uint32_t id : a.breakers)
        if (Breaker* b = find_breaker(id)) b->closed_at = now_, b->closed_by = a.user;
      LOGI("[bot %s] %08x shut %zu chase breakers", cfg_.name.c_str(), a.user, a.breakers.size());
    }
  }
  closing_ = closing;
  for (auto it = decoys_.begin(); it != decoys_.end();) it = decoys.count(it->first) ? std::next(it) : decoys_.erase(it);
  for (auto it = disguised_.begin(); it != disguised_.end();) it = disguised.count(it->first) ? std::next(it) : disguised_.erase(it);
}

void Peer::throw_ability(uint64_t now, Ability& a, uint32_t target, const float* at) {
  float dx = at[0] - body_.x, dy = at[1] - body_.y, d = std::hypot(dx, dy);
  uint32_t id = a.info->id;
  aim_until_ = 0;
  // Knives fly straight at the target; the others land ahead of us, and we have turned already.
  if (!a.info->cloud_ms && d > 0.1f) body_.fx = dx / d, body_.fy = dy / d;
  throw_at_ = now;
  throw_knives_ = !a.info->cloud_ms;
  a.ready_at = now + cooldown_ms(*a.info);
  a.off_at = now + a.info->on_ms;
  strike_at_ = 0;
  std::vector<std::vector<uint8_t>> out;
  if (a.info->cloud_ms) {
    if (a.cloud) out.push_back({kDelete}), put32(out.back(), a.cloud);  // can't be: its cooldown is longer
    float reach = std::min(kThrowMetres, std::max(0.7f, d));
    // A little in the past, as after the way over the net: for a game whose clock is behind the time given, the
    // delay is over at once (it counts in 16 bits without a sign), and it shows no cloud.
    Cloud c = make_cloud(id, {body_.x + body_.fx * reach, body_.y + body_.fy * reach, at[2] + 1.28f}, player_, cfg_.craft, std::max(0.0f, session_time(now) - 0.1f));
    a.cloud = id_for(kClsCloud) + clouds_made_++ % 200;
    a.gone_at = now + (id == kAbilityTripwire ? kTrapMs : a.info->cloud_ms);
    out.push_back(create(a.cloud, cloud_data(c)));
    for (Peer* o : all_peers())
      if (o != this || id == kAbilityTripwire) o->on_cloud(a.cloud, c);
  } else {
    knife_victim_ = target;
    knife_step_ = 1;
  }
  AbilityUse use;
  use.target = target;
  // Class 30's first object: the host's ability manager.
  out.push_back(rmc_call(0x587, ability_mgr_, 129, ability_args(id, true, player_, use, cfg_.craft)));
  out.push_back(transition(1, session_time(now), throw_state(id, target, body_.fx, body_.fy, d > 0.1f ? (at[2] - body_.z) / d : 0)));
  send_msgs(out);
  LOGI("[bot %s] uses %s on %08x, %.1f m away", cfg_.name.c_str(), a.info->name, target, double(d));
}

// What follows a throw, and what others' abilities do to us.
void Peer::ability_timers(uint64_t now) {
  gun_timer(now);
  std::vector<std::vector<uint8_t>> out;
  if (costume_at_ && now >= costume_at_) {
    costume_at_ = 0;
    out.push_back(update(player_, 2, disguise_update(costume_, costume_on_)));
  }
  for (auto& a : abilities_) {
    bool disguise = a.off_at && a.info->id == kAbilityDisguise;
    // A disguise ends with a kill, a stun or our own death.
    if (disguise && (dead_ || stun_step_ || busy_hitting(now))) a.off_at = now;
    bool charges = a.off_at && a.info->id == kAbilityCharge;
    if (charges && (dead_ || stun_step_)) a.off_at = now;
    if (a.off_at && now >= a.off_at) {
      a.off_at = 0;
      if (charges) {
        // Without a hit nothing else ends its animation: the body would go on in it, running on the spot.
        if (!charge_hit_ && !dead_ && !stun_step_) out.push_back(transition(0, session_time(now), {0x04, 0x05}));
        charge_at_ = 0, charge_for_ = 0;
        out.push_back(rmc_call(0x807, sound_, 128, ability_sound_args(kChargeOverSound, player_)));
      }
      if (disguise) costume_ = cfg_.skin, costume_on_ = false, costume_at_ = now + 340;
      out.push_back(rmc_call(0x587, ability_mgr_, 129, ability_args(a.info->id, false, player_)));
    }
    if (auto c = clouds_.find(a.cloud); a.cloud && c != clouds_.end() && c->second.off)
      a.gone_at = std::min(a.gone_at, c->second.until - uint64_t(c->second.cloud.seconds * 1000) + a.info->cloud_ms);
    if (a.cloud && now >= a.gone_at) {
      out.push_back({kDelete});
      put32(out.back(), a.cloud);
      a.cloud = 0;
    }
  }
  bool down = dead_ || stun_step_;
  if (knife_step_ && (down || (knifed_step_ && knifed_at_ >= throw_at_))) knife_step_ = 0;
  if (knife_step_ == 1 && now - throw_at_ >= 110) {
    knife_step_ = 2;
    out.push_back(transition(2, session_time(now), {0x04, 0x54, 0x15}));
  }
  if (knife_step_ == 2 && now - throw_at_ >= 440) {
    knife_step_ = 3;
    out.push_back(transition(2, session_time(now), {0x04, 0x54, 0x16}));
    // Hidden or killed since: they miss.
    float p[3];
    auto it = down_until_.find(knife_victim_);
    if (player_pos(knife_victim_, p) && !hidden_.count(knife_victim_) && (it == down_until_.end() || now >= it->second)) {
      out.push_back(rmc_call(0x807, knife_victim_, 30, knife_hit_args(player_, cfg_.craft)));
      out.push_back(rmc_call(0x807, sound_, 128, ability_sound_args(kKnifeSound, knife_victim_)));
      for (Peer* o : all_peers())
        if (o->player_ == knife_victim_) o->on_knives(player_, ability_info(kAbilityKnives, cfg_.craft)->seconds);
    }
  }
  if (knife_step_ == 3 && now - throw_at_ >= 650) {
    knife_step_ = 0;
    out.push_back(transition(4, session_time(now), {0x04, 0x04, 0x01}));
  }
  // Hit by knives: a stumble in four steps, slower for 2.8 s (uncrafted), over 2 s later.
  if (knifed_step_) {
    static const struct { uint64_t at; uint8_t state; } steps[] = {{500, 0x2b}, {1000, 0x2c}, {2000, 0x2d}};
    uint64_t t = now - knifed_at_;
    if (knifed_step_ <= 3 && t >= steps[knifed_step_ - 1].at) {
      if (!down && !out_of_action(now) && !climbing_ && !leaping_ && !hide_step_)
        out.push_back(transition(0, session_time(now), {0x04, steps[knifed_step_ - 1].state}));
      knifed_step_++;
    }
    if (knifed_step_ > 3 && t >= knifed_ms_ + 2000) {
      knifed_step_ = 0;
      out.push_back(rmc_call(0x207, player_, 31, knife_slow_args(0)));
    }
  }
  tell_infection(now);
  if (corruption_ && clean_points_at_ && now >= clean_points_at_) {
    if (!corrupted_ && !dead_ && !break_ && spawned_)
      send_msgs({rmc_call(0x3007, game_info_, 75, survivor_args(player_, session_time(now)))});
    clean_points_at_ += 5000;
  }
  // The carrier's own game counts the time it holds the artifact.
  if (prize_points_at_ && now >= prize_points_at_) {
    if (dead_ || break_ || prize_.holder != player_) {
      prize_points_at_ = 0;
    } else {
      send_msgs({rmc_call(0x3007, game_info_, 76, prize_held_args(player_, session_time(now), 1.0f + 5.03f * float(prize_points_), prize_points_))});
      prize_points_++, prize_points_at_ += kPrizeEveryMs;
    }
  }
  if (muted_until_ && now >= muted_until_) {
    muted_until_ = 0;
    out.push_back(rmc_call(0x207, player_, 49, {0x00}));
    if (shorter(1) < 1) out.push_back(rmc_call(0x207, player_, 34, {0x01}));  // our perk made it shorter
  }
  if (dazed_until_ && now >= dazed_until_) {
    dazed_until_ = 0;
    if (!down) out.push_back(transition(1, session_time(now), {0x04, 0x79, 0x01, 0x00, 0x00}));
  }
  for (auto it = clouds_.begin(); it != clouds_.end();) {
    CloudSeen& s = it->second;
    if (now >= s.until) {
      it = clouds_.erase(it);
      continue;
    }
    const Cloud& c = s.cloud;
    float p[3] = {c.at.x, c.at.y, c.at.z - 1.28f};
    if (c.kind == kTripwireCloud && !s.off) {
      // Once armed it waits for the first one who gets near, except for who left it there.
      if (now < s.from || !player_near(p, c.inner, c.user)) {
        ++it;
        continue;
      }
      s.off = true;
      s.until = now + uint64_t(c.seconds * 1000);
    }
    if (!s.done && now >= s.from && c.user != player_ && !same_team(c.user, player_) && spawned_ && placed_ && !down && !hide_step_ && !climbing_ && !leaping_ &&
        std::hypot(p[0] - body_.x, p[1] - body_.y) <= c.radius && std::fabs(p[2] - body_.z) < 3) {
      float left = float(s.until - now) / 1000.0f;
      if (c.kind != kFirecrackerCloud) {
        s.done = true;
        left *= shorter(c.kind == kSmokeCloud ? kResilienceSmoke : kResilienceTrap);
        dazed_until_ = now + uint64_t(left * 1000);
        throw_at_ = 0, knife_step_ = 0;
        out.push_back(update(player_, 2, smoke_stun_update(session_time(now), left, c.user, c.kind)));
        out.push_back(transition(1, session_time(now), smoke_victim_state()));
        LOGI("[bot %s] in the %s of %08x for %.1f s", cfg_.name.c_str(), c.kind == kSmokeCloud ? "smoke" : "tripwire bomb", c.user, double(left));
      } else if ((p[0] - body_.x) * body_.fx + (p[1] - body_.y) * body_.fy > 0 && in_view(p)) {
        s.done = true;  // only for who looks that way
        dazzled_until_ = now + uint64_t(left * 1000 * shorter(kResilienceFirecrackers));
        LOGI("[bot %s] dazzled by the firecrackers of %08x", cfg_.name.c_str(), c.user);
      }
    }
    ++it;
  }
  if (!out.empty()) send_msgs(out);
}

float Peer::shorter(float part) const {
  bool perk = cfg_.loadout && cfg_.loadout->resilient && (cfg_.level == 0 || cfg_.level >= kResilienceLevel);
  return perk ? 1 - part : 1;
}

void Peer::on_knives(uint32_t user, float seconds) {
  if (!spawned_ || dead_ || stun_step_ || hide_step_) return;
  if (knifed_step_ && now_ - knifed_at_ < 1000) return;  // the same throw, heard twice
  knifed_at_ = now_;
  knifed_ms_ = seconds > 0 && seconds < 10 ? uint64_t(seconds * 1000) : 2800;
  knifed_ms_ = uint64_t(float(knifed_ms_) * shorter(kResilienceKnives));
  knifed_step_ = 1;
  std::vector<std::vector<uint8_t>> out{rmc_call(0x207, player_, 31, knife_slow_args(user))};
  if (!out_of_action(now_) && !climbing_ && !leaping_)
    out.push_back(transition(1, session_time(now_), {0x04, 0x19, 0x07, 0x01, 0x00, 0x00}));
  send_msgs(out);
  LOGI("[bot %s] hit by the knives of %08x", cfg_.name.c_str(), user);
}

void Peer::on_cloud(uint32_t obj, const Cloud& c) {
  if (clouds_.count(obj)) return;
  CloudSeen s;
  s.cloud = c;
  s.from = now_ + uint64_t(c.delay * 1000);
  s.until = s.from + (c.kind == kTripwireCloud ? kTrapMs : uint64_t(c.seconds * 1000));
  clouds_[obj] = s;
}

float Peer::nearest_bot(float x, float y) const {
  float best = 1e6f;
  for (const Peer* o : all_peers()) {
    if (o == this || !o->placed_ || o->dead_) continue;
    best = std::min(best, float(std::hypot(o->body_.x - x, o->body_.y - y)));
  }
  return best;
}

std::string Peer::status() const {
  static const char* names[] = {"probe", "syn", "connect", "participants", "joining", "joined", "live", "leaving", "gone"};
  char s[400];
  std::snprintf(s, sizeof s,
                "%s (pid %u): %s, station %08x player %08x, msgs in %llu out %llu, host calls %llu, handovers %llu (%llu given back), "
                "resends %llu, ids %d/%d, body %.1f %.1f %.1f (trail %zu, routes %d ok %d failed)",
                cfg_.name.c_str(), cfg_.pid, names[(int)state_], my_station_, player_, (unsigned long long)rx_msgs_,
                (unsigned long long)tx_msgs_, (unsigned long long)rmc_in_, (unsigned long long)migrations_in_,
                (unsigned long long)migrations_back_,
                (unsigned long long)resends_, idgen_answered_, idgen_asked_, double(body_.x), double(body_.y),
                double(body_.z), trail_.size(), routes_ok_, routes_failed_);
  return s;
}

}  // namespace acr::bots
