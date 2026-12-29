// Unit tests with vectors taken from real client traffic. No framework: exit code != 0 on failure.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <set>
#include <string>
#include <vector>
#include "services/matchmaker.h"
#include "core/writer.h"
#include "services/profile.h"
#include "services/rewards.h"
#include "services/rules.h"
#include "core/lzo.h"
#include "bots/navgraph.h"
#include "bots/abilities.h"
#include "bots/artifact.h"
#include "bots/chest.h"
#include "bots/climbs.h"
#include "bots/chase.h"
#include "bots/crowd.h"
#include "bots/forge.h"
#include "bots/hiding.h"
#include "bots/move.h"
#include "bots/learned.h"
#include "bots/nav.h"
#include "bots/parkour.h"
#include "bots/peer.h"
#include "core/log.h"
#include "crypto/kerberos.h"
#include "crypto/md5.h"
#include "crypto/sha256.h"
#include "dist/client_manifest.h"
#include "http/online_config.h"
#include "nat/upnp.h"
#include "net/socket.h"
#include <filesystem>
#include <fstream>
#include "prudp/packet.h"
#include "rmc/message.h"
#include "rmc/stream.h"
#include "services/registry.h"
#include "store/store.h"

static int g_fail = 0;
#define CHECK(x)                                                     \
  do {                                                               \
    if (!(x)) { std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #x); g_fail++; } \
  } while (0)

static std::vector<uint8_t> unhex(const char* h) {
  std::vector<uint8_t> v;
  auto nib = [](char c) { return (uint8_t)(c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10); };
  for (; h[0] && h[1]; h += 2) v.push_back((uint8_t)(nib(h[0]) << 4 | nib(h[1])));
  return v;
}

static void test_md5() {
  auto d = acr::crypto::md5(reinterpret_cast<const uint8_t*>("abc"), 3);
  CHECK(d == (acr::crypto::Md5Digest{0x90, 0x01, 0x50, 0x98, 0x3c, 0xd2, 0x4f, 0xb0, 0xd6, 0x96, 0x3f, 0x7d, 0x28,
                                     0xe1, 0x7f, 0x72}));
}

static void test_checksum() {
  // Client SYN captured from the PC game; last byte is the checksum with access key rsp8iTUt.
  auto pk = unhex("3f31200000000000000000000000a3");
  bool ok = false;
  auto p = acr::prudp::Packet::decode(pk.data(), pk.size(), "rsp8iTUt", &ok);
  CHECK(p.has_value());
  CHECK(ok);
  CHECK(p && p->type == acr::prudp::SYN);
  CHECK(p && p->encode("rsp8iTUt") == pk);
}

static void test_payload_roundtrip() {
  std::vector<uint8_t> plain(3000);
  for (size_t i = 0; i < plain.size(); i++) plain[i] = (uint8_t)(i % 7);
  for (bool z : {false, true}) {
    auto w = acr::prudp::encode_payload(plain, z);
    auto back = acr::prudp::decode_payload(w);
    CHECK(back && *back == plain);
  }
}

static void test_ticket_from_capture() {
  // Ticket the original service issued to PID 9510; key derived from "UbiDummyPwd".
  auto buf = unhex(
      "e1f23abccc9335d2939ac661e66c0698d209a8be86550f73dbf5ff5fc3be11722a3ca15188502db57cc6552fa6ab98837ccc8ee1");
  auto key = acr::crypto::derive_user_key(acr::crypto::kDummyPassword, 9510);
  auto plain = acr::crypto::kerberos_decrypt(key.data(), key.size(), buf);
  CHECK(plain.has_value());
  if (plain) {
    acr::rmc::Reader r(*plain);
    r.bytes(16);
    CHECK(r.u32() == 4096);
    auto inner = r.buffer();
    CHECK(inner.size() == 12);
  }
  // Tracking account (PID 105) ticket from the same session uses its own password.
  auto tbuf = unhex(
      "b6e1a2edd87ecb5fea36ff9775b3d8cbb857d015a7a1ab03573fc169d956b87341cee9b26003d6f06c5bee67fa6f7e5befb7bb6269"
      "af697ad869589a604ba4a74f41bf80c7141a5f350ffd96");
  auto tkey = acr::crypto::derive_user_key(acr::crypto::kTrackingPassword, 105);
  CHECK(acr::crypto::kerberos_decrypt(tkey.data(), tkey.size(), tbuf).has_value());
  // And our own tickets round-trip.
  std::vector<uint8_t> msg = {1, 2, 3, 4, 5};
  auto enc = acr::crypto::kerberos_encrypt(key.data(), key.size(), msg);
  auto dec = acr::crypto::kerberos_decrypt(key.data(), key.size(), enc);
  CHECK(dec && *dec == msg);
  enc[0] ^= 1;
  CHECK(!acr::crypto::kerberos_decrypt(key.data(), key.size(), enc));
}

static void test_rmc() {
  // 10.1 Login("Tracking") request as sent by the client (call id 14).
  auto raw = unhex("140000008a0e00000001000000" "0900547261636b696e6700");
  raw[0] = (uint8_t)(raw.size() - 4);
  auto m = acr::rmc::parse(raw);
  CHECK(m && m->is_request && m->proto == 10 && m->call_id == 14 && m->method == 1);
  acr::rmc::Reader r(m->body);
  CHECK(r.string() == "Tracking");

  auto ext = acr::rmc::build_response(7003, 5, 6, {0x0f, 0, 0, 0});
  auto e = acr::rmc::parse(ext);
  CHECK(e && !e->is_request && e->proto == 7003 && e->method == 6 && e->call_id == 5 && e->body.size() == 4);
  auto er = acr::rmc::parse(acr::rmc::build_error(42, 9, 0x80010002));
  CHECK(er && !er->success && er->error == 0x80010002 && er->call_id == 9);
}

static void test_stats() {
  acr::Store s;
  std::string dir = "acr_test_data";
  s.open(dir, 15);
  auto pid = s.login("tester_" + std::to_string(std::rand()), "pw");
  CHECK(pid.has_value());
  if (!pid) return;
  CHECK(!s.login(s.by_pid(*pid)->name, "wrong"));
  CHECK(s.by_pid(*pid)->credits == 15);
  // Values from the captured matches: XP accumulates, best score keeps the max.
  acr::StatRecord r;
  for (int v : {800, 5450, 11905}) { r.value = v; s.write_stat(*pid, 1, 1, r, 0); }
  CHECK(s.by_pid(*pid)->stats[1][1].value == 18155);
  for (int v : {800, 4950, 0}) { r.value = v; s.write_stat(*pid, 1, 19, r, 3); }
  CHECK(s.by_pid(*pid)->stats[1][19].value == 4950);
  for (int v : {8, 20, 24}) { r.value = v; s.write_stat(*pid, 1, 38, r, 2); }
  CHECK(s.by_pid(*pid)->stats[1][38].value == 24);
}

static void test_sha256() {
  using acr::crypto::sha256_hex;
  CHECK(sha256_hex(reinterpret_cast<const uint8_t*>(""), 0) ==
        "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
  CHECK(sha256_hex(reinterpret_cast<const uint8_t*>("abc"), 3) ==
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  std::string m = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
  CHECK(sha256_hex(reinterpret_cast<const uint8_t*>(m.data()), m.size()) ==
        "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
  std::string million(1000000, 'a');
  CHECK(sha256_hex(reinterpret_cast<const uint8_t*>(million.data()), million.size()) ==
        "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
}

static void test_client_manifest() {
  using namespace acr::dist;
  CHECK(is_safe_relative_path("dinput8.dll"));
  CHECK(is_safe_relative_path("acr/readme.txt"));
  CHECK(!is_safe_relative_path("../evil.dll"));
  CHECK(!is_safe_relative_path("a/../../b"));
  CHECK(!is_safe_relative_path("C:/Windows/x.dll"));
  CHECK(!is_safe_relative_path("/etc/passwd"));
  CHECK(!is_safe_relative_path("\\\\host\\share"));
  CHECK(!is_safe_relative_path("a//b"));
  CHECK(!is_safe_relative_path("dinput8.dll."));
  CHECK(is_protected_game_path("ACRMP.exe"));
  CHECK(is_protected_game_path("multi/DataPC.forge"));
  CHECK(!is_protected_game_path("dinput8.dll"));
  CHECK(resolve_url("http://h/acr/client/manifest.txt", "dinput8.dll") == "http://h/acr/client/dinput8.dll");
  CHECK(resolve_url("http://h", "x") == "http://h/x");
  CHECK(resolve_url("http://h/m.txt", "https://cdn/x") == "https://cdn/x");

  std::string h(64, 'a');
  Manifest m;
  std::string err;
  CHECK(m.parse("format = 1\nname = Test\nserver_host = 10.0.0.2\nacrmp_sha256 = " + h +
                "\nfile = dinput8.dll " + h + " 12\nfuture_key = ignored\n", err));
  CHECK(m.name == "Test" && m.server_host == "10.0.0.2" && m.files.size() == 1 && m.files[0].size == 12);
  CHECK(m.accepts_acrmp(std::string(64, 'A')));
  Manifest back;
  CHECK(back.parse(m.serialize(), err) && back.files.size() == 1 && back.files[0].sha256 == h);
  CHECK(!m.parse("file = ../x.dll " + h + " 1\n", err));
  CHECK(!m.parse("file = ACRMP.exe " + h + " 1\n", err));            // game files need game_file
  CHECK(!m.parse("game_file = ACRMP.exe " + h + " 1\n", err));       // ... and a url
  CHECK(m.parse("game_file = ACRMP.exe " + h + " 1 https://x/ACRMP.exe\n", err) && m.files[0].game_file);
  CHECK(!m.parse("format = 2\n", err));
}

static void test_client_file_server() {
  namespace fs = std::filesystem;
  fs::path dir = fs::temp_directory_path() / "acr_client_files_test";
  fs::remove_all(dir);
  fs::create_directories(dir / "sub");
  std::ofstream(dir / "dinput8.dll", std::ios::binary) << "abc";
  std::ofstream(dir / "sub" / "note.txt", std::ios::binary) << "hi";
  std::ofstream(dir / "ACRMP.exe", std::ios::binary) << "not ours";  // must not be published
  acr::Config cfg;
  cfg.public_ip = "192.0.2.7";
  cfg.client_files_dir = dir.string();
  cfg.client_server_name = "Unit";
  acr::OnlineConfigServer http(cfg);
  CHECK(http.load_client_files());
  acr::dist::Manifest m;
  std::string err;
  CHECK(m.parse(http.client_manifest(), err));
  CHECK(m.server_host == "192.0.2.7" && m.name == "Unit");
  CHECK(m.files.size() == 2);
  auto r = http.handle("/acr/client/dinput8.dll");
  CHECK(r.code == 200 && r.body == "abc");
  CHECK(http.handle("/acr/client/sub/note.txt?x=1").body == "hi");
  CHECK(http.handle("/acr/client/ACRMP.exe").code == 404);
  CHECK(http.handle("/acr/client/../acr_client_files_test/dinput8.dll").code == 404);
  CHECK(http.handle("/acr/client/manifest.txt").body == http.client_manifest());
  CHECK(http.handle("/OnlineConfigService.svc/GetOnlineConfig?onlineConfigID=x&target=client").code == 200);
  fs::remove_all(dir);
}

// Internet play: players on the server's own network get its LAN address, everyone else public_ip.
static void test_internet_addresses() {
  using acr::net::parse_ipv4;
  CHECK(acr::net::is_lan_ipv4(parse_ipv4("192.168.1.90")));
  CHECK(acr::net::is_lan_ipv4(parse_ipv4("10.0.0.5")));
  CHECK(acr::net::is_lan_ipv4(parse_ipv4("172.20.1.1")));
  CHECK(acr::net::is_lan_ipv4(parse_ipv4("127.0.0.1")));
  CHECK(!acr::net::is_lan_ipv4(parse_ipv4("172.32.0.1")));
  CHECK(!acr::net::is_lan_ipv4(parse_ipv4("25.19.211.95")));
  CHECK(!acr::net::is_lan_ipv4(parse_ipv4("203.0.113.7")));

  acr::Config c;
  c.public_ip = "203.0.113.7";
  c.lan_ip = "192.168.1.90";
  CHECK(c.address_for(parse_ipv4("198.51.100.4")) == "203.0.113.7");
  CHECK(c.address_for(parse_ipv4("192.168.1.20")) == "192.168.1.90");
  CHECK(c.address_for(parse_ipv4("127.0.0.1")) == "127.0.0.1");
  CHECK(c.address_for(0) == "203.0.113.7");
  CHECK(c.behind_same_router(parse_ipv4("192.168.1.20")));
  CHECK(!c.behind_same_router(parse_ipv4("198.51.100.4")));
  acr::OnlineConfigServer http(c);
  CHECK(http.config_json(parse_ipv4("198.51.100.4")).find("address=203.0.113.7;") != std::string::npos);
  CHECK(http.config_json(parse_ipv4("192.168.1.20")).find("address=192.168.1.90;") != std::string::npos);

  // A LAN-only server (public_ip private) hands everyone the same address, as before.
  acr::Config l;
  l.public_ip = "192.168.1.90";
  CHECK(l.address_for(parse_ipv4("192.168.1.20")) == "192.168.1.90");
  CHECK(!l.behind_same_router(parse_ipv4("192.168.1.20")));

  CHECK(c.user_allowed("anyone") == true);
  c.allowed_users = "M, PlayerTwo";
  CHECK(c.user_allowed("m"));
  CHECK(c.user_allowed("PlayerTwo"));
  CHECK(!c.user_allowed("stranger"));

  auto ports = acr::parse_port_list("7959, 9100,x,70000");
  CHECK(ports.size() == 2 && ports[0] == 7959 && ports[1] == 9100);
}

// Friend requests: the game lists requests sent TO it with GetDetailedList(2, reversed = true)
// (TaskRDV_GetFriendshipInvites) and the ones it sent with (2, false).
static void test_friend_requests() {
  acr::ServerContext ctx;
  std::filesystem::remove_all("acr_test_friends");  // fresh accounts every run
  ctx.store.open("acr_test_friends", 15);
  auto a = ctx.store.login("friend_a", "pw");
  auto b = ctx.store.login("friend_b", "pw");
  auto c3 = ctx.store.login("friend_c", "pw");
  CHECK(a && b && c3);
  if (!a || !b || !c3) return;
  acr::Dispatcher d;
  acr::register_game_services(d);
  auto conn = [](uint32_t pid) { auto c = std::make_shared<acr::prudp::Connection>(); c->pid = pid; return c; };
  auto ca = conn(*a), cb = conn(*b), cc = conn(*c3);
  auto call = [&](const acr::prudp::ConnectionPtr& c, uint32_t method, const std::vector<uint8_t>& body) {
    acr::rmc::Message m;
    m.proto = 20;
    m.method = method;
    m.call_id = 1;
    m.body = body;
    auto resp = acr::rmc::parse(d.dispatch(c, ctx, m, "test"));
    return resp ? resp->body : std::vector<uint8_t>{};
  };
  auto list = [&](const acr::prudp::ConnectionPtr& c, uint8_t rel, bool reversed) {
    acr::rmc::Writer w;
    w.u8(rel).boolean(reversed);
    auto body = call(c, 12, w.take());  // Reader keeps a reference
    acr::rmc::Reader r(body);
    std::vector<uint32_t> pids;
    for (uint32_t n = r.u32(); n--;) {
      pids.push_back(r.u32());
      r.string(); r.u8(); r.u32(); r.string();
    }
    return pids;
  };
  auto u32 = [](uint32_t v) { acr::rmc::Writer w; w.u32(v); return w.take(); };
  // A sends B a request (20.3 AddFriendWithDetails(pid, details, message)).
  {
    acr::rmc::Writer w;
    w.u32(*b).u32(0).string("hi");
    auto body = call(ca, 3, w.take());
    acr::rmc::Reader r(body);
    CHECK(r.u32() == *b);
    r.string();
    CHECK(r.u8() == 2);  // pending
  }
  CHECK(list(cb, 2, true) == std::vector<uint32_t>{*a});   // B sees the request it received
  CHECK(list(cb, 2, false).empty());
  CHECK(list(ca, 2, false) == std::vector<uint32_t>{*b});  // A sees the request it sent
  CHECK(list(ca, 2, true).empty());
  // A cannot accept its own request; B can.
  CHECK(call(ca, 5, u32(*b)) == std::vector<uint8_t>{0});
  CHECK(call(cb, 5, u32(*a)) == std::vector<uint8_t>{1});
  CHECK(list(ca, 1, false) == std::vector<uint32_t>{*b});
  CHECK(list(cb, 1, false) == std::vector<uint32_t>{*a});
  CHECK(list(ca, 2, false).empty() && list(cb, 2, true).empty());
  // Two requests crossing: C asks A, then A adds C back -> friends without an accept.
  {
    acr::rmc::Writer w;
    w.u32(*a).u32(0).string("");
    call(cc, 3, w.take());
    acr::rmc::Writer w2;
    w2.u32(*c3).u32(0).string("");
    auto body = call(ca, 3, w2.take());
    acr::rmc::Reader r(body);
    r.u32(); r.string();
    CHECK(r.u8() == 1);
  }
  CHECK(ctx.store.by_pid(*a)->friends.count(*c3) && ctx.store.by_pid(*c3)->friends.count(*a));
  CHECK(list(cc, 2, false).empty() && list(ca, 2, true).empty());
}

// Bot network peer: framing, join request and name splicing against the two-PC peer capture.
static void test_bot_move() {
  {
    using namespace acr::bots;
    auto f = [](uint32_t bits) { float v; std::memcpy(&v, &bits, 4); return v; };
    // U2A_NotifyEscape as both games sent it in the two-PC capture (stunned host; the Deck, its prey)
    CHECK(escape_args(0x05c00001, 0x05c00201, 4, 0, f(0x435ca4ddu), 1) == ::unhex("0100c0050102c005040000000000dda45c430040"));
    CHECK(escape_args(0x05c00001, 0x05c00201, 10, 0, f(0x435cb74cu), 0) == ::unhex("0100c0050102c0050a00000000004cb75c430000"));
    // S2C_NotifyDamageKill from the Deck as station 2 and 3 (killed by the host), and from the host.
    CHECK(damage_kill_args(0x05c00001, 0x05c00101) == ::unhex("80806002c040700140"));
    CHECK(damage_kill_args(0x05c00001, 0x05c00201) == ::unhex("80806002c040b00140"));
    CHECK(damage_kill_args(0x05c00101, 0x05c00001) == ::unhex("8080e002c040300140"));
    CHECK(damage_kill_args(0x05c00201, 0x05c00001) == ::unhex("80816002c040300140"));
    // Gamer cards while the Deck went through the character picker, and the hosts' own.
    auto card = [](const char* head, const char* weapon) {
      std::string h = std::string(head) + std::string(60, '0') + weapon + "01948c3c000000000000000002abc2857c000003fdca4dc728000003fc0";
      return ::unhex(h.c_str());
    };
    CHECK(gamer_card(0x3e) == card("840f83c0", "224743c"));
    CHECK(gamer_card(0x46) == card("841183c0", "316b828"));
    CHECK(gamer_card(0x49) == card("841243c0", "214942c"));
    CHECK(gamer_card(0x42) == card("841083c0", "3b4743c"));
    CHECK(gamer_card(0x3f) == card("840fc3c0", "224743c"));
    CHECK(gamer_card(0x41) == card("841043c0", "094743c"));
    CHECK(gamer_card(0x3b) == card("840ec3c0", "2546c3c"));
    CHECK(gamer_card(0x48) == card("841203c0", "397f028"));
    // m_BitField: running and chased (the Deck), stunned (the host)
    CHECK(bit_field_update(0x86) == ::unhex("b860"));
    CHECK(bit_field_update(0x40) == ::unhex("b400"));
    // Recorded from the host: corrupted from a round's start on, and clean until it was shot.
    CHECK(infection_update(true, true, true, 1360542, 1360542) == ::unhex("8540404067b085000000000027b085000000000000"));
    CHECK(infection_update(false, true, true, 1870566, 1905453) == ::unhex("8540004079a28700000000000b44c7400000000000"));
    CHECK(std::string(game_message_name(40)) == "WantsKill" && std::string(game_message_name(124)) == "AnswerSpawnPointToDuplica");
    CHECK(std::string(game_message_name(66)) == "RemoteStun" && std::string(game_message_name(70)) == "C2S_NotifyDamageKill" &&
          std::string(game_message_name(71)) == "NotifyEscape");
    std::vector<uint8_t> hit(28);
    hit[23] = 0x90;
    CHECK(!is_stun(hit));
    hit[23] = 0x98;
    CHECK(is_stun(hit) && !is_stun({}));
    hit[18] = kHitHack;  // the Animus Hack on a pursuer: it dies
    CHECK(!is_stun(hit));
    hit[18] = 1;
    CHECK(hit_counts({1}) && hit_counts({8}) && !hit_counts({4}) && !hit_counts({5}) && !hit_counts({}));
    CHECK(getting_relevant_args(f(0xc19d4a35u), f(0x4225c35eu), f(0x36c60000u)) ==
          acr::bots::unhex("00000080bf0e000400354a9dc15ec325420000c636"));
    // Contract lists the host sent (capture 2) and an empty one.
    auto cl = read_contracts(acr::bots::unhex("c3400040004000804030014040b00140"));
    CHECK(cl.ok && cl.list.size() == 1 && cl.list[0].first == 0x05c00001 && cl.list[0].second == 0x05c00201);
    cl = read_contracts(acr::bots::unhex("c080000000"));
    CHECK(cl.ok && cl.list.empty());
    // Lists the host sent with 3 and 4 players (live run 2026-12-22).
    cl = read_contracts(acr::bots::unhex("c5c000c0004000408000800000c0403001404070014040b00140"));
    CHECK(cl.ok && !cl.guessed && cl.list.size() == 3 && cl.list[0].first == 0x05c00001 &&
          cl.list[0].second == 0x05c00101 && cl.list[1].first == 0x05c00101 && cl.list[1].second == 0x05c00201 &&
          cl.list[2].first == 0x05c00201 && cl.list[2].second == 0x05c00001);
    cl = read_contracts(acr::bots::unhex("c7800100004000408000800000c0400100403001404070014040b0014040f00140"));
    CHECK(cl.ok && !cl.guessed && cl.list.size() == 4 && cl.list[3].first == 0x05c00301 &&
          cl.list[3].second == 0x05c00101);
    cl = read_contracts(acr::bots::unhex("c5000080004000804000c0403001404070014040f00140"));
    CHECK(cl.ok && !cl.guessed && cl.list.size() == 2 && cl.list[1].first == 0x05c00301 &&
          cl.list[1].second == 0x05c00101);
    // Assassinate: a player locked a civilian. The list is good, with no player hunted (live run 2026-12-26).
    cl = read_contracts(acr::bots::unhex("c3400040005200804030014e01000180"));
    CHECK(cl.ok && !cl.guessed && cl.list.empty());
    // The host's word on the mode, in matches of 2026-12-26: Wanted, Assassinate, Escort, Corruption, Deathmatch.
    const std::pair<const char*, uint32_t> modes[] = {{"c0bc889d8181004000000000000083410040", 4}, {"fe14e75d0181804000000000000083410040", 6},
        {"ff8180d34181c04000000000000083410080", 7}, {"ff8180d34184004000000000000083410080", 16}, {"f71a381d0182404000000000000083410080", 9}, {"0140", 0}};
    for (auto& [raw, mode] : modes) CHECK(acr::bots::read_match_mode(acr::bots::unhex(raw)) == mode);
    // Where the host put the Deck, 2026-12-26: at 41.3 88.8 (CTF_Spawn_Multi_006) and -7.7 169.3 (SpawnPoint_Adv_Hos_001) of Rhodes.
    CHECK(read_spawn_point(acr::bots::unhex("6526e91c8180000000")) == 0x39d24dca && read_spawn_point(acr::bots::unhex("2da6ee278e80000000")) == 0x4fdc4d5b);
    CHECK(read_spawn_point(acr::bots::unhex("507f7fe28080000000")) == 0xc5fffea0 && !read_spawn_point(acr::bots::unhex("000000000200000000")));
    static_assert(acr::bots::spawn_rule(14, false) == 0x0f && acr::bots::spawn_rule(14, true) == 0x12 && !acr::bots::spawn_rule(12, true));
    // Deathmatch: the area grows with every place somebody was at.
    acr::bots::PlayArea area;
    for (float p : {0.0f, 10.0f, 20.0f}) area.add(p, 0);
    CHECK(!area.known() && area.add(20, 10) && area.known() && area.add(0, 10) && !area.add(5, 5));
    CHECK(area.hull().size() == 8 && area.has(19, 9) && area.has(21, 5) && !area.has(23, 5) && !area.has(10, 1, -2) && area.has(10, 5, -2));
    // Escort, 2026-12-26: the Deck hunts two VIPs, civilians of the host, and the host's player hunts the Deck.
    cl = read_contracts(acr::bots::unhex("c6c000c000400040800040c0010040300140407001570000019740000180"));
    CHECK(cl.ok && !cl.guessed && cl.list.size() == 1 && cl.vips.size() == 2 && cl.vips[0].first == 0x05c00101 &&
          cl.vips[0].second == 0x0600005c && cl.vips[1].second == 0x0600005d);
    // Corruption: the host's player is the corrupted one.
    acr::bots::Team side;
    CHECK(acr::bots::read_side(acr::bots::unhex("120000000000010100c005000000010000000000"), &side) && side.id == 0 &&
          side.players == std::vector<uint32_t>{0x05c00001});
    CHECK(acr::bots::read_side(acr::bots::unhex("120001000000010101c00500000001b603000000"), &side) && side.id == 1);
    // Steal the Artifact, 2026-12-26: the artifact lies on the ground, then three hunt who has it.
    for (const char* raw : {"c5000080004100804100c040700169564243c040300140", "c6c000c0004100804100802207a16fd000c040700169564243c040300140"}) {
      cl = read_contracts(acr::bots::unhex(raw));
      CHECK(cl.ok && !cl.guessed);
      for (auto& c : cl.list) CHECK((c.second >> 22) == 0x17);
    }
    cl = read_contracts(acr::bots::unhex("ca400140004100804100c04101004100c0223b5f2fd0014040b00169564243c040f001404070014040300140"));
    CHECK(cl.ok && !cl.guessed);
    // Artifacts of Artifact Assault (recorded 2026-12-26): created, taken, dropped, brought home.
    {
      using namespace acr::bots;
      Artifact a;
      CHECK(read_artifact_create(acr::bots::unhex("f63fbff15800000000000405fb2a39e615dcf1921ba3e81208"), &a) && !a.holder && a.taken_at == -1 &&
            std::fabs(a.at[0] + 47.07f) < 0.01f && std::fabs(a.at[1] - 178.62f) < 0.01f && !a.scored);
      CHECK(read_artifact(acr::bots::unhex("a0101c0052526344365473cc2bb9e3243747d02410"), &a) && a.holder == 0x05c00101 && !a.scored);
      CHECK(std::fabs(a.at[2] - 8.16f) < 0.01f && a.taken_at > 180 && a.taken_at < 181);
      CHECK(read_artifact(acr::bots::unhex("a000000002b27984365473cc2bb9e3243747d02418"), &a) && !a.holder && a.scored);
      CHECK(!a.dropped());
      CHECK(read_artifact(acr::bots::unhex("a00000000a4303243256447429e50f542072c49410"), &a) && a.dropped() && std::fabs(a.at[0] - 49.85f) < 0.01f);
      CHECK(!read_artifact(acr::bots::unhex("c08000002c18"), &a));
      const float lies[3] = {f(0x42476425u), f(0x42f5509eu), f(0x41492c07u)};
      CHECK(artifact_drop_args(0x05c00101, lies) == acr::bots::unhex("0101c005256447429e50f542072c4941"));
      float at[3] = {f(0xc23f7c48u), f(0x432db67du), f(0x41066679u)};
      CHECK(artifact_take_args(0x05c00101, at, f(0x42e96e98u)) == acr::bots::unhex("0101c005487c3fc27db62d4379660641986ee942"));
      CHECK(artifact_score_args(0x05c00101, f(0x4396a72bu)) == acr::bots::unhex("0101c0052ba79643"));
      ArtifactView v;
      v.mates = 4, v.free = true;
      CHECK(artifact_job(v) == ArtifactJob::Steal);
      v.place = 2;
      CHECK(artifact_job(v) == ArtifactJob::Guard);
      v.dropped = true;
      CHECK(artifact_job(v) == ArtifactJob::Return);
      v.place = 0;
      CHECK(artifact_job(v) == ArtifactJob::Steal);
      v.dropped_near = true;
      CHECK(artifact_job(v) == ArtifactJob::Return);
      v.carrying = true;
      CHECK(artifact_job(v) == ArtifactJob::Bring);
    }
    // The gamer card, the ready state and the target in sight are three fields, all beginning with 84.
    {
      auto field = [](const char* h) { return acr::bots::update_field(acr::bots::unhex(h)); };
      CHECK(field("840f83c0") != field("847fc080") && field("847fc080") == field("847fc000") && field("84c00000") != field("840f83c0"));
      CHECK(field("9406") == field("9412") && field("9406") != field("b000") && field("88000000") != field("89ff02"));
    }
    // Assassinate: who gives itself away is looked at, locked, and let go 5 s after it is out of sight.
    {
      using namespace acr::bots;
      using Say = TargetLock::Say;
      TargetLock l;
      std::vector<TargetLock::View> v{{1, 0.3f, 5, true}, {2, 0.9f, 10, true}, {3, 1.0f, 40, true}};
      CHECK(l.step(10000, v, false) == Say::Nothing && l.step(10000, v, true) == Say::Look && l.target() == 2 && !l.locked());
      CHECK(l.step(10400, v, true) == Say::Nothing && l.step(10500, v, true) == Say::Seen && l.step(10850, v, true) == Say::Locked && l.locked() == 2);
      v[1].in_view = false;
      CHECK(l.step(15800, v, true) == Say::Nothing && l.step(15910, v, true) == Say::LetGo && l.step(16070, v, true) == Say::Free && !l.target());
      CHECK(l.step(16100, v, true) == Say::Nothing);
      // Somebody much surer and nearer.
      v = {{1, 1.0f, 3, true}, {2, 0.5f, 12, true}};
      CHECK(l.step(20000, {{2, 0.9f, 10, true}}, true) == Say::Look && l.step(20500, v, true) == Say::Seen && l.step(20900, v, true) == Say::Locked);
      CHECK(l.step(21000, v, true) == Say::LetGo);
      // Standing about unblended close by is found out in time, a blended one isn't.
      Suspicion open, hidden;
      Sighting s;
      s.at = {5, 0, 0}, s.in_view = s.ahead = s.anybody = true;
      for (int i = 0; i < 200; i++) open.see(s, {0, 0, 0}, 0.1f);
      s.blended = true;
      for (int i = 0; i < 200; i++) hidden.see(s, {0, 0, 0}, 0.1f);
      CHECK(open.level() > 0.6f && hidden.level() == 0);
    }
    // Chest Capture (recorded 2026-12-26): a chest is made, put up elsewhere, somebody is at it, it is emptied.
    {
      using namespace acr::bots;
      Chest c;
      auto at = [&](float x, float y, float z) { return std::fabs(c.at[0] - x) < 0.02f && std::fabs(c.at[1] - y) < 0.02f && std::fabs(c.at[2] - z) < 0.02f; };
      CHECK(read_chest_create(acr::bots::unhex("c00034aea7a2b4803bf7000000"), &c) && c.open && at(-55.58f, 111.30f, 8.40f));
      CHECK(read_chest(acr::bots::unhex("aad161740b500bf4"), &c));
      CHECK(read_chest(acr::bots::unhex("c0403d0f8ec20a401bf4"), &c) && c.open && at(-18.40f, 84.28f, 4.2f));
      CHECK(read_chest(acr::bots::unhex("b0500010103c0050"), &c) && c.thieves == std::vector<uint32_t>{0x05c00301});
      CHECK(read_chest(acr::bots::unhex("b0100000"), &c) && c.thieves.empty() && c.open);
      CHECK(read_chest(acr::bots::unhex("c00000"), &c) && !c.open && at(-18.40f, 84.28f, 4.2f));
      CHECK(!read_chest(acr::bots::unhex("b0ff00ff"), &c) && !read_chest(acr::bots::unhex("90"), &c));
      CHECK(choose_chest({10, 20, 60}, {0, 0, 0}, -1) == 0 && choose_chest({10, 20, 60}, {1, 0, 0}, -1) == 1 && choose_chest({20, 10, 60}, {0, 0, 0}, 0) == 0);
      CHECK(choose_chest({}, {}, -1) == -1);
    }
    // Steal the Artifact (recorded 2026-12-26): changed hands by a kill, dropped by a shot; what a carrier sends.
    {
      using namespace acr::bots;
      Prize p;
      CHECK(read_prize(acr::bots::unhex("8ea559090f000100c0050101c0050175140642b4434c436e44884000fc89654300"), &p) && p.id == 0x0f0959a5 &&
            p.holder == 0x05c00101 && p.by_kill && std::fabs(p.at[0] - 33.52f) < 0.01f);
      CHECK(read_prize(acr::bots::unhex("8ea559090f000100c00500000000010a4f3a4164590e43eb828a4000026bda4300"), &p) && !p.holder && std::fabs(p.at[2] - 4.33f) < 0.01f);
      CHECK(!read_prize(acr::bots::unhex("8ea559090f00"), &p));
      const float at[3] = {21.55f, 151.77f, 4.2f};
      auto take = prize_take_args(0x0f0959a5, 0x05c00101, at);
      CHECK(take.size() == 25 && take[4] == 1 && take[0] == 0xa5);
      auto v = acr::bots::unhex("2500000000001b0000000000000000000000000000000058392b4301000001000000010100c005");
      CHECK(prize_taken_args(0x05c00001, f(0x432b3958u)) == v);
      auto held = prize_held_args(0x05c00001, f(0x432b3958u), 1, 2);
      CHECK(held.size() == 45 && held[6] == 0x1a && held[43] == 1 && held[44] == 0);
      CHECK(read_contracts(acr::bots::unhex("c5000080004100804100c040700169564243c040300140")).prize == 0x0f0959a5);
    }
    // Characters in use: made-up lists in the recorded layout, byte aligned (update) and 3 bits off (create).
    {
      std::vector<uint8_t> list{0x89, 0x00, 2};
      for (uint32_t i = 0; i < 2; i++) {
        list.push_back(i ? 0x48 : 0x42);
        list.push_back(0x0f);
        list.insert(list.end(), 60, 0);
        for (int b : {1, 0x01, i ? 0x00 : 0x01, 0xc0, 0x05, i ? 1 : 0}) list.push_back(uint8_t(b));
      }
      std::vector<uint8_t> shifted(list.size() + 5);
      for (size_t b = 0; b < list.size() * 8; b++)
        if (list[b / 8] >> (7 - b % 8) & 1) shifted[(b + 27) / 8] |= uint8_t(0x80 >> ((b + 27) % 8));
      for (auto& blob : {list, shifted}) {
        std::vector<SkinUse> u;
        CHECK(read_skins_used(blob, u) && u.size() == 2 && u[0].skin == 0x42 && u[1].skin == 0x48 &&
              u[0].players == std::vector<uint32_t>{0x05c00101} && u[1].players == std::vector<uint32_t>{0x05c00001} &&
              u[0].left == 0 && u[1].left == 1);
      }
      std::vector<SkinUse> u;
      list[0]++;
      CHECK(!read_skins_used(list, u) && !read_skins_used({}, u));
    }
    // Attacks. A recorded kill of a victim facing its attacker, rebuilt from its positions.
    {
      auto a = hit_args(0x05c00001, f(0x42bccf5cu), {-3.63f, 21.38f, 0.03f}, {-5.71f, 21.38f, 0.02f}, 126, 1, false);
      auto want = acr::bots::unhex("0100c0052b005ccfbc4200000000000000000000070514900000000095fe5a080300c5fd5a080200ff7e01000000000100");
      want[41] = 0x7f;  // the game rounds down a little differently
      CHECK(a == want);
      CHECK(is_stun(hit_args(1, 1, {}, {1, 0, 0}, 1, 0, true)) && !is_stun(a));
      CHECK(hit_args(1, 1, {}, {1, 0, 0}, 1, 0, false)[20] == 0x05);  // from behind
      // A recorded kill of a victim in a hiding spot (its facing aside, bytes 41 and 42).
      a = hit_args(0x05c00001, f(0x4390cc29u), {22.38f, 23.10f, 0.05f}, {23.59f, 21.51f, 0.07f}, 0, -1, false, true);
      CHECK(a[18] == 0x11 && a[19] == 0x40 && a[20] == 0x01 && a[21] == 0x04 && a[22] == 0x14 && a[23] == 0x90);
      // Recorded hiding: in, inside, pushed out, out; a respawn's transition is none of them.
      using acr::bots::HideMove;
      using acr::bots::read_hide_move;
      std::vector<uint8_t> jump;
      CHECK(read_hide_move(acr::bots::unhex("e425634312000100f8936f4304610707000124009b1ef99a"), &jump) == HideMove::Enter);
      CHECK(jump == acr::bots::unhex("04610707000124009b1ef99a"));
      CHECK(read_hide_move(acr::bots::unhex("e425634308000001529870431804")) == HideMove::Inside);
      CHECK(read_hide_move(acr::bots::unhex("e42563431d000102dd647e43180f0712000114000080bf010000b50000000000000000")) == HideMove::Leave);
      CHECK(read_hide_move(acr::bots::unhex("e42563430800000338e97e431811")) == HideMove::Out);
      CHECK(read_hide_move(acr::bots::unhex("156e764313000100e79b7f43060a0e08000000000000000000")) == HideMove::None);
      CHECK(read_hide_move({}) == HideMove::None);
      // Recorded chase breaker: the message that creates it, and the Deck's player running through.
      const auto made = acr::bots::unhex("122200c0090100c00002010001d463f5da00");
      const auto ran = acr::bots::unhex("030000000300000084a82604518fd7688081600280");
      acr::bots::Trigger tr;
      CHECK(acr::bots::created_breaker(made) == 0x68d78f51);
      CHECK(acr::bots::read_trigger(ran, tr) && tr.station == 3 && tr.step == 3 && tr.id == 0x68d78f51 && tr.player == 0x05c00201);
      CHECK(acr::bots::trigger_args(tr) == ran);
      CHECK(!acr::bots::read_trigger({1, 2, 3}, tr));
      CHECK(acr::bots::learn_breakers(7, "a1b2,1.50,-2.25,0.00;a1b3,4,5,6") == 2);
      CHECK(acr::bots::find_breaker(0xa1b2) && acr::bots::find_breaker(0xa1b2)->y == -2.25f && acr::bots::find_breaker(0xa1b3)->world == 7);
      CHECK(acr::bots::learn_breakers(7, "a1b2,1.50;") == -1 && acr::bots::learn_breakers(7, "0,1,2,3") == -1);
      CHECK(acr::bots::hide_leave(-1, 0) == acr::bots::unhex("180f0712000114000080bf000000000000000000000000"));
      bool blended = false;
      CHECK(read_blend(acr::bots::unhex("923ec6a54e"), &blended) && blended);
      CHECK(read_blend(acr::bots::unhex("9000000000"), &blended) && !blended);
      CHECK(!read_blend(acr::bots::unhex("9408"), &blended) && !read_blend(acr::bots::unhex("8e0100c00500"), &blended));
      uint8_t bits = 0;
      CHECK(read_bit_field(acr::bots::unhex("b840"), &bits) && bits == 0x84);
      CHECK(!read_bit_field(acr::bots::unhex("b00a0680"), &bits));
      // Ten seconds of a pursuer coming at a bot, by how it behaves.
      auto level = [](float speed, bool running, bool blended_, bool ahead, bool zigzag, int steps = 100) {
        Suspicion s;
        Sighting w;
        w.in_view = true, w.ahead = ahead, w.running = running, w.blended = blended_;
        w.at.x = 25;
        for (int i = 0; i < steps; i++) {
          if (zigzag && i / 7 % 2) w.at.y += speed * 0.1f;
          else if (zigzag) w.at.y -= speed * 0.1f;
          else w.at.x = std::max(1.5f, w.at.x - speed * 0.1f);
          s.see(w, {}, 0.1f);
        }
        return s.level();
      };
      CHECK(level(5, true, false, true, false) > 0.9f);                                       // runs at it
      CHECK(level(5, true, false, false, false, 20) < level(5, true, false, true, false, 20));       // ... from behind
      CHECK(level(1.8f, false, true, true, false) == 0);                                      // blended
      CHECK(level(1.8f, false, false, true, false) < 0.6f);                                   // strolls up
      CHECK(level(1.8f, false, false, true, true) > level(1.8f, false, false, true, false));  // turns about
    }
    // PostRespawn as the Deck sent it (at -4.00 37.00, facing -0.62 -0.78, 266.845 s).
    CHECK(post_respawn_args(-4.0f, 37.0f, 0.0f, -0.62f, -0.78f, 266845) ==
          acr::bots::unhex("70fe740e0100c2ffb2ff01005d1204000000000000"));
    // The weapon id is the character's own (Corsair 0f1c5d, not the Count's 0f1d89).
    {
      auto k = skin_pick_args(0x05c00101, 0x3a), w = acr::bots::unhex("5d1c0f0065230f00");
      CHECK(std::search(k.begin(), k.end(), w.begin(), w.end()) != k.end());
    }
    // Character pick of the Renegade, as the Deck sent it.
    CHECK(skin_pick_args(0x05c00101, 0x42) ==
          acr::bots::unhex("0101c005423d000f00000000000000000000000000000000000000000000000000000000ed1d0f0065230f000000000000000000aaf0a15f000000ff729371ca000000ff00"));
  }
  using namespace acr::bots;
  auto H = [](const char* h) { return acr::bots::unhex(h); };
  auto tf = [](uint32_t bits) { float f; std::memcpy(&f, &bits, 4); return f; };
  // The idle frame every joiner sends before it spawns.
  BodyFrame idle;
  idle.ground = false;
  CHECK(player_ds1(idle) == H("c000000000400000000000"));
  // The Deck standing, then walking (capture 2): position + ground data, byte for byte.
  BodyFrame a;
  a.x = -19.66f; a.y = 41.44f; a.z = 0; a.t = tf(1129971647u); a.fx = 0.953125f; a.fy = 0.28125f;
  CHECK(player_ds1(a) == H("d4be0c0400402fffd650d8000043d12005fffaca18"));
  BodyFrame b;
  b.x = 17.72f; b.y = 23.96f; b.z = 0; b.t = tf(1133314900u); b.fx = 0.9453125f; b.fy = -0.3125f; b.speed = 0.2f;
  CHECK(player_ds1(b) == H("fb01970240401500e350d8c8c843cec002a01c6a18"));
  // Reading the host's frames, including one with a target point and extra members.
  auto r = read_player_ds1(H("d27d2803c0602c8f5150ebfcd103940018484843f8680591ea2a1da47a500781806a82f437f8d07fada078"));
  CHECK(r.has_pos && std::fabs(r.x + 29.99f) < 0.001f && std::fabs(r.y - 40.0f) < 0.001f && std::fabs(r.t - 197.241f) < 0.01f);
  CHECK(!read_player_ds1(H("9d324c34ec30")).has_pos);
  auto rt = read_player_ds1(player_ds1(b));
  CHECK(rt.has_pos && std::fabs(rt.x - 17.72f) < 0.006f && std::fabs(rt.z) < 0.006f);
  // A player getting up from a stun (capture 2): S2C_Transition repeated inside the position.
  BodyFrame up;
  up.x = -17.32f; up.y = 41.10f; up.z = 0; up.t = tf(1130516447u); up.fx = 0.984375f; up.fy = -0.125f;
  up.event_hit = tf(0x435bbb23u); up.event = H("02015e3a624304bb01");
  CHECK(player_ds1(up) == H("cf3e4384004037d3d890e42423bb5b4302015e3a624304bb01c000021fbc0037d3d890c0"));
  // In a kill / stun animation the position's time carries a sign bit; it is still the same clock.
  auto act = read_player_ds1(H("c07e484400401ddf9730d991906418b803bbf2e218"));
  CHECK(act.has_pos && act.acting && std::fabs(act.t - 220.494f) < 0.01f);
  a.acting = true;
  CHECK(read_player_ds1(player_ds1(a)).acting);
  // In the air: the place once more, and the way it faces (the user falling off a roof on Knights Hospital).
  BodyFrame falls;
  falls.x = -8.58f; falls.y = 138.27f; falls.z = 12.68f; falls.t = tf(0x4312c5a2u); falls.ground = false; falls.in_air = true;
  falls.fx = std::cos(2.8558385f); falls.fy = -std::sin(2.8558385f);
  auto fall = player_ds1(falls), fell = H("e9bf00cdbd6128b14490f57f620dbb8012537e019b7a8261f8c6c800");  // with the camera, ours without
  CHECK(fall.size() + 6 == fell.size() && std::equal(fall.begin(), fall.begin() + 5, fell.begin()) && std::equal(fall.end() - 11, fall.end(), fell.end() - 11));
  // Dead, once its player has let go of the body (team match, the Deck killed by the host).
  BodyFrame lies;
  lies.x = 162.17f; lies.y = 86.37f; lies.z = -0.01f; lies.t = tf(0x4424f906u);
  fall_down(lies, 0);
  CHECK(lies.falling && std::fabs(lies.fall_z[0] - 1.49f) < 0.001f && std::fabs(lies.hips_x - 162.17f) < 0.001f);
  const float parts[5] = {1.47f, 0.92f, 0.87f, 0.09f, 0.09f};
  std::copy(parts, parts + 5, lies.fall_z);
  lies.hips_x = 162.13f; lies.hips_y = 86.43f; lies.hips_z = 0.88f;
  CHECK(player_ds1(lies) == H("d64fef48400001be4911172600b800ae0012001200aa7f8642b0016622140000000000"));
  // With the camera (capture 2, the Deck walking).
  BodyFrame c;
  c.x = -45.42f; c.y = 28.98f; c.z = 0; c.t = tf(1107773096u); c.fx = 0.640625f; c.fy = 0.7578125f; c.speed = 0.2f;
  c.camera = true; c.cam_x = -47.89f; c.cam_y = 26.05f; c.cam_pitch = 0;
  CHECK(player_ds1(c) == H("d0bb9482c0602a1181d092fb4b42970018c8c84293080542303a10"));
  c.x = -44.37f; c.y = 30.2f; c.t = tf(1107996180u); c.fx = 0.5390625f; c.fy = 0.8359375f; c.cam_x = -46.4f; c.cam_y = 26.99f;
  CHECK(player_ds1(c) == H("eafbb302c060052b8290b83b62c2958018c8c8422b5800a5705210"));
  // Walking a trail: turns at the ends, keeps to the points.
  Trail tr;
  for (int i = 0; i <= 10; i++) tr.add(float(i), 0, 0);
  CHECK(tr.size() == 11);
  double pos = 8;
  int dir = 1;
  float x = 0, y = 0, z = 0, fx = 0, fy = 0;
  tr.walk(pos, dir, 3.5f, &x, &y, &z, &fx, &fy);
  CHECK(dir == -1 && std::fabs(x - 8.5f) < 0.01f && fx < -0.9f);
  size_t far = 0;
  float dist = 0;
  CHECK(tr.farthest_from(1, 0, &far, &dist) && far == 10 && std::fabs(dist - 9) < 0.01f);
}

static void test_bot_peer() {
  using namespace acr::bots;
  auto H = [](const char* h) { return acr::bots::unhex(h); };
  CHECK(do_frame(H("150100000000")) == H("060000001501000000001c"));
  auto fr = do_unframe(H("060000001501000000001c"));
  CHECK(fr.size() == 1 && fr[0] == H("150100000000"));
  CHECK(do_frame(H("0a3b003c0400000200c000030080040e003602000000000000")) ==
        H("190000000a3b003c0400000200c000030080040e0036020000000000002e"));
  // A later match on the same server: its own session id goes in the station name.
  {
    auto j1 = join_request(9507), j2 = join_request(9507, 0x1001);
    CHECK(j1.size() == j2.size() && std::string(j2.begin(), j2.end()).find("1001 2FD3F198 ") != std::string::npos);
  }
  CHECK(join_request(9507) == H("0002020a0300010073bf0400d1020000000000001600020201313030302032464433463139382032"
                                    "353233000100000000000000000000"));
  CHECK(do_bundle(std::vector<std::vector<uint8_t>>{H("020100c00501c000000000400000000000")}) ==
        H("0f11000000020100c00501c000000000400000000000" "00000000"));
  // The Deck's session-member name block, renamed to the host's: must give the host's own bytes.
  auto d = H("c1000c8d4c8cc00040000001c01193951dda5b9ac008");
  CHECK(splice_bit_string(d, "2523", "2524"));
  CHECK(splice_bit_string(d, "FNTwink", "UltraAssaSSin64"));
  // The host's own block has the same name bits at the same offset (one other field differs).
  CHECK(acr::hex(d).find("03c0155b1d1c98505cdcd854d4da5b8d8d") != std::string::npos);
  auto back = d;
  CHECK(splice_bit_string(back, "UltraAssaSSin64", "FNTwink") && splice_bit_string(back, "2524", "2523"));
  CHECK(back == H("c1000c8d4c8cc00040000001c01193951dda5b9ac008"));
  CHECK(!splice_bit_string(d, "FNTwink", "x"));
  // Its profile: the recorded player at level 50 with 6710000 XP, against the bytes its game sent.
  PeerConfig card;
  card.pid = 9507, card.level = 50, card.xp = 6710000;
  d = H("c1000c8d4c8cc00040000001c01193951dda5b9ac008");
  CHECK(fill_member(d, card, false, true) && d == H("c1000c8d4c8cc00c80000001c01193951dda5b9ac008"));
  d = H("a60c8c94000391f02482abc2857c000003fdca4dc728000003fc00000000000000019c00000008");
  CHECK(fill_member(d, card, true, false) &&
        d == H("a60c8c94000391f02482abc2857c000003fdca4dc728000003fc00000003c18998019c00000008"));
  // Character pick: handle first (an extra byte before it crashed the host's handler).
  CHECK(skin_pick_args(0x05c00201, 0x3f) ==
        H("0102c0053f3d000f00000000000000000000000000000000000000000000000000000000891d0f0065230f000000000000000000aaf0a1"
          "5f000000ff729371ca000000ff00"));
  // Two PRUDP packets in one datagram (an ACK and a reliable DATA from the capture's host side).
  auto dg = H("11114a335201aacc04000000006c11114a335201aacc05000000006d");
  bool ok = false;
  auto pk = split_datagram(dg.data(), dg.size(), &ok);
  CHECK(pk.size() == 2 && ok && pk[0].seq == 4 && pk[1].seq == 5 && pk[0].type == acr::prudp::DATA);
}

static void test_climbs() {
  using namespace acr::bots;
  LearnedClimb c;
  c.from[0] = -4.88f, c.to[1] = 138.25f, c.top = 15.5f;
  ClimbStep a, b;
  a.method = 41, a.args = {1, 0, 1};
  b.ms = 300, b.ground = true, b.x = -5.25f, b.z = 4.2f;
  c.steps = {a, b};
  std::string text = climb_text(c);
  auto r = read_climbs(text + text);
  CHECK(r.size() == 2 && climb_text(r[1]) == text);
  CHECK(r.size() == 2 && r[0].steps[0].args == a.args && r[0].steps[1].ground && r[0].steps[1].x == -5.25f);
  // Cut off, not hex, or a message too short to send again: left out.
  CHECK(read_climbs(text.substr(0, text.size() - 4)).empty());
  CHECK(read_climbs("climb 0 0 0 0 0 0 0\nsay 0 41 01zz01\nend\n" + text).size() == 1);
  CHECK(read_climbs("climb 0 0 0 0 0 0 0\nsay 0 22 0102\nend\n").empty());
}

static void test_tidy_climb() {
  using namespace acr::bots;
  auto at = [](uint32_t ms, float x, float y) { ClimbStep s; s.ms = ms, s.ground = true, s.x = x, s.y = y, s.z = 5; return s; };
  LearnedClimb c;
  ClimbStep up;
  up.method = 41, up.args = {1, 0, 1};
  // Up, a round over the roof back to where it began, then a bend.
  c.steps = {up, at(1000, 0, 0), at(2000, 3, 0), at(4000, 3, 3), up, at(6000, 0.1f, 0), at(7000, 1, 1.5f), at(8000, 3, 0)};
  c.steps[4].ms = 5000;
  tidy_climb(&c, [](const float*, const float*) { return true; });
  CHECK(c.steps.size() == 3 && c.steps[1].x == 0 && c.steps[2].x == 3 && c.ms() < 3200);
  CHECK(!worth_climbing(c));  // 3 m along one roof
  LearnedClimb over;
  over.to[0] = 8, over.top = 6;
  for (int i = 0; i <= 12; i++) over.steps.push_back(at(uint32_t(i) * 500, 8.0f * float(i) / 12, 0));
  CHECK(worth_climbing(over));
  for (size_t i = 7; i < over.steps.size(); i++) over.steps[i].ms += 3000;
  over.steps.insert(over.steps.begin() + 7, over.steps[6]);
  over.steps[7].ms += 2900;
  CHECK(!worth_climbing(over));  // hangs about
  LearnedClimb wall;
  wall.steps = {at(0, 0, 0), at(1000, 1, 1), at(2000, 2, 0)};
  tidy_climb(&wall, [](const float*, const float*) { return false; });
  CHECK(wall.steps.size() == 3 && wall.ms() == 2000);
}

static void test_chase() {
  using namespace acr::bots;
  Drift d;
  for (int i = 0; i <= 20; i++) {
    float at[3] = {float(i) * 0.5f, 0, 0};
    d.see(at, 1000 + uint64_t(i) * 100);
  }
  CHECK(d.known(3100) && !d.known(9000) && std::fabs(d.vx() - 5) < 0.2f && std::fabs(d.vy()) < 0.01f);
  float far[3] = {200, 0, 0};
  d.see(far, 3100);
  CHECK(d.pace() == 0);  // respawned, not run
  // Its way leads past us: met at the first place we reach in time. No use when it is faster and gone.
  std::vector<Ahead> way = {{{3, 0, 0}, 3}, {{6, 0, 0}, 6}, {{9, 0, 0}, 9}, {{12, 0, 0}, 12}};
  auto from = [](float x, float y) { return [x, y](const float* q) { return float(std::hypot(q[0] - x, q[1] - y)); }; };
  CHECK(meet_at(way, 5, 5, from(12, 6)) == 2 && meet_at(way, 5, 5, from(-10, 0)) == -1 && meet_at(way, 5, 5, [](const float*) { return -1.0f; }) == -1);
  // Falls as recorded: 15.5 m took about 1.65 s.
  for (float h : {1.5f, 4.0f, 9.0f, 15.0f}) CHECK(std::fabs(nav_fallen(nav_fall_time(h)) - h) < 0.05f);
  CHECK(nav_fall_time(15.5f) > 1.4f && nav_fall_time(15.5f) < 1.9f);
}

static void test_crowd() {
  using namespace acr::bots;
  auto b = [](const char* h) { return acr::bots::unhex(h); };
  float x, y, v;
  CHECK(read_npc_place(b("9d301047d8c8").data(), 6, &x, &y, &v) && std::fabs(x - 43.56f) < 0.01f && std::fabs(y - 130.46f) < 0.01f && std::fabs(v - 1.9f) < 0.01f);
  CHECK(!read_npc_place(b("8b54").data(), 2, &x, &y, &v) && !read_npc_place(b("8b9b4deb3e63").data(), 6, &x, &y, &v));
  uint32_t group = 0;  // both recorded: civilians of group 29, and the player among them
  CHECK(read_npc_group(b("9a0b80001000").data(), 6, &group) && group == 0xb8000100u);
  CHECK(!read_npc_group(b("9d301047d8c8").data(), 6, &group));
  CHECK(blend_update(0x1d000200, true) == b("9074000802") && blend_update(0, true) == b("9000000002") && blend_update(0, false) == b("9000000000"));
  bool blended = false;
  CHECK(read_blend(b("9074000802"), &blended) && blended && read_blend(b("9000000000"), &blended) && !blended && read_blend(b("9000000002"), &blended) && blended);
  {
    // Three who stand together, one who stands alone.
    Crowd g;
    g.on_group(1, 7);
    CHECK(g.near_to(0, 0, 100, 1000).empty() && !g.nearest(0, 0, 100, 1000));
    auto stand = [&](uint32_t id, int x, int y) {
      uint8_t raw[5] = {0, uint8_t(x), uint8_t(x >> 8), uint8_t(y), uint8_t(y >> 8)}, d[6] = {0x9c, 0, 0, 0, 0, 0};
      for (int i = 0; i < 5; i++) d[i] = uint8_t(d[i] | raw[i] >> 6), d[i + 1] = uint8_t(raw[i] << 2);
      g.on_place(id, d, 6, 1000, true);
    };
    stand(1, 1000, 1000), stand(2, 1100, 1000), stand(3, 1050, 1100), stand(4, 2000, 1000);
    g.on_group(2, 7), g.on_group(3, 9), g.on_group(4, 5);
    auto all = g.groups(10, 10, 20, 1000);
    CHECK(all.size() == 1 && all[0].who.size() == 3 && std::fabs(all[0].x - 10.5f) < 0.01f);
    CHECK(g.group_at(9.5f, 10, 1.3f, 1000) == 7 && !g.group_at(20, 10.5f, 1.3f, 1000) && !g.group_at(14, 10, 1.3f, 1000));
  }
  Crowd c;
  c.on_place(1, b("9d301047d8c8").data(), 6, 1000, true);
  CHECK(c.near_to(43.56f, 130.46f, 0.1f, 5000).size() == 1);  // which way it goes isn't known yet: there
  c.on_place(1, b("9d309053b8c8").data(), 6, 3200, false);    // 51.56, 130.70
  auto p = c.near_to(51.56f, 130.7f, 3, 3200);
  CHECK(p.size() == 1 && std::fabs(p[0].x - 50.06f) < 0.1f && p[0].vx > 1.8f);  // 1.5 m short of what was said
  CHECK(c.near_to(51.56f, 130.7f, 8, 9000)[0].vx == 0);                        // not heard of for long
  c.on_gone(1);
  CHECK(!c.size());
  Bump hit;
  float me[3] = {0, 0, 0}, way[6] = {5, 0, 0, 5, 5, 0};
  CHECK(first_bump(me, way, 2, 2, 8, {{3, 0.2f, 0, 0}}, &hit) && hit.at > 2 && hit.at < 2.6f && hit.ux == 1);
  CHECK(first_bump(me, way, 2, 2, 8, {{5.2f, 3, 0, 0}}, &hit) && hit.uy == 1);
  CHECK(!first_bump(me, way, 2, 2, 8, {{3, 1, 0, 0}, {-1, 0, 0, 0}, {3, 0, 0, 1.5f}}, &hit));  // aside, behind, gone by then
}

// A forge file with one map: a World, a navmesh of two triangles with one link, and a chase breaker.
static void test_forge() {
  using namespace acr::bots;
  std::string idx, dat;
  auto u16 = [](std::string& s, uint32_t v) { s += char(v), s += char(v >> 8); };
  auto u32 = [&](std::string& s, uint32_t v) { u16(s, v & 0xffff), u16(s, v >> 16); };
  auto f32 = [&](std::string& s, float f) { uint32_t v; std::memcpy(&v, &f, 4); u32(s, v); };
  u16(idx, 6);
  auto object = [&](uint32_t cls, uint32_t id, const std::string& name, const std::string& body) {
    u32(idx, id), u32(idx, uint32_t(12 + name.size() + body.size())), u16(idx, 0);
    u32(dat, cls), u32(dat, uint32_t(body.size())), u32(dat, uint32_t(name.size())), dat += name + body;
  };
  object(0xfbb63e47, 0x17ab04f4, "Test_World", "x");
  std::string nav;
  for (int i = 0; i < 4; i++) u32(nav, 0);
  u32(nav, 1), u32(nav, 0x1ec9c528), u32(nav, 0x0b4ce0e0), u32(nav, 1), u32(nav, 0), u32(nav, 0x5c7b52be), u32(nav, 4);
  for (auto [x, y] : {std::pair{0.f, 0.f}, {8.f, 0.f}, {8.f, 8.f}, {0.f, 8.f}}) f32(nav, x), f32(nav, y), f32(nav, 4.2f), f32(nav, 0);
  u32(nav, 2);
  for (uint32_t t = 0; t < 2; t++) {
    u32(nav, 0), u32(nav, 0xcdd1ec12), u16(nav, t), u16(nav, 1 - t), u32(nav, 0xffe2ffe2);
    nav += std::string("\x01\0\0\x01", 4), u16(nav, 4), u16(nav, 5);
  }
  u32(nav, 6);
  for (int v : {0, 1, 2, 0, 2, 3}) u16(nav, v);
  u32(nav, 0x663f702d), u32(nav, 0x309f5132), u16(nav, 1), u16(nav, 0), u16(nav, 753);
  object(0x0b4ce0e0, 0x1ec9c528, "NavMeshManager_00753", nav);
  std::string group;
  u32(group, 0x3f742d26);
  for (int i = 0; i < 12; i++) f32(group, i % 5 == 0);
  f32(group, -8), f32(group, 176), f32(group, 4.2f), f32(group, 1), u32(group, 0x1f090e42);
  object(0x3f742d26, 0x9ad0f657, "Chasebreaker_door_01A_Group_023", group);
  object(0x3f742d26, 0x9ad0f658, "AC2MP_GEN_CornerSpinBeam_Rich Group_035", group.substr(0, group.size() - 4));
  object(0x3f742d26, 0x0f0959a4, "Hijack_Chest_01", group.substr(0, group.size() - 4));
  object(0x3f742d26, 0xc5fffee3, "CTF_HOS_Flag_Team2", group.substr(0, group.size() - 4));

  std::string file = "scimitar";
  for (auto* c : {&idx, &dat}) {
    file += "\x33\xaa\xfb\x57\x99\xfa\x04\x10";
    u16(file, 1), file += '\x02', u16(file, 0x8000), u16(file, 0x8000), u16(file, 1);
    u16(file, uint32_t(c->size())), u16(file, uint32_t(c->size())), u32(file, 0), file += *c;
  }
  auto path = (std::filesystem::temp_directory_path() / "acr_test.forge").string();
  auto read = [&](const std::string& bytes, ForgeMap& m) {
    std::ofstream(path, std::ios::binary) << bytes;
    return forge_read(path, &m);
  };
  ForgeMap m;
  CHECK(read(file, m) && m.world == "Test_World");
  CHECK(m.triangles == 2 && m.meshes == 1 && m.links == 1 && m.breakers == 1 && m.hay == 0);
  CHECK(m.dump.find("mgr 0 id 753\nmesh 0\nv 0.000 0.000 4.200\n") != std::string::npos);
  CHECK(m.dump.find("i 0 1 2 0 2 3\n") != std::string::npos && m.dump.find("link 0 0 e8 01000000f102\n") != std::string::npos);
  CHECK(m.dump.find("breaker 9ad0f657 -8.00 176.00 4.20 Chasebreaker_door_01A_Group_023\n") != std::string::npos);
  CHECK(m.dump.find("spot lantern -8.00 176.00 4.20\n") != std::string::npos);
  NavMap spots;
  CHECK(spots.parse(m.dump) && spots.spots().size() == 1 && spots.spots().at("lantern")[0].y == 176);
  CHECK(m.dump.find("mark steal 0f0959a4 -8.00 176.00 4.20\n") != std::string::npos);
  CHECK(spots.marks("flag2").size() == 1 && spots.marks("flag2")[0].id == 0xc5fffee3 && spots.marks("flag1").empty());
  // Cut off anywhere: nothing read past the end, no half map.
  for (size_t n = 0; n < file.size(); n += 7) {
    ForgeMap part;
    read(file.substr(0, n), part);
    CHECK(part.triangles == 0);
  }
  std::filesystem::remove(path);
  // A magic across two reads, and what a game's folder gives: once, and not the single player's maps next to it.
  {
    namespace fs = std::filesystem;
    fs::path game = fs::temp_directory_path() / "acr_test_game", nav_dir = game / "nav";
    fs::remove_all(game);
    fs::create_directories(game / "multi");
    std::string far = file;
    far.insert(8, std::string((4u << 20) - 8 - 5, 'x'));
    std::ofstream((game / "multi" / "DataPC_One.forge").string(), std::ios::binary) << far;
    std::ofstream((game / "multi" / "DataPC_Menu.forge").string(), std::ios::binary) << "scimitar and no map";
    std::ofstream((game / "DataPC_One.forge").string(), std::ios::binary) << file.substr(0, 60);
    CHECK(forge_missing(game.string(), nav_dir.string()));
    CHECK(forge_import(game.string(), nav_dir.string(), nullptr, true) == 1);
    CHECK(fs::exists(nav_dir / "One.txt") && !fs::exists(nav_dir / "Menu.txt"));
    CHECK(!forge_missing(game.string(), nav_dir.string()) && forge_import(game.string(), nav_dir.string(), nullptr, true) == 0);
    fs::remove_all(game);
  }
  // The recorded way into the haystack whose object is 9af91e9b.
  CHECK(hide_enter(0x9af91e9b) == std::vector<uint8_t>({4, 0x61, 7, 7, 0, 1, 0x24, 0, 0x9b, 0x1e, 0xf9, 0x9a}));
}

// A street, a house 3.1 m high (a wall to run up) with a tower of 8 m on it that has holds on one side.
static void test_levels() {
  using namespace acr::bots;
  auto box = [](int id, int w, int h) {
    std::string s = "shape " + std::to_string(id) + " box 8 12";
    for (int z : {0, h})
      for (int y : {-w, w})
        for (int x : {-w, w}) s += " " + std::to_string(x) + " " + std::to_string(y) + " " + std::to_string(z);
    return s + " 0 1 5 0 5 4 1 3 7 1 7 5 3 2 6 3 6 7 2 0 4 2 4 6 4 5 7 4 7 6 0 2 3 0 3 1\n";
  };
  std::string walls = box(0, 600, 310) + box(1, 300, 800) + "solid 0 1 0 0 0 1 0 0 0 1 0 0 0\nsolid 1 0 1 0 -1 0 0 0 0 1 0 0 3.1\n";
  std::string text = "# acr navmesh dump v3\nmgr 0 id 1\nmesh 0\nv -20 -20 0\nv 20 -20 0\nv 20 -6.3 0\nv -20 -6.3 0\nv -20 6.3 0\nv 20 6.3 0\nv 20 20 0\n"
                     "t\nt\nt\ni 0 1 2 0 2 3 4 5 6\n";
  Solids s;
  CHECK(s.parse(walls) && s.size() == 2 && !s.parse("solid 0 1 0 0 0 1 0 0 0 1 0 0 0\n") && s.parse(walls));
  float a[3] = {0, -10, 1}, b[3] = {0, 0, 1}, c[3] = {0, -10, 3.2f}, d[3] = {0, -4, 3.2f}, at, n[3];
  CHECK(s.hit(a, b, &at, n) && std::fabs(at - 0.4f) < 0.01f && n[1] < -0.99f);
  CHECK(!s.hit(c, d));
  NavMap m;
  CHECK(m.parse(text) && !m.levels() && find_roofs(*m.graph(), s).size() >= 18);
  // Deathmatch on a part of it: no step leads out, one from outside leads back in.
  {
    const NavGraph& g = *m.graph();
    int in = 0, out = 0;
    for (int t = 0; t < g.tris; t++) {
      if (g.c[size_t(t) * 3 + 1] < g.c[size_t(in) * 3 + 1]) in = t;
      if (g.c[size_t(t) * 3 + 1] > g.c[size_t(out) * 3 + 1]) out = t;
    }
    const float *here = &g.c[size_t(in) * 3], *there = &g.c[size_t(out) * 3];
    CHECK(!m.outside(there) && !m.leaves(here, there));
    PlayArea part;
    for (float x : {-1.0f, 1.0f})
      for (float y : {-1.0f, 1.0f}) part.add(here[0] + x, here[1] + y);
    m.limit(part);
    CHECK(!m.outside(here) && m.outside(there) && m.leaves(here, there) && !m.leaves(there, here) && !m.leaves(there, there));
    m.limit(PlayArea());
    CHECK(!m.outside(there));
  }
  // Its walls in the map's file hold where the ground lies lower than their foot, and with no spawn point the
  // part a player stands in counts.
  {
    std::string flat = "# navmesh dump\nmgr 0 id 1\nmesh 0\n", tri, i = "i";
    for (int y = 0; y <= 10; y++)
      for (int x = 0; x <= 10; x++) flat += "v " + std::to_string(x * 4) + " " + std::to_string(y * 4) + " 6\n";
    for (int y = 0; y < 10; y++)
      for (int x = 0; x < 10; x++) {
        const int k = y * 11 + x;
        tri += "t\nt\n";
        for (int c : {k, k + 1, k + 12, k, k + 12, k + 11}) i += " " + std::to_string(c);
      }
    flat += tri + i + "\nwall dm -1 20 41 20 8.00 25.70\n";
    const float here[3] = {10, 10, 6}, there[3] = {10, 30, 6};
    NavMap venice;
    CHECK(venice.parse(flat + "mark dmspawn 1 10 10 6\n") && venice.limit_deathmatch() && !venice.outside(here) && venice.outside(there));
    CHECK(venice.in_play() == 100 && venice.leaves(here, there));
    // One of them 0.2 m from a wall that cuts its triangle, whose middle lies beyond.
    std::string cut = flat;
    cut.replace(cut.find("-1 20 41 20"), 11, "-1 21 41 21");
    NavMap edge;
    CHECK(edge.parse(cut + "mark dmspawn 1 10 10 6\nmark dmspawn 2 9 20.8 6\n") && edge.limit_deathmatch() && !edge.outside(here) && edge.outside(there));
    // On one triangle, 0.5 m before that wall and 0.5 m behind it.
    const float before[3] = {9, 20.5f, 6}, behind[3] = {9, 21.5f, 6};
    CHECK(!edge.outside(before) && edge.outside(behind) && edge.leaves(before, behind));
    std::vector<float> way;
    CHECK(edge.walk_route(here, before, way, &edge.limits()) && !edge.walk_route(here, behind, way, &edge.limits()));
    // The other modes keep to the ordinary walls.
    NavMap wanted;
    CHECK(wanted.parse(flat + "wall mode 20 -1 20 41 8.00 25.70\n") && wanted.limit_ordinary(there) && wanted.in_play() == 100);
    const float beyond[3] = {30, 30, 6};
    CHECK(wanted.outside(beyond) && !wanted.outside(here) && !wanted.outside(there));
    NavMap bare;
    CHECK(bare.parse(flat) && !bare.limit_deathmatch() && bare.limit_deathmatch(there) && bare.outside(here) && !bare.outside(there));
  }
  // As the import does it.
  std::vector<NavPlace> places(1);
  places[0].id = 0xa63f9092, places[0].m[0] = places[0].m[4] = places[0].m[8] = 1;
  auto with = [&](const std::vector<float>& roofs, const std::vector<NavHop>& hops) {
    std::string t = text + "mgr 0 id 9999\nmesh 0\n", tri, i = "i";
    for (size_t k = 0; k < roofs.size(); k += 3) {
      t += "v " + std::to_string(roofs[k]) + " " + std::to_string(roofs[k + 1]) + " " + std::to_string(roofs[k + 2]) + "\n", i += " " + std::to_string(k / 3);
      if (k % 9 == 0) tri += "t\n";
    }
    t += tri + i + "\n" + hops_text(places, hops);
    return m.parse(t);
  };
  auto roofs = find_roofs(*m.graph(), s);
  CHECK(with(roofs, {}));
  auto holds = [](std::initializer_list<float> heights) {
    std::vector<Hold> out;
    for (float z : heights) {
      Hold h;
      h.a[0] = -3, h.b[0] = 3, h.a[1] = h.b[1] = -3, h.a[2] = h.b[2] = z, h.out[1] = -1, h.place = 0;
      out.push_back(h);
    }
    return out;
  };
  auto low = find_hops(*m.graph(), s), all = find_hops(*m.graph(), s, holds({7.2f, 8.4f, 9.7f, 11.05f}));
  auto count = [](const std::vector<NavHop>& v, int kind) { return std::count_if(v.begin(), v.end(), [&](auto& h) { return h.kind == kind; }); };
  CHECK(count(low, NavHop::Run) > 0 && count(low, NavHop::Climb) == 0 && count(all, NavHop::Climb) > 0);
  // Every hold in reach of the one before: a hand's reach, or a leap while the feet are on the wall. Else no climb.
  auto climb = [&](std::initializer_list<float> heights) {
    std::string moves;
    for (auto& h : find_hops(*m.graph(), s, holds(heights)))
      if (h.kind == NavHop::Climb && moves.empty())
        for (auto& g : h.grabs) moves += "crl"[g.move];
    return moves;
  };
  CHECK(climb({7.2f, 8.4f, 9.7f, 11.05f}) == "crrr" && climb({7.2f, 9.9f, 11.05f}) == "clr" && climb({7.2f, 8.4f, 9.9f, 11.05f}) == "clr");
  CHECK(climb({7.2f, 8.4f, 11.05f}).empty() && climb({6.0f, 8.4f, 9.7f, 11.05f}).empty() && climb({7.2f, 8.4f, 9.7f}).empty());
  float street[3] = {2, -15, 0}, roof[3] = {4.5f, -4.5f, 3.1f}, top[3] = {0, 0, 11.1f};
  std::vector<float> way;
  std::vector<int> hop;
  CHECK(with(roofs, low) && m.level_route(street, roof, way, hop, 1) && hop.size() * 3 == way.size());
  CHECK(std::count_if(hop.begin(), hop.end(), [](int h) { return h >= 0; }) == 1 && std::fabs(way.back() - 3.1f) < 0.01f);
  CHECK(!m.level_route(street, top, way, hop, 1) && !m.walk_route(street, roof, way));
  CHECK(with(roofs, all) && m.level_route(street, top, way, hop, 1));
  // Over the edge and down from hold to hold, where a drop is too deep: until 4.4 m are left (here to the
  // roof 3.1 m up), and only where holds go on.
  auto down = [&](std::initializer_list<float> heights) {
    std::vector<float> at;
    for (auto& h : find_hops(*m.graph(), s, holds(heights), 5))
      if (h.kind == NavHop::Down && at.empty() && h.from[2] > 11)
        for (auto& g : h.grabs) at.push_back(g.at[2]);
    return at;
  };
  auto near_to = [](const std::vector<float>& a, std::initializer_list<float> b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](float x, float y) { return std::fabs(x - y) < 0.01f; });
  };
  CHECK(near_to(down({5.0f, 6.0f, 7.2f, 8.4f, 9.7f, 11.05f}), {11.05f, 9.7f, 8.4f}));
  CHECK(down({7.2f, 8.4f, 11.05f}).empty() && down({7.2f, 8.4f, 9.7f}).empty());
  // Hand over hand along an edge: only the second and third hold are longer than a grip, and only there does it go on.
  std::vector<Hold> bent = holds({7.2f, 8.4f, 9.7f, 11.05f});
  for (size_t i : {0, 1}) bent[i].b[0] = i ? 1.5f : -1.0f;
  for (size_t i : {2, 3}) bent[i].a[0] = 1.2f;
  auto sideways = find_hops(*m.graph(), s, bent);
  auto along = std::find_if(sideways.begin(), sideways.end(), [](auto& h) {
    return h.kind == NavHop::Climb && std::any_of(h.grabs.begin(), h.grabs.end(), [](auto& g) { return g.move == NavGrab::Side; });
  });
  CHECK(along != sideways.end() && along->to[0] > 0.9f && along->from[0] < 0 && with(roofs, sideways) && with(roofs, all));
  CHECK(nav_side_steps(0.75f) == 1 && nav_side_steps(1.5f) == 2 && nav_side_steps(0.8f) == 2);
  auto up = std::find_if(m.graph()->hops.begin(), m.graph()->hops.end(), [](auto& h) { return h.kind == NavHop::Climb; });
  CHECK(up != m.graph()->hops.end() && up->grabs.size() == 4 && std::fabs(up->grabs[1].at[2] - 8.4f) < 0.01f && up->grabs[0].wall[1] > 0.99f && m.graph()->places[0].id == 0xa63f9092);
  CHECK(std::count_if(hop.begin(), hop.end(), [](int h) { return h >= 0; }) == 2 && !m.street(0, 0, 11.1f, 1) && m.street(2, -15, 0, 1));
  CHECK(m.level_route(roof, street, way, hop, 1));  // and down again
  // A lift beside the house, its second axis away from the wall: from three sides, onto the roof 3.1 m up.
  RopeLift lift;
  lift.id = 0x9fcfe211, lift.at[0] = 4, lift.at[1] = -6.9f, lift.x[0] = -1, lift.up = 4;
  auto lifts = find_lifts(*m.graph(), s, {lift});
  CHECK(lifts.size() == 3 && std::fabs(lifts[0].to[2] - 3.1f) < 0.01f && std::fabs(lifts[0].from[1] + 9.96f) < 0.01f && lifts[0].wall[1] > 0.99f);
  CHECK(with(roofs, lifts) && m.graph()->hops.size() == 3 && m.graph()->hops[0].lift == 0x9fcfe211 && std::fabs(m.graph()->hops[0].lift_x[0] + 1) < 0.01f);
}

// Same bytes as a recorded message, but the last digits of the floats at these places and of directions.
static bool like(const std::vector<uint8_t>& a, const char* recorded, std::initializer_list<size_t> floats) {
  auto b = acr::bots::unhex(recorded);
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size();) {
    if (std::find(floats.begin(), floats.end(), i) != floats.end()) {
      float x, y;
      std::memcpy(&x, &a[i], 4), std::memcpy(&y, &b[i], 4);
      if (!(std::fabs(x - y) < 0.05f)) return false;
      i += 4;
    } else if (std::abs(int(int8_t(a[i])) - int(int8_t(b[i]))) > 2) {
      return false;
    } else {
      i++;
    }
  }
  return true;
}

// A jump to a swing pole and a swing off it against the recorded ones. The hands were elsewhere on it then.
static void test_pole() {
  using namespace acr::bots;
  const float in[2] = {-1, 0}, back[2] = {1, 0};
  const HayPlace pole{0x97f07fba, {-36.95f, 157.75f, 13.2f}, {0, -1}};
  auto a = pole_jump(pole, in, true);
  auto b = acr::bots::unhex("0a070767000515ebd113c29a8d1c4313335341b529b93f0054383d0000803500007e7f0000007e0020108000000000ba7ff097168000000015"
             "000000000000000000000000000000000000000000000000000000000000000000010100000000000000000016000000800000");
  CHECK(a.size() == b.size());
  std::fill(a.begin() + 7, a.begin() + 31, 0), std::fill(b.begin() + 7, b.begin() + 31, 0);
  for (size_t i = 0; i < a.size() && i < b.size(); i++) CHECK(std::abs(int(int8_t(a[i])) - int(int8_t(b[i]))) <= 1);
  a = pole_catch(pole, in), b = acr::bots::unhex("106592020000001f00000000000000803f00ffffffff0000000052154f3e91f1273d380480000000007fae0004000100007f00ba7ff09705720004000100007f00ba7ff097054d001dd70001080000");
  CHECK(a.size() == b.size() && a[36] == 0x81);
  auto s16 = [](const std::vector<uint8_t>& v, size_t i) { return int(int16_t(v[i] | v[i + 1] << 8)); };
  CHECK(a.size() > 60 && std::abs(s16(a, 30) - s16(b, 30)) <= 2 && std::abs(s16(a, 32) - s16(b, 32)) <= 2 && std::abs(s16(a, 34) - s16(b, 34)) <= 3);
  CHECK(s16(a, 42) - s16(a, 56) == 60 && s16(b, 42) - s16(b, 56) == 60 && a[49] == 0x7f && std::equal(a.begin() + 51, a.begin() + 55, b.begin() + 51));
  a = pole_catch(pole, back);
  CHECK(s16(a, 42) - s16(a, 56) == -60 && a[49] == 0x81);
  const float to[3] = {-21.5601f, 157.1165f, 8.3950f};
  a = pole_swing(to), b = acr::bots::unhex("07300f60007b14acc1d41e1d43a85106410000000000000000000000000000000000000000000101010000000000000000010000000000"
                                       "00000000000000000000000000000000000000000000000000000000000000010100000000000000000000000080");
  CHECK(a.size() == b.size() && std::equal(a.begin() + 17, a.end(), b.begin() + 17));
}

// Stepping on a rope, and running over it, against the Deck's of 2026-12-26.
static void test_rope() {
  using namespace acr::bots;
  const float at[3] = {-22.9574f, -25.1515f, 19.9128f}, on[3] = {0, 0.7566f, 0};
  CHECK(like(rope_step_on(at, on), "04340723000214f4a8b7c15a36c9c1664d9f41000000001400000000e0b2413f0000000000000000", {7, 11, 15, 24, 28, 32}));
  BodyFrame f;
  f.beam = f.beam_run = true, f.beam_speed = 3.9f, f.fx = 0.285f, f.fy = 0.958f;
  auto d = player_ds1(f);
  // Bits 1, 4 numbers, no event, then the member: 80000044, 2.25 m/s, the way.
  std::string bits;
  for (uint8_t b : d)
    for (int k = 7; k >= 0; k--) bits += char('0' + (b >> k & 1));
  CHECK(bits.find("10000000" "00000000" "00000000" "01000100" "00000000" "00010010" "00100100" "01111010") != std::string::npos);
}

// Corner lanterns against the recorded ones, all round the same corner.
static void test_lantern() {
  using namespace acr::bots;
  const HayPlace lantern{0x06c5ada4, {-15.9744f, -39.0121f, 11.9235f}, {-0.70711f, -0.70711f}};
  const float y[2] = {0, -1}, x[2] = {1, 0}, back[2] = {-1, 0}, first[3] = {-16.48f, -35.72f, 7.81f}, second[3] = {-12, -39.91f, 8.31f};
  float hands[3];
  lantern_hands(lantern, hands);
  CHECK(std::fabs(hands[0] + 16.97f) < 0.01f && std::fabs(hands[1] + 40.01f) < 0.01f && std::fabs(hands[2] - 10.42f) < 0.01f);
  const std::string zeros(66, '0'), tail = zeros + "010100000000000000000016000000800000";
  CHECK(like(lantern_grab(lantern, first, false),
             ("0a07076700051548cb87c1830b20c296c82641f07ab43f000000000000c0bf00007fed7d00b59a0001010000040000a4adc506160000040015" + tail).c_str(), {7, 11, 15, 19, 23, 27}));
  CHECK(like(lantern_grab(lantern, second, true),
             ("0a2902076700051548cb87c1830b20c296c82641f07ab43f000000000000c0bf00007f7be400bd6b0001010000040000a4adc506160000040015" + tail).c_str(), {8, 12, 16, 20, 24, 28}));
  const float aim[3] = {-12.07f, -39.91f, 8.31f};
  CHECK(like(lantern_leave(aim, x), "060d340a00e549fb69f03f03810000", {}));
  CHECK(like(lantern_far(lantern, second, back), "060c332d000000c0c17ba81fc24af80441f07ab43f000000000000c0bf00007f7be400bd6b00010101000000000000000001"
             , {5, 9, 13, 17, 21, 25}));
  const float a[3] = {-12, -39.046f, 8.31f}, b[3] = {-12, -40.9995f, 8.31f};
  CHECK(like(beam_stand(second, a, b), "0a0a09310004000040c17ba81fc266f6044100000000000080bf00000000000040c12f2f1cc266f60441000040c1f4ff23c266f60441",
             {6, 10, 14, 18, 22, 26, 30, 34, 38, 42, 46, 50}));
  const float m[12] = {0, 1, 0, -1, 0, 0, 0, 0, 1, -15.9925f, -35.567f, 4.199f};
  const EdgePoint side{{-17.4998f, -35.627f, 7.8139f}, {0, 1}, 0x0957d5ae, m, false};
  CHECK(like(beam_jump(side), ("0447026100010000000000008000a0ff8bc14f820ec29e0bfa40c7c775bd3000c03f445c674000007e007f007e000002080100000000aed55709" + zeros + "0101000000000000000000").c_str(),
             {14, 18, 22, 26, 30, 34}));
  CHECK(like(beam_reached(side), ("060918450000080001a3ff8bc14f820ec29e0bfa40007f0000aed5570901" + std::string(88, '0')).c_str(), {9, 13, 17}));
  const float ground[3] = {16.155f, 142.1906f, 16.4337f};
  CHECK(like(beam_off(ground), ("0a29020767000515fc3d8141ce300e43307883410000000000000000000000000000000000000000000101010000000000000000160100000015" + tail).c_str(), {8, 12, 16}));
  // Where the body was: seconds after it passed below the hands.
  const float turn[][3] = {{0.32f, -16.34f, -41.89f}, {0.52f, -15.55f, -42.15f}, {0.72f, -15.08f, -41.37f}, {1.03f, -12.07f, -39.91f}};
  for (auto& r : turn) {
    float o[3];
    turn_place(r[0], hands, y, x, aim, o);
    CHECK(std::hypot(o[0] - r[1], o[1] - r[2]) < 0.15f && o[2] > 7.9f && o[2] < 8.32f);
  }
  const float far[][3] = {{0.34f, -19.04f, 9.06f}, {0.64f, -20.7f, 9.87f}, {1.14f, -24.01f, 7.84f}, {1.6f, -26.93f, 4.11f}};
  for (auto& r : far) {
    float o[3];
    far_place(r[0], hands, back, o);
    CHECK(std::hypot(o[0] - r[1], o[2] - r[2]) < 0.15f);
  }
  CHECK(std::fabs(far_time(hands[2] - 4.11f) - 1.6f) < 0.05f && far_time(hands[2] - 0.5f) > 1.9f);
}

// Leaps of faith against the two recorded ones, both from the beam at 11, 129 into the cart at 5.76, 130.89.
static void test_leap() {
  using namespace acr::bots;
  const float beam[3] = {11, 129, 16.8f}, dir[2] = {-1, 0}, edge[3] = {beam[0] - kLeapEdge, 129, 16.8f};
  const HayPlace hay{0xa47f6e75, {5.7643614f, 130.89f, 4.2016373f}, {0, -1}};
  CHECK(like(leap_step_on(beam, dir), "04340723000214ecc9264156000143e361864100000000142823a1bf00000a3b0000000000000000", {7, 11, 15, 24, 28}));
  CHECK(like(leap_off(hay, edge),
             "0a29020767000515a675b840d7e3024303a7b9407b573bb500000000cccccc3f00007f71c70039710001010008000000756e7fa41600080000150000"
             "00000000000000000000000000000000000000000000000000000000000000010100000000000000000016000000800000",
             {8, 12, 16, 20, 24, 28}));
  auto land = leap_land(hay, edge);
  CHECK(like(land, "060b142c007bbdc6401eaa024303a7b940cee3663e507de43ecccccc3f00007f71c70039710001010008000000756e7fa4", {5, 9, 13, 17, 21, 25}));
  // Where the body was at these times.
  const float path[][4] = {{0.34f, 8.23f, 129.27f, 17.97f}, {0.74f, 7.28f, 129.61f, 18.14f}, {1.15f, 6.73f, 129.96f, 16.31f},
                           {1.55f, 6.38f, 130.31f, 11.78f}, {1.97f, 6.15f, 130.68f, 5.74f}, {2.2f, 5.76f, 130.89f, 4.20f}};
  for (auto& p : path) {
    float at[3];
    leap_place(p[0], edge, dir, hay.at, at);
    CHECK(std::hypot(at[0] - p[1], at[1] - p[2]) < 0.15f && std::fabs(at[2] - p[3]) < 0.35f);
  }
  CHECK(std::fabs(leap_time(12.6f) - 1.97f) < 0.05f && leap_time(6) > 1.3f && leap_time(6) < 1.6f && leap_time(16) > 2.1f);
  std::vector<uint8_t> args(12), jump;
  args[6] = 1;
  args.insert(args.end(), land.begin(), land.end());
  CHECK(read_hide_move(args, &jump) == HideMove::Enter && jump == hide_enter(hay.id));
  // On the beam the game sends other data than on the ground.
  for (auto [recorded, speed, fy] : {std::tuple{"f700d90ca44196bd3a90d5000000000c17021e00b5e9d486", 1.378f, 15}, {"f380d90ca44189c07ad0d5000000000c17020c004e03d686", 1.378f, 6}}) {
    const auto was = acr::bots::unhex(recorded);
    auto at = read_player_ds1(was);
    BodyFrame f;
    f.x = at.x, f.y = at.y, f.z = at.z, f.t = at.t;
    f.fx = -127.2f / 128, f.fy = (float(fy) + 0.2f) / 128, f.beam = true, f.beam_speed = speed;
    CHECK(player_ds1(f) == was);
  }
}

// What comes with the server reads back whole.
static void test_learned() {
  using namespace acr::bots;
  std::string rhodes = learned_before(0x17ab04f4), juderia = learned_before(0xbc7946e7);
  CHECK(read_climbs(rhodes).size() == 9 && read_climbs(juderia).size() == 11 && read_spots(juderia).size() == 1);
  CHECK(rhodes.compare(rhodes.size() - 4, 4, "end\n") == 0 && learned_before(0).empty() && learned_before(0x12345678).empty());
}

// The game goes on to another map after a match, and may still name the one before.
static void test_match_map() {
  using namespace acr::bots;
  namespace fs = std::filesystem;
  auto dir = fs::temp_directory_path() / "acr_test_nav";
  fs::remove_all(dir);
  fs::create_directories(dir);
  auto square = [&](const char* file, int world, int from, int to) {
    std::ofstream f((dir / file).string());
    f << "# navmesh dump\nworld " << world << " test\nmgr 0 id 1\nmesh 0\n";
    for (int i = 0; i < 4; i++) f << "v " << (i & 1 ? to : from) << " " << (i & 2 ? to : from) << " 5\n";
    f << "t\nt\ni 0 1 3 0 3 2\n";
    if (world != 33) f << "breaker " << world << " " << to << " " << to << " 5 door\n";
  };
  square("one.txt", 11, 0, 40);
  square("two.txt", 22, 30, 90);
  square("solo.txt", 33, 0, 90);  // no chase breakers, no hay: a single player map
  std::ofstream((dir / "maps.txt").string()) << "777 one.txt\n";
  CHECK(nav_load(dir.string()) == 2);
  auto on = [] { return nav_map().world(); };
  nav_set_match_map(777);
  CHECK(nav_select(10, 12, 5, 1000) && on() == 0x11);
  CHECK(nav_select(35, 33, 5, 2000) && on() == 0x11);  // both have ground: stays
  uint32_t changes = nav_changes();
  // A bot joins the next match: the session still has the id of the one before.
  nav_set_match_map(777);
  CHECK(nav_select(80, 70, 5, 3000) && on() == 0x22 && nav_changes() == changes + 1);
  // Begun where both have ground: the right map follows from where the players go, or from the game.
  nav_set_match_map(777);
  CHECK(nav_select(35, 33, 5, 4000) && on() == 0x11);
  for (int t = 5; t < 9; t++) CHECK(nav_select(80, 70, 5, uint64_t(t) * 1000) && on() == 0x11);
  CHECK(nav_select(80, 72, 5, 9000) && on() == 0x22);
  nav_set_match_map(777);
  CHECK(nav_select(35, 33, 5, 11000) && on() == 0x11);
  nav_set_world(0x22);
  CHECK(nav_select(35, 33, 5, 12000) && on() == 0x22);
  CHECK(nav_select(10, 12, 25, 90000) && on() == 0x22);  // the game's word holds, wherever they climb
  // The next match: the game still names the map before, but the match's own chase breakers tell at once.
  nav_new_match();
  nav_saw_breaker(0x11), nav_saw_breaker(0x77);
  CHECK(nav_select(35, 33, 5, 90500) && on() == 0x11);
  // ... and so does what the game says once the match has begun, even with the player off that map's streets.
  nav_new_match();
  nav_set_world(0x22);
  CHECK(nav_select(10, 12, 5, 90800) && on() == 0x22);
  nav_new_match();
  CHECK(!nav_select(500, 500, 5, 91000));  // on neither map: no navmesh
  nav_set_world(0);
  fs::remove_all(dir);
}

static void test_spots_and_skill() {
  using namespace acr::bots;
  std::vector<HidingSpot> spots{{10, 20, 0, hide_enter(0x11223344)}};
  CHECK(!add_spot(spots, {10.1f, 20, 0, hide_enter(0x11223344)}));   // known
  CHECK(!add_spot(spots, {10.5f, 20, 0, hide_enter(5)}));            // the same place
  CHECK(add_spot(spots, {12, 20, 0, hide_enter(0x11223344)}));       // the same object, better placed
  CHECK(add_spot(spots, {-3.25f, 7, 1.5f, hide_enter(0xfa1e9b01)}));
  CHECK(spots.size() == 2 && spots[0].x == 12);
  auto back = read_spots("junk\nspot 1 2\nspot 1 2 3 zz\nspot 1 2 3 0461\n" + spot_text(spots[0]) + spot_text(spots[1]));
  CHECK(back.size() == 2 && back[1].x == -3.25f && back[1].z == 1.5f && back[1].jump == spots[1].jump);

  Skill s;
  std::string wrong;
  CHECK(set_skill("normal", &s, &wrong) && skill_text(s) == skill_text(Skill{}));
  CHECK(set_skill("Hard, hide=20 notice 0", &s, &wrong) && s.breakers == 90 && s.hide == 20 && s.notice == 0);
  Skill before = s;
  for (const char* bad : {"easy hide=101", "easy hide", "easy fast=3", "hide=x", "hide=-1"}) {
    CHECK(!set_skill(bad, &s, &wrong) && !wrong.empty() && skill_text(s) == skill_text(before));
  }
  s.reaction = 50;
  CHECK(std::fabs(s.delay() - 1.0f) < 0.001f);
}

// A port the system picks is never shared with another socket (a bot would go deaf).
static void test_own_ports() {
  CHECK(acr::net::net_init());
  std::vector<std::unique_ptr<acr::net::UdpSocket>> all;
  std::set<uint16_t> ports;
  for (int i = 0; i < 500; i++) {
    all.push_back(std::make_unique<acr::net::UdpSocket>());
    if (!all.back()->bind("0.0.0.0", 0)) break;
    ports.insert(all.back()->port());
  }
  CHECK(all.size() == 500 && ports.size() == 500);
}

// Against what a real player's game sent and showed (positions and session times are the match's own).
static void test_rewards() {
  acr::RewardRule r;
  std::string wrong;
  CHECK(r.apply(700) == 700 && r.text() == "x1");
  CHECK(acr::set_reward("2.5 min=100 max 5000", &r, &wrong));
  CHECK(r.apply(0) == 0 && r.apply(10) == 100 && r.apply(300) == 750 && r.apply(4000) == 5000);
  CHECK(!acr::set_reward("nan", &r, &wrong) && !acr::set_reward("-1", &r, &wrong) && !acr::set_reward("min", &r, &wrong));
  CHECK(!acr::set_reward("min 6000", &r, &wrong) && r.min == 100);
  CHECK(acr::set_reward("x1 max 0 min 0", &r, &wrong) && r.apply(9999) == 9999);
}

static void test_rules() {
  using namespace acr;
  // The packer: whatever it makes, the game's format gives the same back
  std::string xml = "<Root>";
  for (int i = 0; i < 4000; i++) xml += "<CooldownDuration value=\"" + std::to_string(30 + i % 7 * 10) + ".0\" /><Other" + std::to_string(i * i) + " />";
  for (size_t n : {size_t(0), size_t(1), size_t(2), size_t(7), size_t(8), size_t(300), size_t(0x8000)}) {
    std::string packed = lzo2a_pack(reinterpret_cast<const uint8_t*>(xml.data()), n), back;
    CHECK(lzo2a(reinterpret_cast<const uint8_t*>(packed.data()), packed.size(), n, back) && back == xml.substr(0, n));
  }
  std::string runs(20000, 'a'), back, packed = lzo2a_pack(reinterpret_cast<const uint8_t*>(runs.data()), runs.size());
  CHECK(packed.size() < 200 && lzo2a(reinterpret_cast<const uint8_t*>(packed.data()), packed.size(), runs.size(), back) && back == runs);

  auto pad = [](const std::string& body) { return body + "<!--" + std::string(400, ' ') + "-->"; };
  auto item = [](const std::string& cls, int index, const std::string& body) {
    return "<Reference propertyName=\"UnlockableReferenceList\" objID=\"9" + std::to_string(index) + "\"><" + cls + " memberName=\"UnlockableReferenceList\"><Icon value=\"3\" /><Index value=\"" +
           std::to_string(index) + "\" />" + body + "</" + cls + "></Reference>";
  };
  const std::pair<const char*, std::string> files[] = {
      {"levelxpmanager", pad("<XP value=\"0\" /><XP value=\"1000\" /><XP value=\"3000\" />")},
      {"warehouse", xml + item("AbilityPoison", 642, "<Price value=\"60\" /><m_CooldownDuration Array_Size=\"3\"><CooldownDuration value=\"90.0\" /><CooldownDuration value=\"80.0\" />"
                                                     "<CooldownDuration value=\"75.0\" /></m_CooldownDuration><Delay value=\"6.5\" /><Range value=\"1.5\" />") +
                       item("CharacterWeapon", 1, "<Price value=\"25\" />")},
      {"globalparams", pad("<MaxTimeNotMoving value=\"360.0\" /><FinishKillWindowOfOpportunityLength value=\"5.0\" /><KickKills value=\"true\" />"
                           "<ThreatmeterNeutralSpeed value=\"-0.067\" /><ThreatmeterNeutralSpeed value=\"-0.101\" />")},
      {"scorebonusmanager", pad("<Reference propertyName=\"ScoreBonusList\" objID=\"777\"><ScoreBonusData><Index value=\"16\" /><Value value=\"350\" /><ADBFinalValue value=\"450\" />")},
      {"unlockablemanager", pad("<UnlockConditionLevel memberName=\"UnlockCondition\"><Level value=\"10\" /><UnlockConditionCode memberName=\"UnlockCondition\"><Level value=\"10\" />")},
      {"gamemode_catsmice", pad("<GameMode Name=\"X\" MinPlayers=\"4\" MaxPlayers=\"8\" MaxPlayersPerTeam=\"4\" PrivateMinPlayers=\"4\" "
                                "PlayerThresholdForEndSession=\"3\"><GBrick_Round NumberOfRounds=\"2\" InterroundDuration=\"15.f\" />"
                                "<GBrick_Timer GameDuration=\"300\" Duration3Teams=\"240\" /><GBrick_TimerX GameDuration=\"300\" />"
                                "<GBrick_Respawn RespawnTime=\"0\" /><GBrick_Respawn RespawnTime=\"0\" UseDeathRespawnRule=\"true\" />"
                                "<GBrick_LessFrustratingTarget MinWaitTime=\"8.f\" MaxWaitTime=\"15.0f\" /></GameMode>")},
      {"gamemode_tuto1", pad("<GameMode MinPlayers=\"1\" MaxPlayers=\"1\"><GBrick_Timer GameDuration=\"300\" />")}};
  std::string dir, body;
  for (auto& [name, text] : files) {
    std::string e = pack_entry(text), size = std::to_string(e.size());
    dir += name + std::string(40 - strlen(name), '\0') + size + std::string(8 - size.size(), '\0');
    body += e;
  }
  std::string all = dir + std::string(48, '\0') + body + "rest";
  std::vector<uint8_t> gs(all.begin(), all.end());
  std::string wrong;
  GameRules r;
  CHECK(r.load(gs, &wrong) && r.changed().empty() && r.bundle(&wrong) == gs);
  auto entry = [&](const std::vector<uint8_t>& from, const std::string& name) {
    std::string text;
    for (auto& e : read_bundle(from))
      if (e.name == name) CHECK(unpack_entry(e, text));
    return text;
  };
  auto has = [&](const std::string& text, std::initializer_list<const char*> parts) {
    for (const char* p : parts)
      if (text.find(p) == std::string::npos) return std::printf("missing: %s\n", p), false;
    return true;
  };
  // What there is a place for, and in which numbers
  CHECK(r.find("ability.poison.cooldown2") && !r.find("ability.poison.radius") && !r.find("ability.decoy.cooldown") && !r.find("mode.wanted.length"));
  CHECK(r.value("ability.poison.cooldown") == 900 && r.value("ability.poison.delay") == 650 && r.value("idle") == 6 && r.value("mode.manhunt.length") == 300);
  CHECK(r.value("xp") == 100 && r.value("bonus.16") == 450 && r.value("level.3") == 3000 && r.value("nonsense") == -1 && r.value("global.kick_kills") == 1);
  CHECK(r.find(rule_id("level.3")) == r.find("level.3") && r.find("level.3")->title == "LEVEL 3" && !r.find("level.4"));
  int v = 0;
  CHECK(GameRules::read(*r.find("ability.poison.cooldown"), "22.5", v) && v == 225 && !GameRules::read(*r.find("idle"), "2x", v) && !GameRules::read(*r.find("idle"), "-1", v));
  for (auto& [key, n] : {std::pair<const char*, int>{"cooldowns", 50}, {"length", 150}, {"rounds", 4}, {"players", 2}, {"most", 6}, {"wait", 50}, {"finish", 200}, {"idle", 10}}) {
    CHECK(r.allows(*r.find(key), n));
    r.set(key, n);
  }
  CHECK(!r.allows(*r.find("cooldowns"), 0) && r.allows(*r.find("rounds"), 0) && !r.allows(*r.find("most"), 1));
  std::vector<uint8_t> changed = r.bundle(&wrong);
  CHECK(wrong.empty() && std::string(changed.end() - 4, changed.end()) == "rest");
  CHECK(entry(changed, "levelxpmanager") == files[0].second && entry(changed, "gamemode_tuto1") == files[6].second);
  CHECK(read_level_table(changed) == (std::vector<uint32_t>{0, 1000, 3000}));
  CHECK(has(entry(changed, "warehouse"), {"<CooldownDuration value=\"45.0\" /><CooldownDuration value=\"40.0\" /><CooldownDuration value=\"37.5\" />"}));
  CHECK(has(entry(changed, "globalparams"), {"NotMoving value=\"600.0\"", "Length value=\"10.0\""}));
  CHECK(has(entry(changed, "gamemode_catsmice"),
            {" MinPlayers=\"2\" MaxPlayers=\"6\" MaxPlayersPerTeam=\"3\" PrivateMinPlayers=\"2\" PlayerThresholdForEndSession=\"2\"",
             "NumberOfRounds=\"4\" InterroundDuration=\"15.f\"", "<GBrick_Timer GameDuration=\"450\" Duration3Teams=\"360\"",
             "<GBrick_TimerX GameDuration=\"300\"", "MinWaitTime=\"4.0f\" MaxWaitTime=\"7.5f\""}));
  // The same for the client: the menu's numbers, and those for a game that is running
  CHECK(has("\n" + r.text(), {("\nrule " + std::to_string(rule_id("cooldowns")) + " 50 100\n").c_str(), "\nmode 12 GameMode.MaxPlayers 6\n", "\nmode 12 GBrick_Timer.GameDuration 450\n",
                              "\nmode 12 Death.RespawnTime 0\n", "\nglobal 0 MaxTimeNotMoving 600\n", "\nitem 642 CooldownDuration 45 40 37.5\n", "\nbonus 16 Value 350\n",
                              "\nxp 0 XP 0 1000 3000\n", "\nunlock 0 Level 10\n", "\nprice -1 25 -1 "}));
  // One for a single ability or mode counts on top of those for all, in whatever order they are set
  r.set("ability.poison.cooldown", 300), r.set("cooldowns", 200);
  CHECK(r.value("ability.poison.cooldown") == 300 && r.value("ability.poison.cooldown2") == 1600 && r.changed().size() == 9);
  r.set("ability.poison.cooldown", 1800);  // what it is anyway
  CHECK(r.changed().size() == 8);
  r.set("mode.manhunt.most", 4), r.set("mode.manhunt.respawn", 5), r.set("mode.manhunt.wait_min", 90), r.set("level.2", 5000), r.set("unlocks", 0), r.set("global.kick_kills", 0);
  r.set("bonus.16", 500), r.set("prices", 50), r.set("prices.weapons", 0), r.set("global.meter_down", 200), r.set("ability.poison.delay", 25);
  CHECK(r.value("mode.manhunt.wait_max") == 90 && r.value("ability.poison.price") == 30);
  changed = r.bundle(&wrong);
  CHECK(has(entry(changed, "gamemode_catsmice"), {" MinPlayers=\"2\" MaxPlayers=\"4\" MaxPlayersPerTeam=\"2\"", "MinWaitTime=\"9.0f\" MaxWaitTime=\"9.0f\"",
                                                  "<GBrick_Respawn RespawnTime=\"0\" /><GBrick_Respawn RespawnTime=\"5\""}));
  CHECK(has(entry(changed, "levelxpmanager"), {"<XP value=\"0\" /><XP value=\"5000\" /><XP value=\"5000\" />"}));
  CHECK(has(entry(changed, "unlockablemanager"), {"<Level value=\"1\" /><UnlockConditionCode memberName=\"UnlockCondition\"><Level value=\"10\" />"}));
  CHECK(has(entry(changed, "scorebonusmanager"), {"<Value value=\"400\" /><ADBFinalValue value=\"500\" />"}));
  CHECK(has(entry(changed, "globalparams"), {"<KickKills value=\"false\" />", "value=\"-0.134\" /><ThreatmeterNeutralSpeed value=\"-0.202\" />"}));
  CHECK(has(entry(changed, "warehouse"), {"<Delay value=\"0.25\" />", "<Index value=\"1\" /><Price value=\"0\" />"}));
  // A server that starts from those settings has the same numbers
  GameRules again;
  CHECK(again.load(changed, &wrong) && again.value("bonus.16") == 500 && again.value("mode.manhunt.wait_max") == 90 && again.value("ability.poison.delay") == 25);
  r.clear();
  CHECK(r.bundle(&wrong) == gs);
  // Saved with its length in front: that is kept right too
  std::vector<uint8_t> prefixed(4);
  for (int i = 0; i < 4; i++) prefixed[i] = uint8_t(gs.size() >> 8 * i);
  prefixed.insert(prefixed.end(), gs.begin(), gs.end());
  CHECK(again.load(prefixed, &wrong));
  r.set("prices", 50), again.set("prices", 50);
  changed = r.bundle(&wrong);
  std::vector<uint8_t> p = again.bundle(&wrong);
  CHECK(p.size() == changed.size() + 4 && std::equal(changed.begin(), changed.end(), p.begin() + 4));
  CHECK((p[0] | p[1] << 8 | p[2] << 16) == (int)changed.size());
  std::string name = rules_name("gamesettings_c16233.cxb", changed);
  CHECK(name.size() == 33 && name.find("gamesettings_c16233_r") == 0 && name.substr(29) == ".cxb" && name != rules_name("gamesettings_c16233.cxb", gs));
  // Without readable settings only the server's own rules are left
  gs.resize(gs.size() / 2);
  CHECK(!r.load(gs, &wrong) && !wrong.empty() && r.all().size() == 7 && r.find("xp") && r.value("fill.wait") == 25 && r.bundle(&wrong).empty());
}

static void test_ability_rules() {
  using namespace acr::bots;
  const AbilityInfo* smoke = ability_info(kAbilitySmoke, 1);
  const AbilityInfo was = *smoke;
  ability_rule(kAbilitySmoke, 1, 10, 5.5f, -1);
  CHECK(smoke->cooldown == 10 && smoke->seconds == 5.5f && smoke->strength == was.strength && smoke->cloud_ms == was.cloud_ms + 2000 && smoke->on_ms == was.on_ms);
  ability_rule(kAbilitySmoke, 1, -1, -1, -1);
  CHECK(smoke->cooldown == was.cooldown && smoke->seconds == was.seconds && smoke->cloud_ms == was.cloud_ms);
  CHECK(ability_info(kAbilitySmoke, 0)->cooldown == 60);
}

static void test_body_speeds() {
  using namespace acr::bots;
  auto near = [](float a, float b) { return std::fabs(a - b) < 0.05f; };
  // Hit by knives (2.8 s): stands for 2 s, limps at up to 1.5 m/s, free after 4.8 s.
  CHECK(knifed_speed(0, 2800) == 0 && knifed_speed(1999, 2800) == 0);
  CHECK(near(knifed_speed(2400, 2800), 0.6f) && near(knifed_speed(3000, 2800), 1.2f) && near(knifed_speed(4700, 2800), 1.5f));
  CHECK(knifed_speed(4800, 2800) == 100);
  // Up to a run in a second, to a halt in less; never past what is wanted.
  float v = 0;
  for (int i = 0; i < 5; i++) v = change_speed(v, 5.1f, 0.1f);
  CHECK(near(v, 2.5f));
  for (int i = 0; i < 6; i++) v = change_speed(v, 5.1f, 0.1f);
  CHECK(near(v, 5.1f));
  int steps = 0;
  while (v > 0 && steps < 50) v = change_speed(v, 0, 0.1f), steps++;
  CHECK(steps >= 7 && steps <= 11);
  // A stun ends 0.8 m short of the victim's place, after having been in it.
  HitMotion m = hit_motion(true, false);
  CHECK(hit_offset(m, 2, 0) == 0 && near(hit_offset(m, 2, 300), 1) && near(hit_offset(m, 2, 800), 2) && near(hit_offset(m, 2, 1600), 1.2f));
  CHECK(hit_offset(HitMotion{}, 2, 1000) == 0);
}

static void test_targets() {
  using namespace acr::bots;
  // Manhunt: four bots, each with a contract on the same real player and three bots.
  for (uint32_t seed = 1; seed < 200; seed++) {
    uint32_t target[4] = {}, rnd = seed;
    uint64_t until[4] = {};
    std::set<uint32_t> had[4];
    auto look = [&](int b, uint64_t now) {
      std::vector<TargetView> all(4);
      for (uint32_t i = 0; i < 4; i++) {
        all[i].player = i + 1, all[i].metres = 30.0f + 10.0f * float((i * 7 + uint32_t(b) * 3 + seed) % 5), all[i].real = i == 0;
        for (int o = 0; o < 4; o++) all[i].hunters += o != b && target[o] == i + 1;
      }
      target[b] = choose_target(all, target[b], false, now, &until[b], &rnd);
      had[b].insert(target[b]);
    };
    int changes = 0, bare = 0;
    for (uint64_t now = 1000; now < 600000; now += 1000) {
      for (int b = 0; b < 4; b++) {
        uint32_t before = target[b];
        look(b, now);
        changes += target[b] != before;
      }
      int on_player = 0, most = 0;
      for (uint32_t p = 1; p <= 4; p++) {
        int n = int(std::count(target, target + 4, p));
        if (p == 1) on_player = n;
        most = std::max(most, n);
      }
      CHECK(most <= 2);
      bare = on_player ? 0 : bare + 1;
      CHECK(bare <= 1);  // when its pursuer changes, another one takes over within a second
    }
    CHECK(changes < 80);  // each stays with a target for a while
    for (auto& h : had) CHECK(h.size() >= 2);
  }
  uint64_t until = 0;
  uint32_t rnd = 5;
  CHECK(choose_target({}, 7, false, 1, &until, &rnd) == 0);
  std::vector<TargetView> two(2);
  two[0].player = 1, two[1].player = 2, two[0].metres = 5, two[1].metres = 40, two[1].real = true;
  CHECK(choose_target({two[0]}, 2, false, 1, &until, &rnd) == 1);
  until = 50000;
  CHECK(choose_target(two, 1, false, 1000, &until, &rnd) == 1);  // nearly there
  two[0].down = true;
  CHECK(choose_target(two, 1, false, 1000, &until, &rnd) == 2);
  // A recorded list during a chase: that entry carries four more bytes.
  std::vector<uint8_t> list = acr::bots::unhex("01000188ed7c9f40020a00c0050102c005"), bits(3 + list.size());
  auto put = [&](size_t at, uint8_t v) {
    for (int i = 0; i < 8; i++)
      if (v >> (7 - i) & 1) bits[(at + i) / 8] |= uint8_t(0x80 >> ((at + i) % 8));
  };
  bits[0] = 0xc0, put(2, uint8_t(list.size()));
  for (size_t i = 0; i < list.size(); i++) put(18 + 8 * i, list[i]);
  auto chase = read_contracts(bits);
  CHECK(chase.limited.size() == 1 && chase.limited[0].seconds > 4.9f && chase.limited[0].seconds < 5);
  CHECK(chase.ok && !chase.guessed && chase.list.size() == 1 && chase.list[0].first == 0x05c0000a && chase.list[0].second == 0x05c00201);
}

static void test_ground_finish() {
  using namespace acr::bots;
  auto H = [](const char* h) { return acr::bots::unhex(h); };
  // A recorded finish of a body.
  auto want = H("0101c0052b007f1220440000000000000000068008001010000000003a049c3aa501c5036a3abe01ff7b1c000000000100");
  float at;
  std::memcpy(&at, &want[6], 4);
  auto got = finish_args(0x05c00101, at, {10.82f, 149.88f, 4.21f}, {9.65f, 149.54f, 4.46f}, 123, 28);
  for (size_t i : {30, 31, 36, 37}) want[i] = got[i];  // the two y, rounded differently here
  want[41] = got[41], want[42] = got[42];             // not of length 1 there
  CHECK(got == want && !is_stun(got));
  // A recorded kill from the front, and where the victim's body lay 3 s later: 14.53, 216.16.
  Body b = body_after(H("0104c0052bee5d1744"));
  CHECK(b.at.x == 0);  // cut short
  b = body_after(H("0104c0052b00ee5d1744000000000000000000000705149000000000ad044f54b2011b055454b801ff82ff000000000100"));
  CHECK(std::hypot(b.at.x - 14.53f, b.at.y - 216.16f) < 0.4f && b.fx < -0.9f);
}

static void test_abilities() {
  using namespace acr::bots;
  const uint32_t user = 0x05c00101, victim = 0x05c00001, user2 = 0x05c00201;
  AbilityUse knives;
  knives.target = victim;
  auto H = [](const char* h) { return acr::bots::unhex(h); };
  CHECK(ability_args(kAbilitySmoke, true, user) == H("0000b58177460080e00280"));
  CHECK(ability_args(kAbilitySmoke, false, user) == H("0000358177460080e00280"));
  CHECK(ability_args(kAbilityFirecrackers, true, user) == H("0000ad0177460080e00280"));
  CHECK(ability_args(kAbilityKnives, true, user, knives) == H("14000101c0050100c005333333400000a04200000040b80177460080e00280"));
  CHECK(ability_args(kStreakTracker, true, 0x05c0010a) == H("0000fef514460500e00280"));
  CHECK(ability_args(kStreakCooldowns, false, user) == H("0000208820e40080e00280"));
  {
    Streaks s;
    s.loss = kStreakLuckyShot, s.kills = kStreakFiveKills;
    using P = std::vector<std::pair<uint32_t, bool>>;
    for (int i = 0; i < 4; i++) CHECK(s.count(i & 1 ? Streaks::Fail : Streaks::Death).empty());
    CHECK(s.count(Streaks::Stun).empty());  // no kill: the failures still count
    CHECK((s.count(Streaks::Fail) == P{{kStreakLuckyShot, true}}));
    CHECK(s.count(Streaks::Death).empty());
    CHECK((s.count(Streaks::Kill) == P{{kStreakLuckyShot, false}}));
    CHECK(s.count(Streaks::Stun).empty() && s.count(Streaks::Kill).empty());
    CHECK((s.count(Streaks::Kill) == P{{kStreakFiveKills, true}}));
    CHECK((s.count(Streaks::Kill) == P{{kStreakFiveKills, false}}));
    Streaks none = pick_streaks(5, 3);
    for (int i = 0; i < 9; i++) CHECK(none.count(Streaks::Kill).empty() && none.count(Streaks::Fail).empty());
    for (uint32_t i = 0; i < 9; i++) CHECK(pick_streaks(7, i).loss == kStreakTracker && !pick_streaks(7, i).kills);
  }
  CHECK(ability_args(kAbilityPoison, true, user) == H("04000000d040b08177460080e00280"));
  {
    // The same poison: the hit, 6.5 s before the victim drops. The recorded one also names the third player.
    float at;
    std::memcpy(&at, H("fec41544").data(), 4);
    auto hit = hit_args(user2, at, {53.84f, 112.44f, 1.76f}, {54.54f, 111.87f, 1.76f}, 105, 70, false, false, 6.5f);
    auto want = H("0102c0052b00fec4154400000000fe641744260000901090000000000815ec2b00004e15b32b0000ff6946000000000100");
    want[32] = hit[32], want[38] = hit[38];  // height
    want[41] = hit[41], want[42] = hit[42];  // the way it faced, not of length 1 there
    CHECK(hit == want && hit_delay(hit) == 6.5f && !is_stun(hit) && hit_delay(hit_args(1, 9, {}, {1, 0, 0}, 1, 0, false)) == 0);
  }
  CHECK(ability_args(kAbilityKnives, false, user) == H("0000380177460080e00280"));
  {
    // The hidden gun, as the host fired it on 2026-12-24: the aim, the hit, the shot, and putting it away.
    float at;
    std::memcpy(&at, H("7f6a8642").data(), 4);
    CHECK(gun_aim_state(0x05c00101) == H("0441070700011801" "0101c005"));
    CHECK(shot_args(user, at, {17.89f, 174.02f, 4.20f}, {28.51f, 172.79f, 4.20f}, 126, 11.4f) ==
          H("0101c0052b007f6a8642000000000000000025000100149000000000fd06" "fa43a401230b7f43a401ff7e0b000000000100"));
    float chest[3];
    std::memcpy(chest, H("8f72e44199c72c438652b740").data(), 12);
    CHECK(gun_shot_state(user, {chest[0], chest[1], chest[2]}) == H("04542707190003148f72e44199c72c438652b740000000000000060101c005"));
    CHECK(gun_lost_state() == H("045426010000"));
    CHECK(gun_away_state() == H("040901070300012200"));
    // Mute carries whom it hits, in the host's list as well.
    AbilityUse mute;
    mute.now_s = 100, mute.players = {user, victim};
    auto args = ability_args(kAbilityMute, true, user2, mute);
    CHECK(args.size() == 36 && std::vector<uint8_t>(args.begin(), args.begin() + 27) == H("19000000c03f0000c0400000c8429a99593f020101c0050100c005"));
    std::vector<uint8_t> entry = H("6702ee8c0102c005"), list{0, 0, 1};
    entry.insert(entry.end(), args.begin() + 2, args.begin() + 27);
    list[0] = uint8_t(entry.size() + 1);
    list.insert(list.end(), entry.begin(), entry.end());
    std::vector<uint8_t> bits{0xc0};  // two bits ahead of it all
    for (uint8_t b : list) bits.back() |= b >> 2, bits.push_back(uint8_t(b << 6));
    std::vector<ActiveAbility> on;
    CHECK(read_active_abilities(bits, &on) && on.size() == 1 && on[0].id == kAbilityMute && on[0].user == user2 && on[0].players == mute.players && on[0].seconds == 1.5f);
  }
  AbilityUse decoy;
  decoy.npc = 0x0600012e;
  CHECK(ability_args(kAbilityDecoy, true, user, decoy) == H("08000101c0052e010006aa0177460080e00280") && ability_args(kAbilityDecoy, false, user) == H("00002a0177460080e00280"));
  CHECK(decoy_args(kAbilityDecoy, user, 0x05c00001) == H("8080e002c04030015740000008104000202fc03fffffffd52203f000") &&
        decoy_args(kAbilityDecoy, user, 0x06000049) == H("8080e002d24000019740000008104000202fc03fffffffd52203f000"));
  decoy.npc = 0x06000c83;
  CHECK(ability_args(kAbilityBodyguard, true, user, decoy) == H("08000101c005830c0006b448ab848080e00280") && civilian_args(kAbilityBodyguard) == H("3f0000008080") &&
        decoy_args(kAbilityBodyguard, user, 0x05c00001) == H("8080e002c040300159800000081080000010400fc00000152203f000"));
  CHECK(ability_args(kAbilityCharge, true, user) == H("08000101c005cdcc4c3eb18177460080e00280") && ability_args(kAbilityCharge, false, user) == H("0000318177460080e00280"));
  CHECK(charge_state(0, 0) == H("042b071200011400000000000000000000000000000000") && ability_sound_args(kChargeSound, user) == H("08000101c005"));
  {
    auto kill = charge_args(0x05c00201, 559.0f, {-41.38f, 28.99f, 28.99f}, {-40.24f, 30.36f, 28.45f}, 1, 0, false);
    auto stun = charge_args(0x05c00001, 559.0f, {-41.38f, 28.99f, 28.99f}, {-40.24f, 30.36f, 28.45f}, 1, 0, true);
    CHECK(std::vector<uint8_t>(kill.begin() + 18, kill.begin() + 28) == H("00700180109200000000") && std::vector<uint8_t>(stun.begin() + 18, stun.begin() + 28) == H("01000002109a00000000"));
  }
  CHECK(knife_hit_args(user) == H("341351e733333340000000400101c005") && knife_slow_args(user) == H("341351e70101c005"));
  CHECK(knife_slow_args(0) == H("0000000000000000") && ability_sound_args(kKnifeSound, victim) == H("07000100c005"));
  auto smoke = H("010001c031c644cb404020203800b9b9898819b9898800000808000000000cccc4c7fa93c0");
  auto fire = H("010001c069857ecac00020203800a000080820001408000010080000100800000000000000");
  Cloud c;
  CHECK(read_cloud(smoke, &c) && c.kind == kSmokeCloud && c.user == user && std::fabs(c.radius - 3.2f) < 0.001f);
  auto missed = smoke;  // thrown with nobody in range: kind 0
  missed[4] &= 0xdf;
  CHECK(missed != smoke && read_cloud(missed, &c) && c.kind == kSmokeCloud && c.user == user);
  CHECK(std::fabs(c.seconds - 3) < 0.001f && std::fabs(c.delay - 0.65f) < 0.001f && std::fabs(c.at.z - 1.28f) < 0.02f);
  CHECK(c.thrown_ms == 171732 % 65536);  // thrown 171.732 s into the session
  CHECK(cloud_data(make_cloud(kAbilitySmoke, c.at, user, 0, 171.732f)) == smoke);
  CHECK(read_cloud(fire, &c) && c.kind == kFirecrackerCloud && c.radius == 12 && c.inner == 5);
  CHECK(cloud_data(make_cloud(kAbilityFirecrackers, c.at, user, 0, 517.6f)) == fire);
  CHECK(!read_cloud(H("010001c031"), &c) && !read_cloud({}, &c));
  CHECK(throw_state(kAbilitySmoke, 0, 0, 0, 0) == H("042607070001180000000000"));
  CHECK(throw_state(kAbilityFirecrackers, 0, 0, 0, 0) == H("042707070001180000000000"));
  float dir[3];
  auto raw = H("0060023f0014b13d0000c033");
  std::memcpy(dir, raw.data(), 12);
  CHECK(throw_state(kAbilityKnives, victim, dir[0], dir[1], dir[2]) ==
        H("042c0718000224010100c005140060023f0014b13d0000c03300000000"));
  CHECK(smoke_victim_state() == H("04510723000426679df4bc0000000024000000000014000000000000000000000000000000000001"));
  auto stun = H("86795c0b10c9f14f10138000000040700140");
  float when, left;
  auto t = H("e5702c43"), l = H("27c53c40");
  std::memcpy(&when, t.data(), 4), std::memcpy(&left, l.data(), 4);
  CHECK(smoke_stun_update(when, left, user) == stun);
  // Disguise, tripwire bomb, Closure and Morph.
  CHECK(ability_args(kAbilityDisguise, true, user2) == H("0000aa8177460081600280"));
  CHECK(ability_args(kAbilityMorph, true, user2) == H("0000af0177460081600280"));
  auto grab = H("0101c0052b00d3bd8e43000000000000000016210900109000000000c413852c0003b213112d3d03ff8201000000000100");
  float grab_s;
  grab[41]--;  // the game rounds the facing down
  std::memcpy(&grab_s, &grab[6], 4);
  CHECK(grab_args(0x05c00101, grab_s, {50.60f, 113.97f, 7.68f}, {50.42f, 115.37f, 8.29f}, -126 / 127.0f, 1 / 127.0f) == grab);
  CHECK(post_respawn_args(-0.39f, 1.7069f * 100, 4.20f, -0.44f, -0.89f, 371643, true).back() == 0x80);
  CHECK(ability_args(kAbilityTripwire, false, user2) == H("00003f834d448081600280"));
  CHECK(ability_sound_args(kClosureSound, user2) == H("0e000102c005"));
  CHECK(disguise_update(0x35, true) == H("8935ff038180") && disguise_update(0x41, false) == H("8941ff048180"));
  auto trap = H("010001c0ac8eda48800020205800a00000080000040800000408000000000000140819e600");
  CHECK(read_cloud(trap, &c) && c.kind == kTripwireCloud && c.radius == 2 && c.inner == 2.5f && c.seconds == 2.5f && c.delay == 5);
  CHECK(cloud_data(make_cloud(kAbilityTripwire, c.at, user2, 0, float(c.thrown_ms) / 1000)) == trap);
  auto trapped = H("8677e7ce11346d86d0190000000040b00140");
  {
    // Its two times, from bit 10 on.
    auto word = [&](size_t bit) {
      uint8_t b[4];
      for (size_t i = 0; i < 4; i++) b[i] = uint8_t(trapped[bit / 8 + i] << bit % 8 | trapped[bit / 8 + i + 1] >> (8 - bit % 8));
      float f;
      std::memcpy(&f, b, 4);
      return f;
    };
    when = word(10), left = word(42);
  }
  CHECK(std::fabs(left - 2.433f) < 0.001f && smoke_stun_update(when, left, user2, kTripwireCloud) == trapped);
  AbilityUse shut;
  shut.breakers = {0xd1a189c4, 0xd1a18a05, 0xc4c42c09};
  auto when_shut = H("134b5d44");
  std::memcpy(&shut.now_s, when_shut.data(), 4);
  CHECK(ability_args(kAbilityClosure, true, user2, shut) == H("15000000a040134b5d4403c489a1d1058aa1d1092cc4c4be834d448081600280"));
  CHECK(ability_args(kAbilityClosure, false, user2, shut) == H("00003e834d448081600280"));
  std::vector<ActiveAbility> on;
  CHECK(read_active_abilities(H("cd800113c0bba3028030016bcf01a20040b0015dc1a6a24040b0015f41a6a24040b0014000281004d2d75100f12268744162a874424b313100"), &on));
  CHECK(on.size() == 4 && on[3].id == kAbilityClosure && on[3].user == user2 && on[3].breakers == shut.breakers);
  CHECK(read_active_abilities(H("c84000d3c0bba30280300153c0bba30040b0015500bba30040b0014040b0017682800180"), &on));
  CHECK(on.size() == 3 && on[2].id == kAbilityDecoy && on[2].user == user2);
  CHECK(read_active_abilities(H("c8400113c0bba3028030015e41a6a24040b00153c0bba30040b0015540bba30040b00140"), &on));
  CHECK(on.size() == 4 && on[3].id == kAbilityDisguise && on[3].user == user2 && on[0].user == 0x05c0000a);
  CHECK(!read_active_abilities(H("c8400113c0bba302803001"), &on) && on.empty() && !read_active_abilities({}, &on));
  // Team lobby.
  std::vector<Team> teams;
  CHECK(read_teams(H("89170002000100c00503010100c005010101c00503010101c00500"), teams));
  CHECK(teams.size() == 2 && teams[0].id == 0 && teams[1].id == 1 && teams[1].players == std::vector<uint32_t>{user});
  CHECK(smaller_team(teams, victim) == 1 && smaller_team(teams, user) == 0);
  teams[1].players.push_back(user2);
  CHECK(smaller_team(teams, victim) == 0 && smaller_team({teams[0]}, victim) == 1);
  CHECK(!read_teams(H("888900023f0f0000000000000000"), teams));
  CHECK(read_game_phase(H("900c")) == 3 && read_game_phase(H("9014")) == 5 && read_game_phase(H("c08000002c08")) == 2);
  CHECK(read_game_phase(H("c34000400040008040300140407001" "6c14")) == 5 && !read_game_phase(H("c080000000")) && !read_game_phase(H("b01b00d4a50140000000002c04")));
  CHECK(read_round_start(H("9c0000000000000002c0b800000000")) == 0 && read_round_start(H("9eb520400000000002c080")) == 1067181);
  CHECK(read_round_start(H("9f0000000000000002c080")) == 0xc0 && read_round_start(H("9014")) == -1);
  CHECK(read_contracts(H("c34000400040008040b0014280300140")).list[0].first == 0x05c00201);  // a game's second match
  auto eight = read_contracts(H("d240034000400000800000c00100800100400100c00140400140800140c001418000018001018001c180020280300140413001404170014041f0014041b00140423001404270014042b00140"));
  CHECK(eight.ok && !eight.guessed && eight.list.size() == 13 && eight.list[12] == std::make_pair(0x05c00a01u, 0x05c00901u));
  // Sets: only what the level has unlocked, crafting from 30 on, and never far above the real players.
  for (int level = 1; level <= 50; level++)
    for (uint32_t seed = 0; seed < 12; seed++)
      for (uint32_t id : pick_loadout(level, seed, {})->abilities) CHECK(!id || ability_info(id)->level <= level);
  CHECK(!pick_loadout(4, 0, {})->abilities[0] && pick_loadout(7, 3, {})->abilities[0] == kAbilityDisguise && pick_loadout(9, 3, {})->abilities[1]);
  int suited[3] = {0, 0, 0};
  for (uint32_t kind = 1; kind <= 2; kind++)
    for (uint32_t seed = 0; seed < 400; seed++) suited[kind] += (pick_loadout(50, seed, {}, kind)->suits & kind) != 0;
  CHECK(suited[1] > 320 && suited[1] < 400 && suited[2] > 320 && suited[2] < 400);
  CHECK(mode_kind(4) == 1 && mode_kind(12) == 2 && mode_kind(0) == 0);
  std::vector<const Loadout*> taken;
  for (int i = 0; i < 3; i++) taken.push_back(pick_loadout(50, uint32_t(i), taken));
  CHECK(taken[0] != taken[1] && taken[1] != taken[2] && taken[0] != taken[2] && taken[0]->abilities[1]);
  CHECK(find_loadout("escape") && find_loadout("ESCAPE ARTIST") == find_loadout("e") && !find_loadout("escapes") && !find_loadout(""));
  CHECK(craft_level(29) == 0 && craft_level(30) == 1 && craft_level(50) == 2);
  CHECK(playing_level(50, 10) == 20 && playing_level(12, 50) == 12 && playing_level(40, 0) == 40);
}

static void test_gate_between() {
  using namespace acr::bots;
  std::vector<NavShut> gate{{10, 0, 0, 1}};
  float a[3] = {9, 0, 0}, b[3] = {10.9f, 0.3f, 0}, c[3] = {9.7f, 0.2f, 0}, up[3] = {10.9f, 0, 6}, low[3] = {9, 0, 6};
  CHECK(nav_gate_between(gate, a, b) && nav_gate_between(gate, b, a));  // one on each side
  CHECK(!nav_gate_between(gate, a, c));                                // both on this side, one with its back to it
  CHECK(!nav_gate_between(gate, low, up) && !nav_gate_between({}, a, b));
  // A railing 3 m wide and what a bot killed a player through, 1.3 m from the place the map gives for the breaker.
  NavShut s{-17.54f, 97.75f, 4.2f, 1, {-16.04f, 97.74f, -19.04f, 97.74f}, 3.6f};
  std::vector<NavShut> rail{s};
  float bot[3] = {-18.3f, 97.95f, 4.24f}, prey[3] = {-18.29f, 97.08f, 4.24f}, same[3] = {-16.5f, 98.1f, 4.2f};
  float roof[3] = {-18.3f, 98.5f, 12}, past[3] = {-20.3f, 97.08f, 4.2f}, round[3] = {-20.3f, 98.2f, 4.2f};
  CHECK(nav_gate_between(rail, bot, prey) && nav_gate_between(rail, prey, bot) && nav_shut(&rail, bot, prey));
  CHECK(!nav_gate_between(rail, bot, same) && !nav_shut(&rail, bot, same) && !nav_shut(&rail, past, round));
  CHECK(!nav_shut(&rail, roof, prey));
}

static void test_matchmaker() {
  using Do = acr::Matchmaker::Do;
  std::string wrong;
  acr::MatchmakingSettings set;
  CHECK(acr::set_matchmaking("on wait=25 failed=1", &set, &wrong) && set.on && set.wait_s == 25 && set.failed == 1);
  CHECK(acr::matchmaking_text(set) == "on wait=25 failed=1 free=0 come_go=on");
  CHECK(!acr::set_matchmaking("free=9", &set, &wrong) && set.free_spots == 0);
  CHECK(!acr::set_matchmaking("wait=", &set, &wrong) && !acr::set_matchmaking("maybe", &set, &wrong));
  CHECK(acr::set_matchmaking("", &set, &wrong));

  // Alone, the game closes its match after 18 s and opens the next one. 25 s into the wait bots fill the second one.
  acr::Matchmaker mm(7);
  mm.settings.on = true;
  acr::PublicMatch m;
  m.host = 100, m.humans = {100};
  uint64_t t = 1000000, start = t, first = 0;
  int bots = 0;
  for (; t < start + 60000; t += 200) {
    m.id = bots || t >= start + 18400 ? 2 : 1;
    m.bots = bots;
    std::vector<acr::PublicMatch> all;
    if (m.id == 2 || t < start + 18000) all.push_back(m);
    auto o = mm.step(t, all, bots ? 2 : 0);
    CHECK(o.what == Do::Nothing || (o.what == Do::Join && o.match == 2));
    if (o.what == Do::Join) bots++, first = first ? first : t;
  }
  CHECK(first >= start + 25000 && first < start + 26000);
  CHECK(bots == 7);  // full

  // A player finds it: one bot goes at once, and nobody takes the place before they are in.
  mm.wants_in(t, 200, 2);
  mm.wants_in(t, 200, 2);  // asks again: still one place
  m.bots = bots;
  CHECK(mm.step(t, {m}, 2).what == Do::MakeRoom);
  m.bots = --bots;
  for (int i = 0; i < 50; i++) CHECK(mm.step(t += 200, {m}, 2).what == Do::Nothing);
  m.humans.insert(200);
  CHECK(mm.step(t += 200, {m}, 2).what == Do::Nothing);

  // They leave twice: not offered this match again before it goes on to its next one.
  CHECK(!mm.avoids(t, 200, 2));
  for (int i = 0; i < 2; i++) {
    m.humans.insert(200), m.bots = 6;
    mm.step(t += 200, {m}, 2);
    m.humans.erase(200), m.bots = 7;
    mm.step(t += 200, {m}, 2);
    CHECK(mm.avoids(t, 200, 2) == (i == 1));
  }
  mm.moved(2, 3);
  CHECK(mm.avoids(t, 200, 3) && !mm.avoids(t, 300, 3));
  m.id = 3, m.round = 1;
  mm.step(t += 200, {m}, 3);
  CHECK(!mm.avoids(t, 200, 3));

  // Now and then a bot goes, and another one comes a while later.
  int gone = 0, came = 0;
  uint64_t out_at = 0;  // a bot is counted for a moment longer: it gives back what the host lent it first
  for (uint64_t end = t + 30 * 60000; t < end; t += 200) {
    auto o = mm.step(t, {m}, 3);
    if (out_at && t == out_at + 400) m.bots--;
    if (o.what == Do::Leave) gone++, out_at = t;
    if (o.what == Do::Join) {
      CHECK(!out_at || t - out_at >= 12000);
      came++, m.bots++;
    }
    CHECK(m.bots >= 6 && m.bots <= 7);
  }
  CHECK(gone >= 3 && gone <= 10 && gone - came <= 1);

  // Two places stay free, and with `failed` the wait alone isn't enough.
  acr::Matchmaker two(3);
  two.settings.on = true, two.settings.free_spots = 2, two.settings.wait_s = 0, two.settings.failed = 2, two.settings.come_go = false;
  acr::PublicMatch n;
  n.host = 100, n.humans = {100};
  for (int match = 1; match <= 3; match++) {
    n.id = uint32_t(match);
    for (int i = 0; i < 300; i++) {
      if (two.step(t += 100, {n}, n.bots ? 3 : 0).what == Do::Join) n.bots++;
      if (match < 3) CHECK(n.bots == 0);
    }
    if (match < 3) two.step(t += 100, {}, 0);
  }
  CHECK(n.bots == 5);
}

static void test_writer() {
  FILE* f = std::tmpfile();
  std::string all;
  {
    acr::Writer w(f, false);
    for (int i = 0; i < 5000; i++) {
      std::string line = std::to_string(i) + " packet\n";
      w.write(line), all += line;
      if (i == 2500) {
        w.flush();
        CHECK(size_t(std::ftell(f)) == all.size());
      }
    }
  }
  CHECK(size_t(std::ftell(f)) == all.size());
  std::string got(all.size(), 0);
  std::rewind(f);
  CHECK(std::fread(got.data(), 1, got.size(), f) == all.size() && got == all);
  std::fclose(f);
}

int main() {
  test_writer();
  test_gate_between();
  test_ground_finish();
  test_abilities();
  test_own_ports();
  test_rewards();
  test_body_speeds();
  test_targets();
  test_match_map();
  test_spots_and_skill();
  test_forge();
  test_matchmaker();
  test_levels();
  test_leap();
  test_lantern();
  test_pole();
  test_rope();
  test_learned();
  test_climbs();
  test_tidy_climb();
  test_rules();
  test_ability_rules();
  test_chase();
  test_crowd();
  test_friend_requests();
  test_internet_addresses();
  test_sha256();
  test_client_manifest();
  test_client_file_server();
  test_md5();
  test_checksum();
  test_payload_roundtrip();
  test_ticket_from_capture();
  test_rmc();
  test_stats();
  test_bot_peer();
  test_bot_move();
  if (g_fail) { std::printf("%d check(s) failed\n", g_fail); return 1; }
  std::printf("all tests passed\n");
  return 0;
}
