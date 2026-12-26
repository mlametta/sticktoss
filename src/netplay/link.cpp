// See link.h.

#include "link.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <queue>
#include <random>
#include <thread>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <bcrypt.h>

namespace nhl::netplay::link {

void (*g_log)(const char* line) = nullptr;
void (*g_trace)(const char* line) = nullptr;

namespace {

constexpr uint16_t kDefaultPort = 42130;
constexpr uint64_t kSilentMs = 2500;   // the direct link counts as dead after this silence
constexpr uint64_t kDoubtMs = 400;     // from here on send both ways, to lose nothing
constexpr uint64_t kProbeMs = 300;
constexpr int kProbeSize = 14, kDataHeader = 9, kEnvelope = 11, kMaxData = 1400;

using Mutex = std::mutex;
using Lock = std::lock_guard<std::mutex>;

void Print(void (*to)(const char*), const char* format, va_list a) {
  if (!to) return;
  char line[400];
  vsnprintf(line, sizeof line, format, a);
  to(line);
}
void Log(const char* format, ...) {
  va_list a;
  va_start(a, format);
  Print(g_log, format, a);
  va_end(a);
}
void Trace(const char* format, ...) {
  va_list a;
  va_start(a, format);
  Print(g_trace, format, a);
  va_end(a);
}

uint64_t NowUs() {
  LARGE_INTEGER f, c;
  QueryPerformanceFrequency(&f);
  QueryPerformanceCounter(&c);
  return static_cast<uint64_t>(c.QuadPart / f.QuadPart * 1000000 + c.QuadPart % f.QuadPart * 1000000 / f.QuadPart);
}
uint64_t NowMs() { return NowUs() / 1000 + 100000; }  // never near 0, so 0 can mean "never"

template <typename T>
void Put(char* p, T v) { std::memcpy(p, &v, sizeof v); }  // both ends are Windows PCs: little-endian on the wire
template <typename T>
T Take(const char* p) {
  T v;
  std::memcpy(&v, p, sizeof v);
  return v;
}

std::vector<std::string> Words(const std::string& line) {
  std::vector<std::string> w;
  size_t i = 0;
  while (i < line.size()) {
    const size_t a = line.find_first_not_of(" \r", i);
    if (a == std::string::npos) break;
    const size_t b = std::min(line.find_first_of(" \r", a), line.size());
    w.push_back(line.substr(a, b - a));
    i = b;
  }
  return w;
}

bool ParseKey(const std::string& hex, char* out) {  // 8 bytes
  if (hex.size() != 16 || hex.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos) return false;
  for (int i = 0; i < 8; i++) out[i] = static_cast<char>(std::strtoul(hex.substr(2 * i, 2).c_str(), nullptr, 16));
  return true;
}

bool ParseAddress(const std::string& text, sockaddr_in* out) {  // "1.2.3.4:5"
  const size_t colon = text.find(':');
  if (colon == std::string::npos) return false;
  const unsigned long port = std::strtoul(text.c_str() + colon + 1, nullptr, 10);
  *out = {};
  out->sin_family = AF_INET;
  out->sin_port = htons(static_cast<uint16_t>(port));
  return port > 0 && port < 65536 && inet_pton(AF_INET, text.substr(0, colon).c_str(), &out->sin_addr) == 1;
}
// Only such an address is believed when the other player names it: never send packets to a stranger.
bool AtHome(const sockaddr_in& a) {
  const uint32_t ip = ntohl(a.sin_addr.s_addr);
  return ip >> 24 == 10 || ip >> 24 == 127 || ip >> 20 == 0xAC1 || ip >> 16 == 0xC0A8;
}
bool Same(const sockaddr_in& a, const sockaddr_in& b) {
  return a.sin_addr.s_addr == b.sin_addr.s_addr && a.sin_port == b.sin_port;
}

std::string Proof(const std::string& password, const std::string& nonce) {
  uint8_t hash[32] = {};
  BCRYPT_ALG_HANDLE algorithm = nullptr;
  bool ok = false;
  if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG) >= 0) {
    BCRYPT_HASH_HANDLE h = nullptr;
    if (BCryptCreateHash(algorithm, &h, nullptr, 0, reinterpret_cast<PUCHAR>(const_cast<char*>(password.data())),
                         static_cast<ULONG>(password.size()), 0) >= 0) {
      ok = BCryptHashData(h, reinterpret_cast<PUCHAR>(const_cast<char*>(nonce.data())), static_cast<ULONG>(nonce.size()), 0) >= 0 &&
           BCryptFinishHash(h, hash, sizeof hash, 0) >= 0;
      BCryptDestroyHash(h);
    }
    BCryptCloseAlgorithmProvider(algorithm, 0);
  }
  if (!ok) return "-";
  std::string hex;
  char two[3];
  for (uint8_t b : hash) {
    snprintf(two, sizeof two, "%02x", b);
    hex += two;
  }
  return hex;
}

// ---- Shared state ---------------------------------------------------------------------------------------
Mutex g_mutex;  // everything in this block
Settings g_settings;
bool g_want = false;
uint32_t g_generation = 0;  // counts Start and Stop, so the threads notice
Status g_status;
std::string g_outbox;  // lines for the server
std::string g_token, g_old_token, g_roster, g_session, g_wanted_code;
sockaddr_in g_server{};  // port 0 = not known
uint64_t g_invite_from = 0;
std::string g_invite;

struct Opponent {
  uint64_t id = 0;
  char key[8] = {};
  std::vector<sockaddr_in> places;  // where the opponent might be reached directly
  sockaddr_in direct{};
  uint64_t since = 0, probed = 0, direct_heard = 0, relay_heard = 0;  // times (ms), 0 = never
  bool hears_us = false;  // the opponent gets our direct packets
  uint32_t stamp[2] = {}, stamp_at[2] = {};  // the last probe's clock and when it came (0 direct, 1 relay)
  int ms[2] = {-1, -1};
  uint32_t sent = 0;
  uint32_t newest = 0;  // number of the newest packet seen, and which of the 64 before it were seen
  uint64_t seen = 0;
};
Opponent g_opponent;
char g_key[8] = {};  // ours, for the relay
bool g_have_key = false, g_answered = false;  // answered: the server knows our UDP address
bool g_was_direct = false;
SOCKET g_udp = INVALID_SOCKET;
Counters g_counters;

Mutex g_queue_mutex;
std::condition_variable g_queue_news;
std::deque<Packet> g_queue;

bool DirectWorks(uint64_t now) { return g_opponent.direct_heard && now - g_opponent.direct_heard < kSilentMs && g_opponent.hears_us; }

// ---- A bad line on purpose (tests) ------------------------------------------------------------------------
class BadLine {
 public:
  // True: taken over (or lost).
  bool Send(const char* data, int size, const sockaddr_in& to) {
    Lock l(mutex_);
    if (!on_) return false;
    if ((no_direct_ && data[2] == 'L') || static_cast<double>(random_() % 100000) < loss_ * 1000.0) {
      g_counters.lost_on_purpose++;
      return true;
    }
    const uint64_t wait = delay_ + (jitter_ ? random_() % (jitter_ + 1) : 0);
    queue_.push({NowUs() + wait * 1000, ++count_, to, std::vector<char>(data, data + size)});
    return true;
  }
  void Set(const std::string& setting) {
    Lock l(mutex_);
    on_ = !setting.empty();
    file_ = on_ && setting[0] == '@' ? setting.substr(1) : "";
    if (on_ && file_.empty()) Parse(setting.c_str());
  }
  void Tick(SOCKET s) {
    Lock l(mutex_);
    if (!on_) return;
    const uint64_t now = NowUs();
    if (!file_.empty() && now - checked_ > 1000000) {
      checked_ = now;
      if (FILE* f = fopen(file_.c_str(), "rb")) {
        char text[64] = {};
        fread(text, 1, sizeof text - 1, f);
        fclose(f);
        Parse(text);
      }
    }
    while (!queue_.empty() && queue_.top().due <= now) {
      const Late& p = queue_.top();
      sendto(s, p.data.data(), static_cast<int>(p.data.size()), 0, reinterpret_cast<const sockaddr*>(&p.to), sizeof p.to);
      queue_.pop();
    }
  }
  bool on() { Lock l(mutex_); return on_; }

 private:
  struct Late {
    uint64_t due, number;
    sockaddr_in to;
    std::vector<char> data;
    bool operator<(const Late& o) const { return due != o.due ? due > o.due : number > o.number; }
  };
  void Parse(const char* text) {
    unsigned d = 0, j = 0, x = 0;
    float l = 0;
    if (sscanf(text, "%u,%u,%f,%u", &d, &j, &l, &x) < 1 || (d == delay_ && j == jitter_ && l == loss_ && x == no_direct_)) return;
    delay_ = d, jitter_ = j, loss_ = l, no_direct_ = x;
    Trace("!SIM delay %u jitter %u loss %.1f%s", d, j, l, x ? ", direct link cut" : "");
  }
  Mutex mutex_;
  bool on_ = false;
  std::string file_;
  uint64_t checked_ = 0, count_ = 0;
  uint32_t delay_ = 0, jitter_ = 0, no_direct_ = 0;
  float loss_ = 0;
  std::priority_queue<Late> queue_;
  std::mt19937 random_{std::random_device{}()};
};
BadLine g_bad_line;

// ---- UDP: the match packets ---------------------------------------------------------------------------------
// g_mutex is held. "inner" (a probe or match data) goes into an envelope: straight to `to`, or for the relay.
void Wrap(char kind, const char* key, const char* inner, int size, const sockaddr_in& to) {
  char packet[kEnvelope + kDataHeader + kMaxData];
  packet[0] = 'S', packet[1] = 'T', packet[2] = kind;
  std::memcpy(packet + 3, key, 8);
  std::memcpy(packet + kEnvelope, inner, size);
  if (kind != 'H' && g_bad_line.Send(packet, kEnvelope + size, to)) return;
  sendto(g_udp, packet, kEnvelope + size, 0, reinterpret_cast<const sockaddr*>(&to), sizeof to);
}
void SendRelay(const char* inner, int size) {
  if (g_have_key && g_server.sin_port) Wrap('R', g_key, inner, size, g_server);
}

void Probe(uint64_t now) {
  Opponent& o = g_opponent;
  o.probed = now;
  // 'P', flags (1 = I hear you directly), my clock, your last clock, how long I kept it
  auto fill = [&](char* p, int way) {
    p[0] = 'P';
    p[1] = o.direct_heard && now - o.direct_heard < kSilentMs ? 1 : 0;
    Put<uint32_t>(p + 2, static_cast<uint32_t>(now));
    Put<uint32_t>(p + 6, o.stamp[way]);
    Put<uint32_t>(p + 10, o.stamp[way] ? static_cast<uint32_t>(now) - o.stamp_at[way] : 0);
  };
  char p[kProbeSize];
  fill(p, 1);
  SendRelay(p, sizeof p);
  if (!g_settings.direct) return;
  fill(p, 0);
  if (o.direct_heard && now - o.direct_heard < kSilentMs) {
    Wrap('L', o.key, p, sizeof p, o.direct);
  } else {
    for (const sockaddr_in& a : o.places) Wrap('L', o.key, p, sizeof p, a);
  }
}

// g_mutex is held.
void FromOpponent(const char* inner, int size, int way, uint64_t now) {
  Opponent& o = g_opponent;
  (way ? o.relay_heard : o.direct_heard) = now;
  if (inner[0] == 'P' && size == kProbeSize) {
    o.hears_us = inner[1] & 1;
    o.stamp[way] = Take<uint32_t>(inner + 2);
    o.stamp_at[way] = static_cast<uint32_t>(now);
    if (const uint32_t echo = Take<uint32_t>(inner + 6)) {
      const int ms = static_cast<int>(static_cast<uint32_t>(now) - echo - Take<uint32_t>(inner + 10));
      if (ms >= 0 && ms < 10000) o.ms[way] = o.ms[way] < 0 ? ms : (o.ms[way] * 3 + ms) / 4;
    }
    return;
  }
  if (inner[0] != 'D' || size < kDataHeader) return;
  const uint32_t n = Take<uint32_t>(inner + 1);
  if (n > o.newest) {
    const uint32_t step = n - o.newest;
    o.seen = step >= 64 ? 0 : o.seen << step;
    if (step <= 64 && o.newest) o.seen |= 1ull << (step - 1);
    o.newest = n;
  } else {
    const uint32_t back = o.newest - n;
    if (!back || back > 64 || (o.seen >> (back - 1) & 1)) {  // seen before (it came both ways), or far too old
      g_counters.twice++;
      return;
    }
    o.seen |= 1ull << (back - 1);
  }
  Packet packet{Take<uint16_t>(inner + 5), Take<uint16_t>(inner + 7), std::vector<char>(inner + kDataHeader, inner + size)};
  g_counters.in++;
  g_counters.in_bytes += static_cast<uint32_t>(packet.data.size());
  {
    Lock l(g_queue_mutex);
    if (g_queue.size() >= 512) g_queue.pop_front();
    g_queue.push_back(std::move(packet));
  }
  g_queue_news.notify_all();
}

void Udp(uint32_t generation) {  // one thread per Start
  uint64_t hello = 0;
  for (;;) {
    SOCKET s;
    {
      Lock l(g_mutex);
      if (generation != g_generation) return;  // Stop closed the socket
      s = g_udp;
      const uint64_t now = NowMs();
      if (g_have_key && g_server.sin_port && now - hello > (g_answered ? 5000u : 500u)) {
        hello = now;
        char clock[8];
        Put<uint64_t>(clock, now);
        Wrap('H', g_key, clock, sizeof clock, g_server);
      }
      Opponent& o = g_opponent;
      if (o.id && now - o.probed >= kProbeMs) Probe(now);
      const bool direct = o.id && DirectWorks(now);
      if (direct != g_was_direct && o.id) {
        Log("match packets now go %s", direct ? "straight to the other player" : "through the server");
        Trace("!PATH %s after %llu ms", direct ? "direct" : "relay", static_cast<unsigned long long>(now - o.since));
      }
      g_was_direct = direct;
      g_status.is_direct = direct;
      g_status.opponent_ms = o.id ? o.ms[direct ? 0 : 1] : -1;
    }
    g_bad_line.Tick(s);
    fd_set ready;
    FD_ZERO(&ready);
    FD_SET(s, &ready);
    timeval wait{0, g_bad_line.on() ? 1000 : 20000};
    if (select(0, &ready, nullptr, nullptr, &wait) != 1) {
      if (g_bad_line.on()) Sleep(1);
      continue;
    }
    char data[2048];
    sockaddr_in from{};
    int from_size = sizeof from;
    const int n = recvfrom(s, data, sizeof data, 0, reinterpret_cast<sockaddr*>(&from), &from_size);
    if (n < kEnvelope + 1 || data[0] != 'S' || data[1] != 'T') continue;
    Lock l(g_mutex);
    if (generation != g_generation) return;
    const uint64_t now = NowMs();
    const bool server = g_have_key && Same(from, g_server) && !std::memcmp(data + 3, g_key, 8);
    if (server && data[2] == 'h' && n == kEnvelope + 8) {
      const uint64_t ms = now - Take<uint64_t>(data + kEnvelope);
      if (ms < 10000) g_status.server_ms = static_cast<int>(ms);
      g_answered = true;
    } else if (server && data[2] == 'r' && g_opponent.id) {
      FromOpponent(data + kEnvelope, n - kEnvelope, 1, now);
    } else if (data[2] == 'L' && g_opponent.id && g_settings.direct && !std::memcmp(data + 3, g_opponent.key, 8)) {
      Opponent& o = g_opponent;
      if (!Same(o.direct, from) && (!o.direct_heard || now - o.direct_heard > kDoubtMs)) o.direct = from;
      if (std::none_of(o.places.begin(), o.places.end(), [&](const sockaddr_in& a) { return Same(a, from); }) && o.places.size() < 6) {
        o.places.push_back(from);  // a router gave the opponent another port for us than for the server
      }
      FromOpponent(data + kEnvelope, n - kEnvelope, 0, now);
    } else {
      if (g_counters.refused++ == 0) Log("ignored a packet from a stranger");
    }
  }
}

// ---- TCP: talking to the server -------------------------------------------------------------------------------
void Tell(const std::string& line) {  // g_mutex is held
  if (g_status.state == State::kOnline && g_outbox.size() < 10000) g_outbox += line + "\n";
}

bool Current(uint32_t generation) {
  Lock l(g_mutex);
  return g_want && g_generation == generation;
}

void ForgetOpponent() {  // g_mutex is held
  g_opponent = {};
  g_was_direct = false;
  g_status.opponent.clear();
  g_status.waiting = g_status.invited = g_status.is_direct = false;
  g_status.opponent_ms = -1;
}

void Heard(const std::vector<std::string>& w, uint32_t generation) {
  Lock l(g_mutex);
  if (generation != g_generation || w.empty()) return;
  if (w[0] == "WAIT") {
    g_status.waiting = true;
    g_status.invited = false;
    g_status.refused.clear();
  } else if (w[0] == "REFUSED" && w.size() == 2) {
    g_status.waiting = false;
    g_status.refused = w[1];
    Trace("!REFUSED %s", w[1].c_str());
  } else if (w[0] == "UNPEER") {
    if (g_opponent.id) Log("the other player left");
    ForgetOpponent();
  } else if (w[0] == "PEER" && w.size() == 6) {
    const uint64_t id = std::strtoull(w[1].c_str(), nullptr, 16);
    char key[8];
    if (!id || w[2].size() > 15 || !ParseKey(w[3], key)) return;
    if (id != g_opponent.id || std::memcmp(key, g_opponent.key, 8)) {
      ForgetOpponent();
      g_opponent.id = id;
      g_opponent.since = NowMs();
      std::memcpy(g_opponent.key, key, 8);
      g_status.opponent = w[2];
      Lock q(g_queue_mutex);
      g_queue.clear();
      Trace("!PEER known");
    }
    for (int i = 4; i < 6; i++) {
      sockaddr_in a;
      if (!ParseAddress(w[i], &a) || (i == 5 && !AtHome(a))) continue;  // 4 = as the server sees it, 5 = as the player says
      auto& places = g_opponent.places;
      if (std::none_of(places.begin(), places.end(), [&](const sockaddr_in& b) { return Same(a, b); }) && places.size() < 6) places.push_back(a);
    }
  } else if (w[0] == "INVITE" && w.size() == 3 && w[2].size() == 120) {
    g_invite_from = std::strtoull(w[1].c_str(), nullptr, 16);
    g_invite = w[2];
    g_status.waiting = false;
    g_status.invited = true;
    Log("invited to a room");
    Trace("!INVITED");
  }
}

struct Line {  // a TCP connection read line by line
  SOCKET s = INVALID_SOCKET;
  std::string in;
  ~Line() { if (s != INVALID_SOCKET) closesocket(s); }
  bool Write(const std::string& text) {
    for (size_t at = 0; at < text.size();) {
      const int n = send(s, text.data() + at, static_cast<int>(text.size() - at), 0);
      if (n <= 0) {
        if (n < 0 && WSAGetLastError() == WSAEWOULDBLOCK) { Sleep(5); continue; }
        return false;
      }
      at += n;
    }
    return true;
  }
  // 1 = a line, 0 = nothing within ms, -1 = closed
  int Read(std::string* line, int ms) {
    const uint64_t end = NowMs() + ms;
    for (;;) {
      if (const size_t e = in.find('\n'); e != std::string::npos) {
        *line = in.substr(0, e);
        in.erase(0, e + 1);
        return 1;
      }
      if (in.size() > 1000) return -1;  // not our server
      const uint64_t now = NowMs();
      const int64_t left = now >= end ? 0 : static_cast<int64_t>(end - now);
      fd_set ready;
      FD_ZERO(&ready);
      FD_SET(s, &ready);
      timeval wait{static_cast<long>(left / 1000), static_cast<long>(left % 1000 * 1000)};
      const int r = select(0, &ready, nullptr, nullptr, &wait);
      if (r < 0) return -1;
      if (!r) return 0;
      char data[512];
      const int n = recv(s, data, sizeof data, 0);
      if (n == 0 || (n < 0 && WSAGetLastError() != WSAEWOULDBLOCK)) return -1;
      if (n > 0) in.append(data, n);
    }
  }
};

// Returns the problem in one word ("" = the line worked and broke off later).
std::string Talk(const Settings& c, uint32_t generation) {
  std::string host = c.server, port = std::to_string(kDefaultPort);
  if (const size_t colon = host.rfind(':'); colon != std::string::npos) {
    port = host.substr(colon + 1);
    host.resize(colon);
  }
  if (host.empty()) return "no_server";
  addrinfo hints{}, *found = nullptr;
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_STREAM;
  if (getaddrinfo(host.c_str(), port.c_str(), &hints, &found) != 0 || !found) return "address";
  sockaddr_in server;
  std::memcpy(&server, found->ai_addr, sizeof server);
  freeaddrinfo(found);

  Line line;
  line.s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (line.s == INVALID_SOCKET) return "network";
  u_long on = 1;
  ioctlsocket(line.s, FIONBIO, &on);
  setsockopt(line.s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<char*>(&on), sizeof on);
  connect(line.s, reinterpret_cast<sockaddr*>(&server), sizeof server);
  fd_set done, failed;
  FD_ZERO(&done);
  FD_ZERO(&failed);
  FD_SET(line.s, &done);
  FD_SET(line.s, &failed);
  timeval wait{6, 0};
  if (select(0, nullptr, &done, &failed, &wait) < 1 || !FD_ISSET(line.s, &done)) return "no_answer";

  std::string text;
  if (!line.Write("STICKTOSS 1 HELLO\n") || line.Read(&text, 6000) != 1) return "no_answer";
  std::vector<std::string> w = Words(text);
  if (w.size() == 2 && w[0] == "NO") return w[1];
  if (w.size() != 3 || w[0] != "WELCOME") return "not_ours";
  std::string token, old_token;
  {
    Lock l(g_mutex);
    if (generation != g_generation) return "";
    token = g_token;
    old_token = g_old_token;
  }
  if (!token.empty()) {
    text = "RESUME " + token;
  } else {
    if (w[2] == "1" && c.password.empty()) return "password";
    char login[256];
    snprintf(login, sizeof login, "LOGIN %s %016llX %016llx %016llx %d ", c.name.c_str(), static_cast<unsigned long long>(c.id),
             static_cast<unsigned long long>(c.build), static_cast<unsigned long long>(c.files), c.direct ? 1 : 0);
    text = login + (w[2] == "1" ? Proof(c.password, w[1]) : std::string("-")) + (old_token.empty() ? "" : " " + old_token);
  }
  if (!line.Write(text + "\n") || line.Read(&text, 6000) != 1) return "no_answer";
  w = Words(text);
  if (w.size() == 2 && w[0] == "NO") {
    if (w[1] == "resume") {  // the server was restarted, or we were away too long: start afresh at once
      Lock l(g_mutex);
      if (generation == g_generation) g_token.clear();
    }
    return w[1];
  }
  sockaddr_in me{};
  int me_size = sizeof me;
  getsockname(line.s, reinterpret_cast<sockaddr*>(&me), &me_size);
  {
    Lock l(g_mutex);
    if (generation != g_generation) return "";
    if (w.size() != 4 || w[0] != "OK" || !ParseKey(w[2], g_key)) return "not_ours";
    const bool back = token == w[1];
    g_have_key = true;
    g_answered = g_answered && back;
    g_old_token.clear();
    g_server = server;
    g_token = w[1];
    g_status.code = w[3];
    g_status.state = State::kOnline;
    g_status.problem.clear();
    g_outbox.clear();
    if (!back) ForgetOpponent();
    if (!g_roster.empty()) Tell("ROSTER " + g_roster);
    if (!g_session.empty()) Tell("ROOM " + g_session);
    if (!g_wanted_code.empty()) Tell("JOIN " + g_wanted_code);
    g_wanted_code.clear();
    sockaddr_in udp{};
    int udp_size = sizeof udp;
    char address[32] = {};
    if (c.direct && getsockname(g_udp, reinterpret_cast<sockaddr*>(&udp), &udp_size) == 0 && udp.sin_port &&
        inet_ntop(AF_INET, &me.sin_addr, address, sizeof address)) {
      Tell(std::string("LAN ") + address + ":" + std::to_string(ntohs(udp.sin_port)));
    }
    Log("%s the server", back ? "back at" : "connected to");
    Trace("!ONLINE code %s", w[3].c_str());
  }
  uint64_t pinged = NowMs(), heard = pinged;
  for (;;) {
    std::string out;
    bool over;
    {
      Lock l(g_mutex);
      over = generation != g_generation;
      if (!over) out.swap(g_outbox);
    }
    if (over) {
      line.Write("BYE\n");
      return "";
    }
    const uint64_t now = NowMs();
    if (now - pinged > 10000) {
      pinged = now;
      out += "PING\n";
    }
    if (now - heard > 30000 || (!out.empty() && !line.Write(out))) return "";
    const int r = line.Read(&text, 50);
    if (r < 0) return "";
    if (r == 1) {
      heard = now;
      Heard(Words(text), generation);
    }
  }
}

void Run() {
  uint32_t failed_generation = 0;
  int tries = 0;
  for (;;) {
    Settings c;
    uint32_t generation;
    bool want;
    {
      Lock l(g_mutex);
      c = g_settings;
      generation = g_generation;
      want = g_want && generation != failed_generation;
    }
    if (!want) {
      Sleep(50);
      tries = 0;
      continue;
    }
    const std::string problem = Talk(c, generation);
    int pause = 0;
    {
      Lock l(g_mutex);
      if (generation != g_generation) continue;
      const bool was_online = g_status.state == State::kOnline;
      g_status.state = State::kConnecting;
      if (problem == "resume") continue;
      tries = was_online ? 0 : tries + 1;
      g_status.problem = problem.empty() ? "lost" : problem;
      // Trying again won't help with these; the player has to change something.
      if (problem == "password" || problem == "server_version" || problem == "slow_down" || problem == "request" ||
          problem == "no_server" || problem == "not_ours") {
        g_status.state = State::kFailed;
        failed_generation = generation;
      }
      pause = std::min(1000 * (1 + 2 * tries), 15000);
      if (was_online || tries == 1) Log("not connected to the server: %s", g_status.problem.c_str());
    }
    for (int i = 0; i < pause / 50 && Current(generation); i++) Sleep(50);
  }
}

SOCKET NewUdp() {
  SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  sockaddr_in any{};
  any.sin_family = AF_INET;  // port 0: Windows picks one. Packets come in only as answers, so no firewall question.
  bind(s, reinterpret_cast<sockaddr*>(&any), sizeof any);
  BOOL off = FALSE;  // "nobody there" from one place must not disturb the others
  DWORD n = 0;
  WSAIoctl(s, _WSAIOW(IOC_VENDOR, 12) /* SIO_UDP_CONNRESET */, &off, sizeof off, nullptr, 0, &n, nullptr, nullptr);
  int size = 256 * 1024;
  setsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<char*>(&size), sizeof size);
  return s;
}

void Reset() {  // g_mutex is held
  g_generation++;
  g_status = {};
  ForgetOpponent();
  if (!g_token.empty()) g_old_token.swap(g_token);  // so the server can replace that sign-in at once
  g_token.clear();
  g_outbox.clear();
  g_wanted_code.clear();
  g_invite.clear();
  g_have_key = false;
  g_server = {};
  if (g_udp != INVALID_SOCKET) closesocket(g_udp);
  g_udp = INVALID_SOCKET;
}

}  // namespace

void Start(const Settings& settings) {
  static std::once_flag once;
  std::call_once(once, [] {
    WSADATA d;
    WSAStartup(MAKEWORD(2, 2), &d);
    std::thread(Run).detach();
  });
  g_bad_line.Set(settings.bad_line);
  Lock l(g_mutex);
  Reset();
  g_settings = settings;
  g_want = true;
  g_status.state = State::kConnecting;
  g_udp = NewUdp();
  std::thread(Udp, g_generation).detach();
}

void Stop() {
  Lock l(g_mutex);
  g_want = false;
  Reset();
}

Status Now() {
  Lock l(g_mutex);
  return g_status;
}
Counters Totals() {
  Lock l(g_mutex);
  return g_counters;
}

void Join(const std::string& text) {
  std::string code;
  for (char ch : text) {
    if (std::isalnum(static_cast<unsigned char>(ch)) && code.size() < 12) code += static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
  }
  Lock l(g_mutex);
  if (code.empty()) return;
  g_status.refused.clear();
  if (g_status.state != State::kOnline) {  // started with a code: as soon as we are online
    g_wanted_code = code;
    return;
  }
  Tell("JOIN " + code);
}
void Leave() {
  Lock l(g_mutex);
  g_wanted_code.clear();
  g_status.refused.clear();
  Tell("LEAVE");
}
void SetRoster(const std::string& text) {
  Lock l(g_mutex);
  if (text == g_roster || text.empty() || text.size() > 64 || text.find_first_of(" \r\n") != std::string::npos) return;
  g_roster = text;
  Tell("ROSTER " + text);
}
void OpenRoom(const std::string& session_hex) {
  Lock l(g_mutex);
  g_session = session_hex;
  Tell("ROOM " + session_hex);
}
bool TakeInvite(uint64_t* host, std::string* session_hex) {
  Lock l(g_mutex);
  if (g_invite.empty()) return false;
  *host = g_invite_from;
  session_hex->swap(g_invite);
  g_invite.clear();
  return true;
}

uint64_t OpponentId() {
  Lock l(g_mutex);
  return g_opponent.id;
}

bool Send(uint16_t from_port, uint16_t to_port, const char* data, int size) {
  if (size < 0 || size > kMaxData) return false;
  char inner[kDataHeader + kMaxData];
  Lock l(g_mutex);
  Opponent& o = g_opponent;
  if (!o.id || g_udp == INVALID_SOCKET) return false;
  inner[0] = 'D';
  Put<uint32_t>(inner + 1, ++o.sent);
  Put<uint16_t>(inner + 5, from_port);
  Put<uint16_t>(inner + 7, to_port);
  std::memcpy(inner + kDataHeader, data, size);
  g_counters.out++;
  g_counters.out_bytes += size;
  const uint64_t now = NowMs();
  const bool direct = DirectWorks(now);
  if (direct) Wrap('L', o.key, inner, kDataHeader + size, o.direct);
  if (!direct || now - o.direct_heard > kDoubtMs) SendRelay(inner, kDataHeader + size);
  return true;
}

bool HasPacket(uint16_t to_port) {
  Lock l(g_queue_mutex);
  return std::any_of(g_queue.begin(), g_queue.end(), [&](const Packet& p) { return p.to_port == to_port; });
}
bool Receive(uint16_t to_port, Packet* packet) {
  Lock l(g_queue_mutex);
  for (auto i = g_queue.begin(); i != g_queue.end(); ++i) {
    if (i->to_port != to_port) continue;
    *packet = std::move(*i);
    g_queue.erase(i);
    return true;
  }
  return false;
}
void WaitForPacket(int ms) {
  std::unique_lock<std::mutex> l(g_queue_mutex);
  g_queue_news.wait_for(l, std::chrono::milliseconds(ms));
}

bool ServerAddress(uint32_t* address, uint16_t* port) {
  Lock l(g_mutex);
  if (g_token.empty() || !g_server.sin_port) return false;
  *address = g_server.sin_addr.s_addr;
  *port = g_server.sin_port;
  return true;
}
std::string FirstLine() {
  Lock l(g_mutex);
  return g_token.empty() ? "" : "STICKTOSS 1 GAME " + g_token + "\n";
}

}  // namespace nhl::netplay::link
