// The connection to the sticktoss server and to the other player. Knows nothing about the game, so it can be
// tested on its own (the server side and the wire format: netplay-server/sticktoss_server.py).
//
// Two lines leave this PC, both outward, so no router port has to be opened:
//   - TCP to the server: sign-in with the server password, room codes, invites;
//   - one UDP socket for the match packets. They go straight to the other player when both routers allow it
//     (both sides send first: "hole punching"), otherwise through the server.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace nhl::netplay::link {

struct Settings {
  std::string server;    // name or address, ":port" optional (42130)
  std::string password;  // of the server, may be empty
  std::string name;      // letters, digits, - and _, up to 15
  uint64_t id = 0;       // ours for this run
  uint64_t build = 0;    // must be equal on both sides: program ...
  uint64_t files = 0;    // ... and game files that decide how a match plays out
  bool direct = true;    // false: always through the server, the other player never sees our address
  std::string bad_line;  // test aid: "delay,jitter,loss%[,1 = direct link cut]" for match packets, or "@file"
};

enum class State { kOff, kConnecting, kOnline, kFailed };

struct Status {
  State state = State::kOff;
  std::string problem;   // a word from the list in netplay_page.cpp, empty = none
  std::string refused;   // why the last Join failed, same list
  std::string code;      // give this to a friend
  std::string opponent;  // empty = nobody
  bool waiting = false;  // joined; the friend's room is not open yet
  bool invited = false;  // the game was told to join the room
  int server_ms = -1;    // there and back
  int opponent_ms = -1;
  bool is_direct = false;
};

struct Packet {
  uint16_t from_port = 0, to_port = 0;  // the game's own port numbers
  std::vector<char> data;
};

struct Counters {
  uint32_t in = 0, out = 0, in_bytes = 0, out_bytes = 0, lost_on_purpose = 0, refused = 0, twice = 0;
};

extern void (*g_log)(const char* line);    // both optional
extern void (*g_trace)(const char* line);  // one line per noteworthy event, for test tools

void Start(const Settings& settings);  // also: start again with other settings
void Stop();
Status Now();
Counters Totals();

void Join(const std::string& code);
void Leave();
void SetRoster(const std::string& text);       // the game's own checksum text of the loaded rosters
void OpenRoom(const std::string& session_hex);  // we made a game room
bool TakeInvite(uint64_t* host, std::string* session_hex);  // once per invite

uint64_t OpponentId();  // 0 = nobody
bool Send(uint16_t from_port, uint16_t to_port, const char* data, int size);
bool HasPacket(uint16_t to_port);
bool Receive(uint16_t to_port, Packet* packet);
void WaitForPacket(int ms);  // returns early when one arrives

// For the game's own TCP connections: the server's address (network byte order; false = not connected yet) and
// the line that has to be sent first.
bool ServerAddress(uint32_t* address, uint16_t* port);
std::string FirstLine();

}  // namespace nhl::netplay::link
