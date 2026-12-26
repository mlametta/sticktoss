// Online head-to-head play without Xbox or EA servers. EXPERIMENTAL, off unless switched on.
//
// The game's own online match is kept as it is (both PCs play the same match and exchange only the
// controller input). This layer supplies what it needs from the outside world: the Xbox network calls the
// SDK doesn't have, a local "signed in" answer, and one server that every host name leads to. The connection
// itself (server, room codes, match packets) is in link.h; the page in the F1 menu in netplay_page.cpp.
//
// Settings are made on that page (saved in nhl_enhancements.ini). For tests and shortcuts these win over it:
//   NHL_NETPLAY=1|0               on or off at the start
//   NHL_NETPLAY_SERVER=host:port  the sticktoss server (netplay-server/)
//   NHL_NETPLAY_PASSWORD=...      the server's password
//   NHL_NETPLAY_NAME=...          player name, up to 15 letters
//   NHL_NETPLAY_DIRECT=0          always through the server, never straight to the other player
//   NHL_NETPLAY_JOIN=code         join this friend as soon as the menu is ready
//   NHL_NETPLAY_SIM=d,j,l         test aid: delay outgoing match packets by d ms plus 0..j ms, lose l percent;
//                                 "@file" reads the numbers from a file, again every second
//
// Safety: with it on, the game can reach only that server and the other player of the match.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>

namespace nhl::netplay {

struct Config {
  std::string name, server, password;
  bool direct = true;
  uint64_t id = 0;  // stands in for the online Xbox id
};

void Init(const std::filesystem::path& game_root);  // once, before the game starts
bool On();
Config Get();
void GoOnline(const Config& config);
void GoOffline();
void Save(const Config& config, bool on);  // for the next start
void Join(const std::string& code);

// Draws the page inside the F1 menu. tunables_changed: engine tunables differ from the stock game.
void DrawPage(bool tunables_changed);

// Test tools can listen in: called with one line of text per noteworthy network call.
extern void (*g_trace)(const char* line);

}  // namespace nhl::netplay
