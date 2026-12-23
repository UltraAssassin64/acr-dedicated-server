// Unit tests with vectors taken from real client traffic. No framework: exit code != 0 on failure.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include "crypto/kerberos.h"
#include "crypto/md5.h"
#include "http/session_directory.h"
#include "prudp/packet.h"
#include "rmc/message.h"
#include "rmc/stream.h"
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

static void test_session_directory() {
  acr::SessionDirectory d;
  const acr::net::Endpoint host{0x7F000001, 1000}, other{0x7F000002, 1000};
  const std::string id = "ae00000000000001", base = "/xlive/session/";
  auto ask = [&](const std::string& what, const acr::net::Endpoint& from, std::string* out = nullptr) {
    std::string body;
    const bool ok = d.handle(base + what, from, body);
    if (out) *out = body;
    return ok;
  };
  std::string body;
  CHECK(!ask("create?id=short&info=00", host));
  CHECK(ask("create?id=" + id + "&info=" + std::string(120, '0') + "&pub=2&filled=1&ctx=1:5,2:7", host));
  CHECK(ask("search?max=20&ctx=2:7", other, &body) && body.find("id=" + id) != std::string::npos);
  CHECK(ask("search?max=20&ctx=2:8", other, &body) && body.empty());
  CHECK(!ask("update?id=" + id + "&filled=2", other));  // only the host may change it
  CHECK(ask("update?id=" + id + "&filled=2", host));
  CHECK(ask("search?max=20&ctx=2:7", other, &body) && body.empty());  // full
  CHECK(ask("get?id=" + id, other, &body) && body.find("filled=2") != std::string::npos);
  CHECK(!ask("delete?id=" + id, other));
  CHECK(ask("delete?id=" + id, host));
  CHECK(!ask("get?id=" + id, other));
}

int main() {
  test_session_directory();
  test_md5();
  test_checksum();
  test_payload_roundtrip();
  test_ticket_from_capture();
  test_rmc();
  test_stats();
  if (g_fail) { std::printf("%d check(s) failed\n", g_fail); return 1; }
  std::printf("all tests passed\n");
  return 0;
}
