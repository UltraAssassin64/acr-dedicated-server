#include "http/session_directory.h"
#include <cstdlib>
#include <sstream>
#include "core/log.h"

namespace acr {

namespace {

constexpr size_t kMaxSessions = 512;
constexpr size_t kMaxFields = 32;
constexpr auto kLifetime = std::chrono::seconds(60);

std::map<std::string, std::string> parse(const std::string& s, char sep, char eq) {
  std::map<std::string, std::string> out;
  std::istringstream in(s);
  for (std::string kv; std::getline(in, kv, sep);) {
    auto e = kv.find(eq);
    if (e != std::string::npos && e > 0) out[kv.substr(0, e)] = kv.substr(e + 1);
  }
  return out;
}

unsigned long number(const std::map<std::string, std::string>& f, const char* key) {
  auto it = f.find(key);
  return it == f.end() ? 0 : std::strtoul(it->second.c_str(), nullptr, 10);
}

}  // namespace

std::string SessionDirectory::line(const Session& s) {
  std::string out;
  for (const auto& [k, v] : s.fields) out += (out.empty() ? "" : "&") + k + "=" + v;
  return out + "\n";
}

void SessionDirectory::expire() {
  const auto now = Clock::now();
  for (auto it = sessions_.begin(); it != sessions_.end();) {
    if (now - it->second.seen > kLifetime) {
      LOGI("[xlive] session %s expired", it->first.c_str());
      it = sessions_.erase(it);
    } else {
      ++it;
    }
  }
}

bool SessionDirectory::handle(const std::string& path, const net::Endpoint& from, std::string& body) {
  static const std::string prefix = "/xlive/session/";
  const auto q = path.find('?');
  if (path.compare(0, prefix.size(), prefix) != 0 || q == std::string::npos) return false;
  const std::string verb = path.substr(prefix.size(), q - prefix.size());
  Fields f = parse(path.substr(q + 1), '&', '=');
  if (f.size() > kMaxFields) return false;
  expire();

  if (verb == "search") {
    const auto want = parse(f["ctx"], ',', ':');
    const unsigned long max = number(f, "max");
    unsigned long found = 0;
    for (const auto& [id, s] : sessions_) {
      if (found >= max) break;
      if (number(s.fields, "pub") <= number(s.fields, "filled")) continue;
      auto ctx = s.fields.find("ctx");
      const auto have = parse(ctx == s.fields.end() ? "" : ctx->second, ',', ':');
      bool match = true;
      for (const auto& [k, v] : want) {
        auto h = have.find(k);
        if (h != have.end() && h->second != v) match = false;
      }
      if (!match) continue;
      body += line(s);
      ++found;
    }
    LOGI("[xlive] %s searched (%s): %lu of %zu sessions", from.str().c_str(), f["ctx"].c_str(), found,
         sessions_.size());
    return true;
  }

  const std::string id = f["id"];
  if (id.size() != 16) return false;
  auto it = sessions_.find(id);
  if (verb == "create") {
    if (it != sessions_.end() || sessions_.size() >= kMaxSessions || f["info"].size() != 120) return false;
    LOGI("[xlive] %s hosts session %s", from.str().c_str(), id.c_str());
    sessions_[id] = {std::move(f), from.ip, Clock::now()};
    body = "ok";
    return true;
  }
  if (it == sessions_.end()) return false;
  if (verb == "get") {
    body = line(it->second);
    return true;
  }
  if (it->second.owner_ip != from.ip) return false;
  if (verb == "update") {
    for (auto& [k, v] : f) it->second.fields[k] = v;
    if (it->second.fields.size() > kMaxFields) {
      sessions_.erase(it);
      return false;
    }
    it->second.seen = Clock::now();
    body = "ok";
    return true;
  }
  if (verb == "delete") {
    LOGI("[xlive] %s closed session %s", from.str().c_str(), id.c_str());
    sessions_.erase(it);
    body = "ok";
    return true;
  }
  return false;
}

}  // namespace acr
