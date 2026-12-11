#include "dist/client_manifest.h"
#include <algorithm>
#include <cctype>
#include <sstream>

namespace acr::dist {
namespace {
std::string trim(const std::string& s) {
  size_t a = s.find_first_not_of(" \t\r\n");
  if (a == std::string::npos) return "";
  size_t b = s.find_last_not_of(" \t\r\n");
  return s.substr(a, b - a + 1);
}
std::string lower(std::string s) {
  for (auto& c : s) c = (char)std::tolower((unsigned char)c);
  return s;
}
bool is_hex64(const std::string& s) {
  return s.size() == 64 && std::all_of(s.begin(), s.end(), [](char c) { return std::isxdigit((unsigned char)c); });
}
}  // namespace

bool is_safe_relative_path(const std::string& p) {
  if (p.empty() || p.size() > 200) return false;
  if (p[0] == '/' || p[0] == '\\') return false;
  if (p.find(':') != std::string::npos) return false;
  std::string seg;
  for (size_t i = 0; i <= p.size(); i++) {
    char c = i < p.size() ? p[i] : '/';
    if (c == '/' || c == '\\') {
      if (seg.empty() || seg == "." || seg == "..") return false;
      if (seg.back() == '.' || seg.back() == ' ') return false;  // Windows strips these silently
      seg.clear();
      continue;
    }
    if ((unsigned char)c < 0x20 || c == '<' || c == '>' || c == '"' || c == '|' || c == '?' || c == '*')
      return false;
    seg += c;
  }
  return true;
}

bool is_protected_game_path(const std::string& p) {
  std::string l = lower(p);
  auto ends = [&](const char* suf) {
    std::string s(suf);
    return l.size() >= s.size() && l.compare(l.size() - s.size(), s.size(), s) == 0;
  };
  return ends(".exe") || ends(".forge") || ends(".bik") || ends(".pck") || ends(".bnk");
}

std::string resolve_url(const std::string& base, const std::string& url) {
  std::string lu = lower(url);
  if (lu.rfind("http://", 0) == 0 || lu.rfind("https://", 0) == 0) return url;
  std::string dir = base;
  size_t q = dir.find_first_of("?#");
  if (q != std::string::npos) dir.resize(q);
  size_t scheme = dir.find("://");
  size_t slash = dir.rfind('/');
  if (slash == std::string::npos || (scheme != std::string::npos && slash < scheme + 3)) {
    dir += '/';
  } else {
    dir.resize(slash + 1);
  }
  std::string rel = url;
  while (!rel.empty() && rel[0] == '/') rel.erase(0, 1);
  return dir + rel;
}

bool Manifest::parse(const std::string& text, std::string& err) {
  *this = Manifest{};
  std::istringstream in(text);
  std::string line;
  int n = 0;
  while (std::getline(in, line)) {
    n++;
    size_t hash = line.find('#');
    if (hash != std::string::npos) line.resize(hash);
    line = trim(line);
    if (line.empty()) continue;
    size_t eq = line.find('=');
    if (eq == std::string::npos) { err = "line " + std::to_string(n) + ": expected key = value"; return false; }
    std::string key = lower(trim(line.substr(0, eq)));
    std::string val = trim(line.substr(eq + 1));
    if (key == "format") {
      format = std::atoi(val.c_str());
      if (format != 1) { err = "unsupported manifest format " + val; return false; }
    } else if (key == "name") {
      name = val;
    } else if (key == "server_host") {
      server_host = val;
    } else if (key == "acrmp_sha256") {
      if (!is_hex64(val)) { err = "line " + std::to_string(n) + ": bad acrmp_sha256"; return false; }
      acrmp_sha256.push_back(lower(val));
    } else if (key == "file" || key == "game_file") {
      std::istringstream f(val);
      ManifestFile mf;
      std::string size;
      f >> mf.path >> mf.sha256 >> size >> mf.url;
      mf.sha256 = lower(mf.sha256);
      mf.game_file = key == "game_file";
      if (!is_safe_relative_path(mf.path)) { err = "line " + std::to_string(n) + ": unsafe path '" + mf.path + "'"; return false; }
      if (!is_hex64(mf.sha256)) { err = "line " + std::to_string(n) + ": bad sha256"; return false; }
      if (size.empty() || !std::all_of(size.begin(), size.end(), [](char c) { return std::isdigit((unsigned char)c); })) {
        err = "line " + std::to_string(n) + ": bad size"; return false;
      }
      mf.size = std::stoull(size);
      if (!mf.game_file && is_protected_game_path(mf.path)) {
        err = "line " + std::to_string(n) + ": '" + mf.path + "' would replace a game file; list it as game_file";
        return false;
      }
      if (mf.game_file && mf.url.empty()) { err = "line " + std::to_string(n) + ": game_file needs a url"; return false; }
      for (auto& c : mf.path) if (c == '\\') c = '/';
      files.push_back(mf);
    }
    // Unknown keys are ignored so newer manifests still load in older launchers.
  }
  return true;
}

std::string Manifest::serialize() const {
  std::string s = "# acr-dedicated-server client manifest\nformat = 1\n";
  if (!name.empty()) s += "name = " + name + "\n";
  if (!server_host.empty()) s += "server_host = " + server_host + "\n";
  for (auto& h : acrmp_sha256) s += "acrmp_sha256 = " + h + "\n";
  for (auto& f : files) {
    s += (f.game_file ? "game_file = " : "file = ") + f.path + " " + f.sha256 + " " + std::to_string(f.size);
    if (!f.url.empty()) s += " " + f.url;
    s += "\n";
  }
  return s;
}

bool Manifest::accepts_acrmp(const std::string& sha) const {
  std::string l = lower(sha);
  return std::find(acrmp_sha256.begin(), acrmp_sha256.end(), l) != acrmp_sha256.end();
}

}  // namespace acr::dist
