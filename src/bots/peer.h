#pragma once
#include <cstdint>
#include <cstdio>
#include <functional>
#include <deque>
#include <map>
#include <optional>
#include <memory>
#include <set>
#include <string>
#include <vector>
#include "bots/abilities.h"
#include "bots/artifact.h"
#include "bots/chase.h"
#include "bots/chest.h"
#include "bots/breakers.h"
#include "bots/climbs.h"
#include "bots/crowd.h"
#include "bots/fight.h"
#include "bots/hiding.h"
#include "bots/skill.h"
#include "bots/link.h"
#include "bots/move.h"
#include "bots/nav.h"
#include "bots/navgraph.h"
#include "core/writer.h"
#include "net/socket.h"
#include "prudp/packet.h"

namespace acr::bots {

// A bot that joins a running match as its own Net-Z station, exactly like a second PC does
// (decoded from the two-PC peer capture, /re/peer-protocol.md). The host sees a normal remote
// player: own station, own NetSessionMember / NetChatter / NetPlayer / NetSoundReplicator.
//
// Transport: PRUDP v0 on the DO stream (vport 0x11), empty access key, NO payload encryption,
// payload = compression byte (0 raw / zlib) + data. DATA data = {u32 len, ObjDup message} + one
// checksum byte (same sum as the packet checksum, key "") over the length and the message.

// ---- helpers (exposed for unit tests) ----
std::vector<uint8_t> do_frame(const std::vector<uint8_t>& msg);           // u32 len + msg + checksum
std::vector<std::vector<uint8_t>> do_unframe(const std::vector<uint8_t>& data);
std::vector<uint8_t> do_bundle(const std::vector<std::vector<uint8_t>>& msgs);  // type 15
// Splits a datagram holding several PRUDP packets (each with HAS_SIZE) into packets.
std::vector<prudp::Packet> split_datagram(const uint8_t* d, size_t len, bool* all_ok = nullptr);
// Replaces the first bit-packed string (u16 LE length + chars, at any bit offset) equal to `from`
// with `to`, shifting the rest of the bit stream. Returns false if `from` is not found.
bool splice_bit_string(std::vector<uint8_t>& blob, const std::string& from, const std::string& to);
// The joiner's JOIN_REQUEST message (type 0), as the Deck sent it, for `pid`.
std::vector<uint8_t> join_request(uint32_t pid, uint32_t session_id = 0x1000, uint32_t version = 0x2FD3F198);
// Arguments of the character pick (C2S_Skin_WantToSelectSkin = RMC 102 on NetGameInfo).
uint32_t character_weapon(uint8_t skin);
std::vector<uint8_t> gamer_card(uint8_t skin);
const char* character_name(uint8_t skin);
std::vector<uint8_t> skin_pick_args(uint32_t player, uint8_t skin);
std::vector<uint8_t> unhex(const char* h);
// One character in use, from NetGameInfo's m_SkinUsed (dataset 2, member 2).
struct SkinUse {
  uint8_t skin = 0;
  std::vector<uint32_t> players;  // player handles
  uint8_t left = 0;               // how many more players may take it (0 = locked)
};
// Finds that list in an update or a create of NetGameInfo, at any bit offset. False = no list there.
bool read_skins_used(const std::vector<uint8_t>& blob, std::vector<SkinUse>& out);

// One team of a team mode. Before anybody picked, the list only has the host's.
struct Team {
  uint8_t id = 0;                 // 0 or 1
  std::vector<uint32_t> players;  // player handles
  uint32_t leader = 0;            // whose character the whole team wears
};
bool read_teams(const std::vector<uint8_t>& blob, std::vector<Team>& out);
// The game mode's id in the host's object about the match (class 32, ds2); 0 = this update doesn't say.
uint32_t read_match_mode(const std::vector<uint8_t>& ds2);
// The side a score message (RMC 87) is about: {u8 length, u8 0, u8 side, 3 x 0, u8 count, players, ..}. In Corruption
// side 0 = the corrupted.
bool read_side(const std::vector<uint8_t>& args, Team* out);
// The host's answer to a spawn request, as bits: 0, u32 the map's object to appear at (NavMap::spawn_place), then a count.
// 0 = it names none.
uint32_t read_spawn_point(const std::vector<uint8_t>& answer);
// Which one to pick: the smaller, and against the host's when both have as many.
uint8_t smaller_team(const std::vector<Team>& teams, uint32_t host_player);
// What the lobby or match is doing: 2 and 3 team select, 4 character select, 5 the match. 0 = this update of
// NetGameInfo doesn't say.
int read_game_phase(const std::vector<uint8_t>& ds2);
// When this round started, on the session clock in ms; 0 = the round is over, -1 = not in this update.
int64_t read_round_start(const std::vector<uint8_t>& ds2);
struct ContractList {
  bool ok = false;
  std::vector<std::pair<uint32_t, uint32_t>> list;  // hunter -> target
  // Those with a time limit, which are in `list` too. For a dead target it is the chance of a ground finish.
  struct Limited {
    uint32_t hunter, target;
    float seconds;
  };
  std::vector<Limited> limited;
  bool guessed = false;  // not the known layout; contracts picked out by pattern
  std::vector<std::pair<uint32_t, uint32_t>> vips;  // hunter -> civilian: a VIP in Escort, a mistake in Assassinate
  uint32_t prize = 0;    // the artifact everybody is after (Steal the Artifact)
};
ContractList read_contracts(const std::vector<uint8_t>& ds2);
std::vector<uint8_t> transition_args(float hit_time, uint16_t kind, uint16_t b, float now_s, const std::vector<uint8_t>& tail);
std::vector<uint8_t> escape_args(uint32_t chaser, uint32_t prey, uint8_t kind, uint8_t state, float now_s, uint8_t chasers);
// NetPlayer ds2 member 20, alone: corrupted, corrupted since a round's start, in the round, the time it was clean.
std::vector<uint8_t> infection_update(bool corrupted, bool first, bool ready, uint64_t from, uint64_t to);
std::vector<uint8_t> bit_field_update(uint8_t v);
int update_field(const std::vector<uint8_t>& ds2);  // which field of an object an update begins with
const char* game_message_name(uint16_t id);
bool is_stun(const std::vector<uint8_t>& wants_kill_args);
bool hit_counts(const std::vector<uint8_t>& verdict_args);
std::vector<uint8_t> post_respawn_args(float x, float y, float z, float fx, float fy, uint32_t time_ms, bool teleport = false);
// S2C_GettingRelevant args (RMC 25 on our player): the body is in the world at x, y, z.
std::vector<uint8_t> getting_relevant_args(float x, float y, float z, uint8_t next_transition = 0, float last_transition = -1);
std::vector<uint8_t> damage_kill_args(uint32_t killer, uint32_t victim);

struct PeerConfig {
  uint32_t pid = 0;
  std::string name;
  // Its profile, as other games show it: total XP, level 1..50, Templar card and emblem (stats board 9).
  uint32_t xp = 0;
  uint8_t level = 0;
  uint32_t look[5] = {};
  const Loadout* loadout = nullptr;  // its abilities in this match (null = none)
  int craft = 0;                     // how far they are crafted, 0..2
  net::Endpoint host;       // the host game's peer socket (port 3074)
  uint32_t session_id = 0x1000;       // the match's game session id: the host refuses any other
  uint32_t game_version = 0x2FD3F198;  // session attribute 100
  uint32_t local_ip = 0;    // address the host can reach us on (our URLs)
  uint8_t skin = 0;         // character id for the skin pick (0 = no pick)
  // Called right before the pick when others already hold cfg.skin: another free character for this
  // bot, given the locked ones (0 = none left).
  std::function<uint8_t(const std::vector<uint8_t>& locked)> other_skin;
  std::string log_path;     // peerlog-format traffic log (tools/peerlog_decode.py), empty = none
  // after spawning: 0 walk the host's trail, 20+ m away (default), 1 copy the host player's movement
  // (a body inside yours), 2 stand at the trail point farthest from the host, 3 old idle frame (no position)
  int pose = 0;
  std::function<uint32_t()> mode;  // the match's game mode (idGameMode), 0 = not known
  std::function<bool()> mode_forced;  // `bot mode`: no matter what the host says
  bool give_back_npcs = true;  // migrate objects the host hands us straight back
  uint32_t delay_ms = 0;
  // This bot's own difficulty and `bot attack`; unset = what holds for all bots.
  std::optional<Skill> skill;
  std::optional<bool> attack;
  int slot = 0;                // bot number in the match (spreads the bodies out)       // wait before joining (several bots join one after another)
};

// Puts the profile (pid, look, XP) and/or the level into a session member message; before the name is replaced.
bool fill_member(std::vector<uint8_t>& blob, const PeerConfig& c, bool profile, bool level);

class Peer {
 public:
  explicit Peer(PeerConfig c);
  ~Peer();
  bool start();                    // binds a UDP socket and sends the NAT probe
  intptr_t fd() const { return sock_.fd(); }
  void poll(uint64_t now_ms);      // receive + timers
  void leave();                    // DELETE our objects, DISCONNECT
  bool finished() const { return state_ == State::Gone; }
  bool leaving() const { return leave_at_ || state_ >= State::Leaving; }  // also while it gives back what the host lent it
  bool was_in_match() const { return spawned_; }
  int humans_in_team() const;      // real players on our side; -1 = no teams (yet)
  size_t team_size() const;
  bool leads_team() const;
  bool holds_something() const { return carrying() || (prize_.holder && prize_.holder == player_); }
  uint32_t matches() const { return matches_; }  // how many it has gone on to with its host
  bool stuck_for_good() const { return begun_again_ >= 3; }  // has begun again elsewhere so often within a few minutes
  void set_pose(int p) { cfg_.pose = p; }
  void set_own(const std::optional<Skill>& skill, const std::optional<bool>& attack) { cfg_.skill = skill, cfg_.attack = attack; }
  // Another ability set, from the next moment on in which it uses none.
  void set_loadout(const Loadout* set) { next_loadout_ = set; }
  const Loadout* loadout() const { return next_loadout_ ? next_loadout_ : cfg_.loadout; }
  Skill skill_now() const { return my_skill(); }
  bool attacks_now() const { return attacks(); }
  // Calls the bot to the host's player: runs there, or (now_here) appears 8-15 m away.
  void come(bool now_here);
  // Teleports to a spot on the ground within the `bot near` distance of the host (25 m when that is off), as soon as the
  // bot is free to: alive and not in the middle of a kill, a climb or the like. at: near that place instead, within 18 m.
  void bring(const float* at = nullptr);
  // All bots spawn and stroll within this many metres of the host (0 = anywhere).
  static void set_near(float m) { near_ = m; }
  static float near_host() { return near_; }
  // Bots kill their target and stun a pursuer they have noticed (off: they only walk up to it).
  static void set_attack(bool on) { attack_ = on; }
  static bool attack() { return attack_; }
  // For tests: every bot that may goes after a real player at once, with all it has.
  static void set_focus(bool on) { focus_ = on; }
  // Bots repeat the climbs they saw players do (learned), or also take the map's freerun links without the
  // right animations (on), or stay where they can walk (off).
  static void set_climb(const std::string& mode) { climb_ = mode == "on", learn_climbs_ = mode != "off"; }
  static void set_climb_dir(const std::string& dir) { climb_dir_ = dir; }  // where learned climbs are kept
  static void set_spot_dir(const std::string& dir) { spot_dir_ = dir; }    // where learned hiding spots are kept
  static void set_skill(const Skill& s) { skill_ = s; }
  static const Skill& skill() { return skill_; }
  static const char* climb() { return climb_ ? "on" : learn_climbs_ ? "learned" : "off"; }
  std::string status() const;
  // The host answered "not now" (0x80650002: its game blocks joins while it is busy, e.g. loading).
  bool refused_busy() const { return refused_code_ == 0x80650002; }
  const PeerConfig& config() const { return cfg_; }

 private:
  enum class State { Probe, Syn, Connect, Participants, Joining, Joined, Live, Leaving, Gone };
  struct Pending {
    std::vector<uint8_t> wire;
    uint64_t last = 0;
    int tries = 0;
  };

  // transport
  void send_packet(prudp::Packet& p);
  void send_raw(const std::vector<uint8_t>& wire);
  void send_reliable_data(const std::vector<uint8_t>& data);
  void send_unreliable_data(const std::vector<uint8_t>& data);
  void send_msg(const std::vector<uint8_t>& msg, bool reliable = true);
  void send_msgs(const std::vector<std::vector<uint8_t>>& msgs, bool reliable = true);
  void on_datagram(const uint8_t* d, size_t n);
  void on_packet(const prudp::Packet& p);
  void on_reliable_payload(const std::vector<uint8_t>& payload, uint8_t frag);
  void ack(const prudp::Packet& p, const std::vector<uint8_t>& payload = {});
  void log_line(char dir, const uint8_t* d, size_t n, const net::Endpoint* who = nullptr);  // null = the host
  void keep_log();

  // Net-Z
  void on_data(const std::vector<uint8_t>& data);
  void on_message(const std::vector<uint8_t>& m, std::vector<std::vector<uint8_t>>& out);
  std::vector<uint8_t> station_ds1(uint8_t version) const;
  std::vector<uint8_t> rmc_call(uint32_t flags, uint32_t target, uint16_t method, const std::vector<uint8_t>& args);
  std::vector<uint8_t> update(uint32_t obj, uint8_t ds, const std::vector<uint8_t>& data) const;
  std::vector<uint8_t> create(uint32_t obj, const std::vector<uint8_t>& data) const;
  uint32_t id_for(uint32_t cls);
  void create_objects_a();
  void create_objects_b();
  void create_objects_c();
  void timers(uint64_t now);
  void give_back(uint64_t now);
  std::string url1() const;
  std::string url2() const;

  PeerConfig cfg_;
  net::UdpSocket sock_;
  std::unique_ptr<Writer> log_;
  uint64_t now_ = 0, t0_ = 0, state_at_ = 0;
  State state_ = State::Probe;

  uint32_t my_sig_ = 0, host_sig_ = 0;
  uint8_t my_session_ = 0;
  uint16_t rel_out_ = 1, unrel_out_ = 0, ping_out_ = 1;
  uint16_t rel_in_ = 1;  // next reliable seq expected from the host
  std::map<uint16_t, prudp::Packet> rel_buf_;
  std::map<uint16_t, Pending> pending_;
  std::vector<uint8_t> frag_acc_;
  uint32_t nonce_ = 0;
  int probe_tries_ = 0, syn_tries_ = 0;
  uint64_t last_probe_ = 0, last_ping_ = 0, last_rx_ = 0;

  uint32_t my_station_ = 0, host_station_ = 0;
  uint16_t call_id_ = 1;
  uint32_t session_clock_ = 0, game_info_ = 0;
  std::map<uint16_t, uint32_t> idgen_calls_;   // call id -> generator handle
  std::map<uint32_t, uint32_t> id_start_;      // class id -> first id granted
  int idgen_asked_ = 0, idgen_answered_ = 0;
  // Objects changing hands: MIGRATION {call, from, obj, to, u8 count, u32 1, u32 to}, where the count goes up
  // by one each time the object changes hands. The new owner echoes it, the old one sends it again and
  // gets a second echo. A count that is out of date is ignored.
  struct Handover {
    uint16_t call = 0;
    uint8_t count = 0;
    uint64_t due = 0;  // when to give it back; 0 = already did, or it stays with us
    uint64_t since = 0, step = 0;  // got it then; its next place is due then
    bool ours = false;
  };
  std::map<uint16_t, std::vector<uint8_t>> my_migrations_;  // the ones we started, until their first echo
  void walk_crowd(uint64_t now);
  uint64_t leave_at_ = 0;
  std::map<uint32_t, Handover> handed_;                     // objects the host gave us
  std::map<uint32_t, std::deque<uint64_t>> others_moves_;   // object -> last handovers between others (from, call)
  uint32_t nsm_ = 0, chatter_ = 0, player_ = 0, sound_ = 0;
  uint32_t ability_mgr_ = 30u << 22 | 1;  // the host's, who is told of every ability; a new one each match
  int phase_ = 0;              // object creation steps done
  uint64_t phase_at_ = 0;
  int clock_sent_ = 0;
  uint64_t last_clock_ = 0, last_ds1_ = 0;
  bool skin_sent_ = false;
  // lobby and team modes
  int game_phase_ = 0;          // 0 = the host hasn't said
  uint64_t game_phase_at_ = 0;
  bool team_mode_ = false;
  std::vector<Team> teams_;
  uint64_t team_at_ = 0;        // when we asked for one
  uint8_t team_pick_ = 0;
  uint64_t team_in_ = 0;        // when the host put us in one
  bool ready1_sent_ = false, ready4_sent_ = false;
  bool host_spawned_ = false;
  bool break_ = false;          // between two rounds
  uint64_t round_at_ = 0;       // when to ask for this round's spawn point
  int round_step_ = 0;
  bool humans_choosing(uint64_t now) const;
  bool lobby() const { return game_phase_ >= 2 && game_phase_ <= 4; }
  void on_teams();
  void lobby_step(uint64_t now);
  bool same_team(uint32_t a, uint32_t b) const;
  // Artifact Assault
  struct ArtifactSeen {
    Artifact state;
    float home[3] = {0, 0, 0};
    uint64_t back_at = 0;  // when it can be taken again
  };
  std::map<uint32_t, ArtifactSeen> artifacts_;
  uint32_t own_artifact_ = 0;       // our team's
  bool own_sure_ = false;           // seen by who hunts whom, not only guessed from where we spawned
  uint64_t artifact_asked_ = 0, artifact_idle_ = 0, artifact_near_ = 0, prey_seen_ = 0;
  void on_artifact(uint32_t obj, const Artifact& a);
  void learn_sides();
  const ArtifactSeen* artifact(bool own, uint32_t* obj = nullptr) const;
  bool carrying() const;            // the enemy's artifact
  ArtifactJob artifact_work(uint64_t now, float* at);
  bool artifact_step(uint64_t now, ArtifactJob job, const float* at, float dt, bool* run);  // true: stands there for now
  // Steal the Artifact
  Prize prize_;
  bool prize_placed_ = false;       // prize_.at is known: from the map file, or since somebody had it
  uint64_t prize_asked_ = 0, prize_points_at_ = 0;
  int prize_points_ = 0;
  void on_prize(const Prize& p);
  bool prize_step(uint64_t now, bool* run);
  // Chest Capture
  std::map<uint32_t, Chest> chests_;
  uint32_t chest_ = 0;              // the one we are after
  uint64_t chest_idle_ = 0, chest_told_ = 0;
  // Assassinate: no contract without a lock
  bool assassinate_ = false;
  std::map<uint32_t, Suspicion> hunches_;
  TargetLock lock_;
  uint64_t hunch_at_ = 0, stalked_at_ = 0;
  uint32_t stalked_ = 0;            // taken for a player, not locked yet
  void lock_tick(uint64_t now);
  Sighting sight(uint32_t player, const float* at) const;
  uint32_t matches_ = 0;
  int begun_again_ = 0;
  uint64_t begun_again_at_ = 0;
  uint32_t match_mode_ = 0;         // as the host's messages tell
  uint32_t mode() const;
  void read_mode(const std::vector<uint8_t>& ds2);
  // Deathmatch: no compass tells where the target is, it has to be seen
  bool no_compass_ = false;
  bool strayed_ = false;           // outside the part of the map it is played on
  uint32_t spawn_point_ = 0;       // where the host wants us
  bool spawn_here(uint64_t now);
  bool two_flags(float* ours, float* theirs);
  const NavMap::SpawnPlace* own_side_spawn(const float* ours, const float* theirs);
  void put_body(uint64_t now, const float* p, float fx, float fy);
  uint64_t map_wait_ = 0;          // a next match: doesn't spawn before the game named its map, or 5 s have gone by
  bool map_new_ = false;
  uint32_t sought_ = 0;             // whom last_seen_ is about
  uint64_t last_seen_at_ = 0;       // 0 = not seen yet, or it is no longer there
  float last_seen_[3] = {0, 0, 0};
  bool looks_for(uint32_t prey, float* q, uint64_t now);
  static bool limited_;             // the navmesh is limited to it
  static PlayArea area_;            // learned from where real players are; unknown in the other modes
  void check_area();
  void learn_area();
  void hold_border();
  // Corruption: the corrupted hunt the clean and wear the Count; who is caught joins them till the round ends
  bool corruption_ = false, corrupted_ = false;
  struct Infection {              // what our m_infectionInfo says, and what it is made of
    bool told = false;            // the host said itself who is corrupted
    bool first = false, first_told = false;  // was corrupted from a round's start on
    bool corrupted = false, ready = false;
    uint64_t round_at = 0, from = 0, to = 0;  // when the round began here; clean from .. to, session time in ms
  } infection_;
  uint8_t worn_ = 0;                // the character our body was last built with
  uint64_t clean_points_at_ = 0;    // the next points for being clean
  void wear(std::vector<std::vector<uint8_t>>& out);
  void tell_infection(uint64_t now);
  void corrupt(bool on, std::vector<std::vector<uint8_t>>& out);
  // Escort: the VIPs are civilians of the host, two at a time; who hunts them tells whose they are
  bool escort_ = false;
  std::map<uint32_t, bool> vips_;   // true = our team guards it
  uint32_t vip_ = 0;                // the one we walk with
  uint64_t vip_seen_ = 0;           // when we last saw our prey while guarding
  bool escort_step(uint64_t now, bool* run, bool* still);
  bool guards(uint32_t who, const float* prey, uint64_t now);  // leaves its VIP for this one
  bool stealing() const;            // our team is the hunted one this round
  bool chest_step(uint64_t now, bool* run, bool* still);
  // Team modes: everybody in a team wears the same character. False = wait, a real player hasn't picked yet.
  bool team_skin();
  float top_pace(uint64_t now) const;  // m/s at most: knives slow us down
  bool card_sent_ = false;
  std::vector<SkinUse> skins_used_;  // characters in use, as the host last said
  void on_skins_used(std::vector<std::vector<uint8_t>>& out);
  uint32_t frames_ = 0;
  uint32_t refused_code_ = 0;
  // From one match to the next without leaving: each game takes its objects down, both say how far they are in
  // their session member, then everybody makes a new player.
  uint32_t host_nsm_ = 0;
  int rematch_ = 0;             // 0 no, 1 our objects are gone, 2 waiting for the host's new player
  uint64_t rematch_at_ = 0;
  std::vector<std::pair<uint64_t, std::vector<uint8_t>>> later_;  // updates to send at that time
  void on_host_member(uint8_t state);
  void forget_match();
  void leave_map();
  uint32_t nav_change_ = 0;
  // spawn
  uint32_t spawn_mgr_ = 0, host_player_ = 0;
  bool spawn_asked_ = false, spawn_told_ = false, spawned_ = false;
  uint64_t spawn_at_ = 0;
  std::vector<uint8_t> host_ds1_;
  // body: walks where the host's player walked
  Trail trail_;
  NetPosRead host_pos_;
  uint64_t host_pos_at_ = 0, last_move_ = 0, spawned_at_ = 0;
  bool placed_ = false, relevant_ = false, move_mode_sent_ = false;
  uint64_t appear_at_ = 0;                // when to announce a new body
  void appear(uint64_t now);
  int ready_sent_ = 0;
  double trail_pos_ = 0;
  int trail_dir_ = 1;
  uint64_t turned_at_ = 0;  // last turn to keep away from another bot
  BodyFrame body_;
  // Distance from (x, y) to the nearest other bot body in this server (large when none).
  float nearest_bot(float x, float y) const;
  std::vector<uint8_t> body_frame(uint64_t now);
  void ask_spawn(uint32_t reason);
  void tell_respawned(const std::vector<uint8_t>& answer);
  bool dead_ = false, respawn_asked_ = false;
  uint64_t died_at_ = 0, respawn_at_ = 0, respawned_at_ = 0;
  uint64_t body_left_at_ = 0;
  uint64_t stunned_at_ = 0, qualities_at_ = 0;
  bool escape_sent_ = false;
  void on_hit(uint32_t attacker, const std::vector<uint8_t>& args);
  void finished(uint32_t by, const std::vector<uint8_t>& args);
  void undo_hit(uint32_t attacker, const std::vector<uint8_t>& args, std::vector<std::vector<uint8_t>>& out);
  bool hit_seen_ = false;      // hurt_time_ is a real hit
  float hurt_time_ = 0;        // the last hit on us, and whose it was
  uint32_t hurt_by_ = 0;
  struct Counted {  // the last hit on us the host let count, until we are up again
    uint32_t by = 0;
    std::vector<uint8_t> args;
    uint64_t at = 0;
  } counted_;
  int refused_ = 0;  // hits on us in a row that didn't count
  // being chased: we are the prey, and it is ours to end the chase
  uint32_t chaser_ = 0;
  uint64_t seen_at_ = 0;  // last time the chaser could see us
  void end_chase(const char* why);
  void chase_timer(uint64_t now);
  bool nav_flee(uint64_t now, const float* from);
  uint8_t bits_ = 0;           // m_BitField as last sent
  uint64_t ran_at_ = 0;
  void bit_field(uint64_t now);
  std::set<uint16_t> unhandled_;
  // the other real players: their games talk to ours directly
  struct Other {
    NetPosRead pos;
    uint64_t at = 0;
    float fx = 1, fy = 0;
    bool blended = false;
    uint8_t bits = 0;
  };
  std::map<uint32_t, Other> others_;                          // by player handle
  std::map<std::string, std::unique_ptr<PlayerLink>> links_;  // by address
  std::vector<std::vector<uint8_t>> announced_;
  std::set<uint8_t> other_kinds_;
  void remember(const std::vector<uint8_t>& m);
  void on_player_datagram(const net::Endpoint& from, const uint8_t* d, size_t n);
  void on_player_data(PlayerLink& link, const std::vector<uint8_t>& data);
  void on_player_update(uint32_t player, uint8_t ds, const std::vector<uint8_t>& d);
  void link_timers(uint64_t now);
  uint32_t stunner_ = 0;
  float hit_time_ = 0;
  uint32_t killer_ = 0;
  float event_hit_ = 0;
  std::vector<uint8_t> event_;  // S2C_Transition to repeat in the next movement frame
  float session_time(uint64_t now) const { return float(double(now) / 1000.0 + clock_off_); }
  std::vector<uint8_t> transition(uint8_t type, float now_s, const std::vector<uint8_t>& tail);
  float transition_at_ = 0;    // session time of our last S2C_Transition
  uint8_t transitions_ = 0;    // number of the next S2C_Transition (restarts at 0 on a death)
  uint64_t resynced_at_ = 0;
  int stun_step_ = 0;
  // The end of a stun: the game still plays a second of getting up, and calls off a hit from somebody who does.
  uint64_t got_up_at_ = 0;
  bool getting_up(uint64_t now) const { return got_up_at_ && now - got_up_at_ < 1800; }
  static constexpr int kBodyLeft = 4;  // death_step_ from which the others fade the dead body out
  int death_step_ = 0, post_respawn_step_ = 0, respawns_ = 0;
  uint32_t spawn_requests_ = 0;
  uint32_t host_target_ = 0, my_target_ = 0, contract_target_ = 0;
  bool contracts_ok_ = false;
  void pick_target(uint64_t now);
  // A pursuer we noticed and go up to for a stun, instead of waiting for it.
  uint32_t counter_ = 0;
  uint64_t counter_until_ = 0, counter_at_ = 0;
  void pick_counter(uint64_t now);
  bool in_our_smoke(uint32_t player) const;
  // The way to a target: from a side no other bot comes from, then straight in.
  void loosen(const float* me, std::vector<float>& way, const std::vector<NavShut>& shut);
  bool nav_approach(const float* q, uint32_t player);
  bool cut_off(const float* q, uint32_t player);
  bool runs_into(const float* q) const;
  bool mingle(uint64_t now, float x, float y, float reach, float wx = 0, float wy = 0);
  bool enemy_near(const float* at, float reach, float* where = nullptr) const;
  bool mate_near(const float* at, float reach) const;
  bool nav_shut_any(const float* a, const float* b) const;
  bool stands_ground(uint64_t now, const float* from);
  uint64_t mingle_until_ = 0, mingle_at_ = 0, mingle_next_ = 0, mingle_told_ = 0;  // walks along with civilians until then
  float mingle_pace_ = 0;  // as fast as they walk; 0 = still on the way to them
  void blend_tick(uint64_t now);
  void coast(float pace, float fx, float fy, float dt);
  bool gives_away(uint32_t prey, const float* at, bool by_goal, uint64_t now);
  uint32_t blend_group_ = 0;  // what the others were told
  bool blended_ = false;
  uint64_t blend_at_ = 0;
  uint32_t faced_ = 0;                                           // the chaser we decided about: run or stand our ground
  uint64_t stand_until_ = 0;
  uint32_t burst_prey_ = 0;  // the last metres to a target in a rush, from this far on; 0 = calmly
  float burst_from_ = 0;
  uint64_t burst_at_ = 0;
  std::map<uint32_t, Suspicion> wary_;  // enemies near what we guard, by how oddly they behave
  uint64_t wary_at_ = 0;
  bool bold_ = false;  // this try for the artifact: fast from afar, else unnoticed
  uint64_t lurk_until_ = 0, lurked_at_ = 0;
  bool from_above(const float* q, uint32_t player);
  uint64_t above_until_ = 0, above_next_ = 0, above_told_ = 0;  // on the way to a roof over our target
  std::map<uint32_t, Drift> drifts_;  // how our prey and our pursuer move
  uint64_t cut_told_ = 0, hide_tried_ = 0, dodged_at_ = 0;
  bool target_sees(uint32_t player, const float* q) const;  // we are in front of it, in plain view
  bool waits_ = false;                    // others are nearer to our target: strolls about till it's our turn
  uint64_t wait_until_ = 0;
  uint64_t idle_until_ = 0, idle_at_ = 0;  // stands about for a moment, in its target's view
  uint64_t target_picked_at_ = 0, target_until_ = 0;  // last look; when to go after somebody else
  std::vector<std::pair<uint32_t, uint32_t>> contracts_;
  bool place_body(uint64_t now);
  // Navmesh brain (when the server has a navmesh): its own spot, its own goals, its own pace.
  bool nav_place(uint64_t now, float lo, float hi);
  bool nav_spot(float lo, float hi, float* out);
  bool nav_go(const float* p);
  bool keep_route(const float* me, const float* to, const std::vector<float>& way, const std::vector<NavShut>& shut);
  bool player_pos(uint32_t player, float* p) const;
  uint64_t coming_until_ = 0, blocked_at_ = 0;
  Crowd crowd_;                           // the civilians
  bool steer_clear(uint64_t now, float pace, uint32_t prey);
  uint64_t steered_at_ = 0, slow_until_ = 0;
  bool steered_ = true;
  void note_stall(uint64_t now);
  // Places it could not get through, in this match: kept out of its routes for a while, after the third time for good.
  struct Snag {
    NavShut at;
    uint64_t until;
    int times;
  };
  std::vector<Snag> snags_;
  float moved_[3] = {0, 0, 0};  // where it was when it last got on
  uint64_t moved_at_ = 0, going_at_ = 0;
  float stuck_[3] = {0, 0, 0};     // where it keeps getting nowhere
  uint64_t stuck_since_ = 0, stuck_told_ = 0;
  bool no_headway(uint64_t now);
  void find_other_way(uint64_t now, const char* why);
  void plan_again();  // to where the route ends now
  std::vector<NavShut> no_way() const;  // closed gates and snags
  float still_[2] = {0, 0};
  uint64_t still_since_ = 0;
  bool still_told_ = false;
  float goal_[3] = {0, 0, 0};
  bool chasing_ = false, running_ = false;
  // attacking
  static bool attack_, focus_;
  static bool real_player(uint32_t player);
  void fight(uint64_t now);
  bool can_hit(uint32_t player, uint64_t now, float reach, float* at, bool stun) const;
  bool in_view(const float* p) const;
  // abilities
  struct Ability {
    const AbilityInfo* info = nullptr;
    uint64_t ready_at = 0;   // cooldown over
    uint64_t off_at = 0;     // when to say it ended (0 = not on)
    uint64_t gone_at = 0;    // when to remove its cloud
    uint32_t cloud = 0;      // object of the cloud
  };
  struct CloudSeen {
    Cloud cloud;
    uint64_t from = 0, until = 0;
    bool done = false;       // had its effect on us
    bool off = false;        // a tripwire bomb that went off
  };
  Ability abilities_[2];
  std::optional<Streaks> streaks_;        // picked at the first event of a match
  void streak(Streaks::Event e);
  uint64_t cooldown_ms(const AbilityInfo& a) const;
  const Loadout* next_loadout_ = nullptr;
  uint32_t clouds_made_ = 0;
  std::map<uint32_t, CloudSeen> clouds_;  // by object: everybody's, also our own bots'
  uint64_t ability_at_ = 0;               // last look for a use
  std::map<uint32_t, uint64_t> declined_; // ability -> when to think about it again
  uint64_t throw_at_ = 0;                 // last throw; still until kThrowMs later
  uint32_t knife_victim_ = 0;
  int knife_step_ = 0;                    // of our own throw
  uint64_t muted_until_ = 0;              // somebody's Mute: no abilities, no hits, slower
  float mute_seen_ = 0;                   // when the last Mute we looked at began
  float shorter(float part) const;        // what is left of an effect on us, with our perks
  bool muted(uint64_t now) const { return now < muted_until_; }
  // The hidden gun: stands still and aims, shoots, puts it away.
  int gun_step_ = 0;                      // 1 aiming, 2 the shot is off, 3 heard as well
  uint64_t gun_at_ = 0;                   // when that began
  uint32_t gun_victim_ = 0;
  void aim_gun(uint64_t now, uint32_t target, const float* at);
  void gun_timer(uint64_t now);
  std::vector<uint32_t> near_enemies(float reach) const;  // whom a Mute of ours hits
  uint64_t drops_at_ = 0;                 // poisoned: when we drop
  bool throw_knives_ = false;             // the last throw: knives are thrown on the move
  void stand();
  void face(float dx, float dy, float dt);  // turns that way, as fast as a player does
  float aim_[2] = {0, 0};                 // before a throw: where to turn to
  uint64_t aim_until_ = 0;
  uint32_t aim_for_ = 0;                  // the ability
  float pace_ = 0;                        // m/s, now
  uint64_t knifed_at_ = 0;
  uint64_t knifed_ms_ = 0;                // how long it slows us
  int knifed_step_ = 0;                   // of a knife that hit us
  uint64_t dazed_until_ = 0, dazzled_until_ = 0;  // in smoke (can't move), by firecrackers (can't see)
  void use_abilities(uint64_t now);
  void ability_timers(uint64_t now);
  bool runs(uint32_t player) const;  // by its own state flags
  void throw_ability(uint64_t now, Ability& a, uint32_t target, const float* at);
  void quiet_ability(uint64_t now, Ability& a);  // one without a throw: Disguise, Closure, Morph, Teleport
  // Teleport: stands still for a while, then appears somewhere else.
  bool find_landing(const float* from, float reach, float* out);  // far from `from`, with nobody near
  void teleport_timer(uint64_t now);
  int teleport_step_ = 0;                 // 1 casting, 2 gone, 3 just arrived
  bool brought_ = false;                  // teleported by hand, not with the ability
  bool bring_there_ = false;
  float bring_at_[3] = {};
  uint64_t bring_until_ = 0;              // `bring` waits that long for its moment
  void bring_timer(uint64_t now);
  uint64_t teleport_at_ = 0;              // when that step ends
  float landing_[3] = {0, 0, 0};
  std::vector<uint32_t> open_breakers(float reach) const;  // ids around us
  bool player_near(const float* p, float reach, uint32_t except) const;
  void on_active_abilities(const std::vector<uint8_t>& ds2);
  uint64_t costume_at_ = 0;               // when to change what our body looks like
  uint8_t costume_ = 0;                   // the character it wears then
  bool costume_on_ = false;               // a disguise, not our own
  std::map<uint32_t, uint32_t> decoys_;   // players with a decoy out -> the civilian we follow instead; 0 = not fooled
  uint32_t my_decoy_ = 0, my_guard_ = 0;
  // Our charge: when it began, and whom it is for (0 = it has hit or failed).
  uint64_t charge_at_ = 0;
  uint32_t charge_for_ = 0;
  bool charge_stun_ = false, charge_hit_ = false;
  void end_charge(uint64_t now);
  void charge(uint64_t now, Ability& a, uint32_t target, const float* at);
  void charge_step(uint64_t now, float dt);
  std::map<uint32_t, bool> disguised_;    // players in a disguise now -> we fell for it
  std::set<uint32_t> closing_;            // players whose Closure is on now
  void on_knives(uint32_t user, float seconds);
  void on_cloud(uint32_t obj, const Cloud& c);
  bool throwing(uint64_t now) const { return throw_at_ && now - throw_at_ < (throw_knives_ ? 900 : 1000); }
  // The animation of what happened last still has the body: no attack and no ability yet, however free the legs are. Real
  // players never attacked sooner after a hit by knives (3.05 s) or a throw (2.8 s); a stun in need comes a bit earlier.
  bool recovering(uint64_t now, bool stun = false) const {
    return getting_up(now) || (knifed_step_ && now - knifed_at_ < std::min<uint64_t>(3000, knifed_ms_ + 200)) ||
           (throw_at_ && now - throw_at_ < (stun ? 1500 : 2500));
  }
  uint64_t aloft_at_ = 0;  // last on a climb or jump
  bool just_landed(uint64_t now) const { return aloft_at_ && now - aloft_at_ < 800; }
  bool out_of_action(uint64_t now) const { return now < dazed_until_ || break_; }
  // climbing and freerunning
  static bool climb_, learn_climbs_;
  static std::string climb_dir_, spot_dir_;
  static Skill skill_;
  const Skill& my_skill() const { return cfg_.skill ? *cfg_.skill : skill_; }
  bool attacks() const { return cfg_.attack.value_or(attack_); }
  bool roll(int percent);  // true that often
  std::map<uint32_t, ClimbWatch> watches_;            // by player handle
  std::set<const LearnedClimb*> tried_;
  std::shared_ptr<const LearnedClimb> climb_next_;    // on the way to its start
  std::shared_ptr<const LearnedClimb> climbing_;      // repeating it
  uint64_t climb_at_ = 0;
  size_t climb_i_ = 0;
  bool climb_ground_ = false;
  void watch_climb(uint32_t player, float x, float y, float z);
  bool go_climb(uint64_t now, const float* away_from, const float* toward = nullptr);
  uint64_t climbed_at_ = 0, climb_asked_ = 0;
  uint32_t climb_to_ = 0;                   // the target it climbs for
  void climb_step(uint64_t now);
  // Per waypoint of route_ how to get there: 0 = on foot, 1 = the game's freerun link, else 2 + a hop of the map's
  // graph (navgraph.h). Empty = all on foot.
  std::vector<int> route_jump_;
  bool level_way(const float* me, const float* p, const std::vector<NavShut>& shut);
  std::optional<NavHop> hop_;  // leaping_ over this one
  size_t hop_said_ = 0;        // how many of its messages are out
  bool hop_air_ = false;       // not on the ground in the middle of it
  bool hop_beam_ = false;      // on a beam
  void hop_step(float dt);
  void leap_hop(float t);
  void lantern_hop(float t);      // hop_step for a leap of faith
  void pole_hop(float t);
  void rope_hop(float t);
  std::vector<uint8_t> ledge_message(const std::vector<uint8_t>& state);
  bool hay_free(const NavHop& leap) const;
  static void use_lift(uint32_t lift, uint64_t now);
  static bool lift_free(uint32_t lift, uint64_t now);
  bool leaping_ = false;             // between leap_from_ and leap_to_
  float leap_from_[3] = {0, 0, 0}, leap_to_[3] = {0, 0, 0}, leap_s_ = 0;
  void leap_step(float dt);
  void drop_further(NavHop& hop) const;
  // chase breakers
  std::map<uint32_t, uint32_t> breakers_;  // object -> breaker id, in this match
  void on_trigger(uint32_t obj, uint32_t sender, const std::vector<uint8_t>& args);
  void pass_breakers(uint64_t now, bool run);        // sends what a player passing one does
  bool passing_side_ = false;                        // which side of the gate we came from
  bool shut_ahead(uint64_t now) const;               // one that was just closed
  std::vector<NavShut> shut_places() const;          // all of those, for the route planner
  uint64_t shut_try_ = 0;
  bool nav_breaker(const float* from);               // away from `from` through one of them
  void send_trigger(uint32_t obj, uint32_t step);
  uint32_t passing_ = 0, passed_ = 0;                // object we are in, and the last one we were in
  bool passing_run_ = false;
  float passing_d_ = 0;
  uint64_t passing_at_ = 0;
  // hiding spots
  struct Hidden {
    bool saw = false;      // this bot saw it jump in
    bool inside = false;
    bool pursuer = false;  // it was hunting us, and we had noticed
    bool considered = false;
    std::vector<uint8_t> jump;
  };
  std::map<uint32_t, Hidden> hidden_;     // other players in a hiding spot
  void on_hide_move(uint32_t player, const std::vector<uint8_t>& args);
  void consider_spots(uint64_t now);
  void jump_in(uint64_t now);
  bool in_play(const HidingSpot& s) const;
  bool nav_hide(const float* from);       // away from `from`, to a spot it can jump into
  bool hiding_ = false;                   // on the way to check_ to hide there
  bool tucked_ = false;                   // in there to hide, not to look
  bool pushed_ = false;                   // somebody else jumped in: we have to get out
  void hide_step(uint64_t now);
  bool checking_ = false;                 // on the way to check_
  HidingSpot check_;
  uint64_t check_until_ = 0, considered_at_ = 0;
  int looks_ = 0;                         // times it looked about for a hidden target without checking a spot
  int hide_step_ = 0;                     // 1 getting in, 2 inside, 3 getting out
  uint64_t hide_at_ = 0, hide_stay_ = 0;
  float hide_from_[3] = {0, 0, 0};
  void hit(uint64_t now, uint32_t victim, const float* at, bool stun, float poison_s = 0, bool charge = false);
  bool busy_hitting(uint64_t now) const { return hit_at_ && now - hit_at_ < hit_motion_.end_ms; }
  bool grab_kill(uint64_t now);           // from a climb: the target is on a ledge right next to it
  void hit_step(uint64_t now);            // the attack's animation moves us
  HitMotion hit_motion_;
  float hit_from_[3] = {0, 0, 0}, hit_to_[3] = {0, 0, 0};
  uint64_t hit_at_ = 0;                   // our last own attack
  uint32_t hit_victim_ = 0;
  bool hit_open_ = false;                 // the host hasn't said yet whether it counts
  bool hit_stun_ = false, stun_told_ = true;
  bool poison(uint64_t now, uint32_t victim, const float* at);
  // Ground finishes: bodies of players somebody else killed.
  struct Fallen {
    Body body;
    uint32_t killer = 0;
    uint64_t at = 0, until = 0;             // when it fell; how long the host lets us finish it (0 = not)
    bool considered = false;
  };
  std::map<uint32_t, Fallen> fallen_;
  uint32_t finish_ = 0;                     // whose body we are going to
  // Helping stunned teammates up, and being helped.
  static constexpr uint64_t kReviveMs = 1300;
  struct Stunned {
    uint64_t at = 0;
    bool considered = false;
  };
  std::map<uint32_t, Stunned> stunned_;
  uint32_t revive_ = 0;                     // whom we are going to
  uint64_t revive_until_ = 0, up_at_ = 0;   // we kneel until then; a teammate has us up then
  void pick_revive(uint64_t now, bool busy);
  void revive(uint64_t now);
  bool drop_kill(uint64_t now);             // from a roof
  bool landed_ = true;
  void pick_finish(uint64_t now);
  void finish(uint64_t now);
  uint64_t careful_at_ = 0;                 // last time it decided whether to take care (the stealth dial)
  bool careful_ = true;
  uint64_t poison_until_ = 0;             // our victim drops then
  uint64_t strike_at_ = 0;                // when we act on the chance we have now (0 = no chance yet)
  uint32_t strike_victim_ = 0;
  uint64_t fight_at_ = 0;
  std::map<uint32_t, uint64_t> down_until_;  // players killed or stunned: out of the game until then
  std::map<uint32_t, Suspicion> suspects_;   // our pursuers
  std::map<uint32_t, bool> noticed_;         // logged as noticed
  bool host_blended_ = false;
  uint8_t host_bits_ = 0;
  float host_fx_ = 1, host_fy_ = 0;       // which way the host's player walks
  double clock_off_ = 0;  // session clock (s) - our clock
  bool clock_set_ = false;
  static float near_;
  void nav_step(uint64_t now, float dt);
  bool nav_new_goal(uint64_t now);
  std::vector<float> route_;  // waypoints xyz
  size_t route_i_ = 0;        // next waypoint
  uint64_t goal_at_ = 0, nav_checked_at_ = 0;
  uint32_t seed_ = 1;
  int fails_ = 0, routes_ok_ = 0, routes_failed_ = 0;
  bool on_nav_ = false;  // a loaded navmesh has ground under the host
  uint64_t target_check_at_ = 0;
  void tell_spawned(const std::vector<uint8_t>& answer);
  // counters for status
  uint64_t rx_msgs_ = 0, tx_msgs_ = 0, migrations_in_ = 0, migrations_back_ = 0, rmc_in_ = 0, resends_ = 0;
};

}  // namespace acr::bots
