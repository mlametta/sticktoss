// The "Online play" part of the F1 menu: server settings, Host, Join, and how the connection is doing.

#include "netplay.h"

#include <imgui.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>

#include "src/netplay/link.h"

namespace nhl::netplay {
namespace {

const ImVec4 kGood{0.45f, 0.9f, 0.5f, 1.0f}, kBusy{1.0f, 0.85f, 0.3f, 1.0f}, kBad{1.0f, 0.5f, 0.4f, 1.0f};

// One sentence for each problem word of link.cpp and sticktoss_server.py.
const char* Explain(const std::string& word) {
  static const struct { const char *word, *text; } kList[] = {
      // the server
      {"no_server", "Type the server's address first."},
      {"address", "There is no server with this name. Check the address, or your internet connection."},
      {"no_answer", "The server doesn't answer. It may be switched off, or the address is wrong. Trying again..."},
      {"network", "This PC has no network connection. Trying again..."},
      {"not_ours", "Something answers there, but it is not a sticktoss server."},
      {"password", "The server password is missing or wrong."},
      {"slow_down", "Too many tries. Wait a few minutes."},
      {"server_version", "Your game and the server are different versions. One of them needs an update."},
      {"full", "The server is full."},
      {"request", "The server refused the sign-in. Try another player name."},
      {"still_here", "The server still holds your last sign-in. Trying again, this can take two minutes..."},
      {"lost", "The connection to the server was lost. Trying again..."},
      {"resume", "Signing in again..."},
      // joining a friend
      {"code", "Nobody has this code right now. Your friend has to be online; a new code is made at every sign-in."},
      {"own_code", "That is your own code. Type your friend's."},
      {"room_full", "Your friend is already playing with somebody else."},
      {"in_match", "Leave the match you are in first."},
      {"name", "You both use the same player name. One of you has to change it."},
      {"build", "You and your friend have different versions of the game program. Both need the same release."},
      {"files", "Your game files differ from your friend's (database, animations or changed engine tunables). "
                "Both need the same files and the same mods, or the match would fall apart."},
      {"roster", "You and your friend have different rosters loaded. Load the same roster on both PCs, "
                 "or go back to the standard one."},
  };
  for (const auto& e : kList) {
    if (word == e.word) return e.text;
  }
  return "Something went wrong.";
}

void Colored(const ImVec4& color, const char* text) {
  ImGui::PushStyleColor(ImGuiCol_Text, color);
  ImGui::TextWrapped("%s", text);
  ImGui::PopStyleColor();
}

struct Fields {
  char name[16] = {}, server[96] = {}, password[64] = {}, code[16] = {};
  bool direct = true, loaded = false;
};
Fields g;

template <size_t N>
void Copy(char (&to)[N], const std::string& from) {
  snprintf(to, N, "%s", from.c_str());
}
std::string Trim(const char* text) {
  std::string s = text;
  s.erase(std::remove_if(s.begin(), s.end(), [](unsigned char c) { return c <= ' ' || c > '~'; }), s.end());
  return s;
}

void DrawOff(bool tunables_changed) {
  ImGui::TextWrapped("Play head-to-head against a friend over the internet. Both of you need the same version of the "
                     "game and the address of the same sticktoss server. Nobody has to change a router.");
  ImGui::InputText("Your name", g.name, sizeof g.name);
  ImGui::InputTextWithHint("Server", "name or address", g.server, sizeof g.server);
  ImGui::InputText("Server password", g.password, sizeof g.password, ImGuiInputTextFlags_Password);
  ImGui::Checkbox("Straight to the other player when possible", &g.direct);
  Colored(ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled),
          g.direct ? "Shortest delay. Your opponent's PC learns your internet address."
                   : "Everything goes through the server: a little more delay, address hidden.");
  if (tunables_changed) {
    Colored(kBad, "Engine tunables are changed. Revert them all first: both PCs must play by the same numbers.");
    return;
  }
  if (ImGui::Button("Go online")) {
    Config c;
    c.name = Trim(g.name), c.server = Trim(g.server), c.password = Trim(g.password), c.direct = g.direct;
    Save(c, true);
    GoOnline(c);
  }
}

void DrawOnline(const link::Status& s) {
  if (s.server_ms >= 0) ImGui::TextColored(kGood, "Online as %s   (server: %d ms)", Get().name.c_str(), s.server_ms);
  else ImGui::TextColored(kGood, "Online as %s", Get().name.c_str());

  if (!s.opponent.empty()) {
    ImGui::Separator();
    ImGui::Text("Opponent: %s", s.opponent.c_str());
    if (s.opponent_ms >= 0) {
      // EA's input exchange: (one way + 34 ms) / 34 ms steps, at least 1 and at most 10
      const int steps = std::clamp((s.opponent_ms / 2 + 34) / 34, 1, 10);
      char line[120];
      snprintf(line, sizeof line, "%s, %d ms there and back; controller delay in the match about %d ms",
               s.is_direct ? "direct link" : "through the server", s.opponent_ms, steps * 34);
      Colored(steps <= 3 ? kGood : steps <= 5 ? kBusy : kBad, line);
    } else {
      ImGui::TextColored(kBusy, "looking for a way to the other PC...");
    }
    if (s.waiting) Colored(kBusy, "Waiting for your friend's game room. Stay in the main menu: the game goes there by itself.");
    if (s.invited) Colored(kGood, "The room is open. Close this menu; the game goes there by itself.");
    if (ImGui::Button("Leave this player")) link::Leave();
  }

  ImGui::SeparatorText("Host a match");
  ImGui::TextUnformatted("1. Give your friend this code:");
  ImGui::SameLine();
  ImGui::TextColored(kGood, "%s", s.code.c_str());
  ImGui::SameLine();
  if (ImGui::SmallButton("Copy")) ImGui::SetClipboardText(s.code.c_str());
  ImGui::TextWrapped("2. Close this menu and choose PLAY > ONLINE > ONLINE VERSUS PLAY > Play a Friend, then create the "
                     "room. Your friend comes in by themselves.");

  if (!s.opponent.empty()) return;
  ImGui::SeparatorText("Join a friend");
  ImGui::SetNextItemWidth(130.0f);
  const bool enter = ImGui::InputTextWithHint("##code", "friend's code", g.code, sizeof g.code,
                                              ImGuiInputTextFlags_CharsUppercase | ImGuiInputTextFlags_EnterReturnsTrue);
  ImGui::SameLine();
  if (ImGui::Button("Paste")) {
    if (const char* text = ImGui::GetClipboardText()) Copy(g.code, Trim(text).substr(0, sizeof g.code - 1));
  }
  ImGui::SameLine();
  if ((ImGui::Button("Join") || enter) && g.code[0]) Join(g.code);
  if (!s.refused.empty()) Colored(kBad, Explain(s.refused));
}

}  // namespace

void DrawPage(bool tunables_changed) {
  if (!ImGui::CollapsingHeader("Online play (experimental)", On() ? ImGuiTreeNodeFlags_DefaultOpen : 0)) return;
  if (!g.loaded) {
    const Config c = Get();
    Copy(g.name, c.name);
    Copy(g.server, c.server);
    Copy(g.password, c.password);
    g.direct = c.direct;
    g.loaded = true;
  }
  if (!On()) {
    DrawOff(tunables_changed);
    return;
  }
  const link::Status s = link::Now();
  switch (s.state) {
    case link::State::kOff:
      ImGui::TextColored(kBusy, "Checking the game files...");
      break;
    case link::State::kConnecting:
      if (s.problem.empty()) ImGui::TextColored(kBusy, "Connecting to the server...");
      else Colored(kBusy, Explain(s.problem));
      break;
    case link::State::kFailed:
      Colored(kBad, Explain(s.problem));
      break;
    case link::State::kOnline:
      DrawOnline(s);
      break;
  }
  ImGui::Spacing();
  if (ImGui::Button(s.state == link::State::kFailed ? "Back to the settings" : "Go offline")) {
    Save(Get(), false);
    GoOffline();
  }
}

}  // namespace nhl::netplay
