#pragma once
// The game settings bundle (gamesettings_c16233.cxb), which every game loads from the server, and the rules this
// server changes in it: ability cooldowns, match length and so on.
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace acr {

struct BundleEntry {
  std::string name;
  size_t record = 0;  // where the directory has it
  const uint8_t* data = nullptr;
  size_t size = 0;
};
// Empty when it isn't a bundle or is cut short. The entries point into gs.
std::vector<BundleEntry> read_bundle(const std::vector<uint8_t>& gs);
bool unpack_entry(const BundleEntry& e, std::string& xml);
std::string pack_entry(const std::string& xml);  // "" when the game couldn't load the result

// Every rule of src/services/rules.txt that these game settings have a place for, and what the server changed. Numbers
// are whole: 22.5 s with one decimal is 225.
class GameRules {
 public:
  struct Rule {
    std::string key, title;
    uint32_t id = 0;   // rule_id(key): what the menu calls it
    std::string unit;  // as in rules.txt, without the decimals
    int decimals = 0, min = 0, max = 0, standard = 0;
    double least = 0;
    std::vector<uint32_t> places;  // in values_; none = the server itself follows the rule (XP, credits)
    bool text(int v, std::string& out) const;  // 225 -> "22.5"; false when it isn't allowed
  };
  // False with a reason in `error` when gs can't be read; there are only the server's own rules then.
  bool load(const std::vector<uint8_t>& gs, std::string* error);

  const std::vector<Rule>& all() const { return rules_; }
  const Rule* find(const std::string& key) const;
  const Rule* find(uint32_t id) const;
  // What counts now, also through a rule for everything ("cooldowns" for "ability.poison.cooldown").
  int value(const Rule& r) const;
  int value(const std::string& key) const;  // -1 = no such rule
  bool allows(const Rule& r, int v) const { return v == r.standard || (v >= r.min && v <= r.max); }
  static bool read(const Rule& r, const std::string& text, int& v);  // "22.5" -> 225

  void own_standard(const std::string& key, int v);  // of a rule the server itself follows: what the ini says
  void set(const Rule& r, int v);
  void set(const std::string& key, int v);
  void clear(const Rule& r);  // back to what it is without this rule
  void clear() { changed_.clear(), update(); }
  const std::map<std::string, int>& changed() const { return changed_; }

  // The settings with these rules in them; entries the rules leave alone keep their bytes. Empty with a reason in
  // `error` when they can't be packed.
  std::vector<uint8_t> bundle(std::string* error) const;
  // For the client. "rule <id> <value> <standard>" is for the menu. The rest is what the client writes into a running
  // game: "<group> <number> <name> <value> ...", such as "item 642 Delay 6.5 5 3.5" (an ability by its Index),
  // "mode 4 GBrick_Timer.GameDuration 600" and "params 4 Dist_kill_run 2.5" (a mode by its idGameMode),
  // "global 0 ShortRange 2", "bonus 11 Value 100" (by its Index), "xp 0 XP 0 2200 ..." and the like in the order of the
  // bundle, "price <of item 0> <of item 1> ..." (-1 = no such item).
  std::string text() const;

 private:
  struct Value {  // a number in the bundle
    size_t entry = 0, at = 0, size = 0;
    double standard = 0;
    bool whole = false, yes_no = false;
  };
  void index(size_t entry, const std::string& name, const std::string& xml);
  void add_rules();
  void add_rule(const std::string& line, const std::string& prefix, const std::string& object);
  std::vector<uint32_t> places(const std::string& path) const;
  void update();
  void tidy(std::vector<double>& v, std::vector<char> rank) const;

  std::vector<uint8_t> gs_;
  std::vector<Rule> rules_;
  std::map<std::string, size_t> by_key_;
  std::map<uint32_t, size_t> by_id_;
  std::map<std::string, std::vector<uint32_t>> paths_;  // item/642/Delay -> its numbers in values_
  std::map<std::string, int> bonus_index_;              // of the bonus with this id
  std::vector<Value> values_;
  std::vector<double> now_;
  std::map<std::string, int> changed_;
};
uint32_t rule_id(const std::string& key);
struct RuleMode {
  std::string key, engine;  // "wanted" in the rules' names, "wanted_2" in the bundle
  int id;
};
const std::vector<RuleMode>& rule_modes();
// Games keep each bundle under its name, so every set of rules needs its own.
std::string rules_name(const std::string& base, const std::vector<uint8_t>& gs);

}  // namespace acr
