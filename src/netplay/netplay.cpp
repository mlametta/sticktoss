// See netplay.h. Every override falls through to the SDK's own function while netplay is off.

#include "netplay.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <mutex>
#include <random>
#include <set>
#include <thread>
#include <vector>

#include <rex/system/xsocket.h>  // before winsock: its names clash with the Windows macros
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <rex/filesystem.h>
#include <rex/hook.h>
#include <rex/logging/macros.h>
#include <rex/system/kernel_state.h>
#include <rex/system/util/object_table.h>

#include "generated/default/nhllegacy_init.h"
#include "renderer/core/nhl_settings.h"
#include "src/netplay/link.h"

namespace nhl::netplay {

void (*g_trace)(const char* line) = nullptr;

namespace {

// The game never sees a real address. The server and every player have made-up ones from ranges that are never
// used on the internet; the functions below translate them.
constexpr uint32_t kServerAddress = 0xC6336401;  // 198.51.100.1, also in sticktoss_server.py
constexpr uint16_t kDirectoryPort = 42124;       // fixed in the game: EA's "redirector"
constexpr uint16_t kMainPort = 42130;            // named by our answer to it
constexpr uint32_t kPlayerRange = 0xC6120000;    // 198.18.0.0/15
constexpr uint32_t kTitleId = 0x454109EC;
constexpr uint32_t kSessionInfoSize = 60;   // XSESSION_INFO: id 8, address 36, key 16

using GuestFn = void (*)(PPCContext&, uint8_t*);

GuestFn Sdk(const char* name) {
  static HMODULE dll = GetModuleHandleA("rexruntime.dll");
  auto f = reinterpret_cast<GuestFn>(GetProcAddress(dll, name));
  if (!f) REXLOG_ERROR("[netplay] the runtime has no {}", name);
  return f;
}

void Trace(const char* format, ...) {
  if (!g_trace) return;
  char line[1024];
  va_list a;
  va_start(a, format);
  vsnprintf(line, sizeof line, format, a);
  va_end(a);
  g_trace(line);
}

uint8_t* At(uint8_t* base, uint32_t address) { return base + address + REX_PHYS_HOST_OFFSET(address); }

// ---- Settings ------------------------------------------------------------------------------------------
std::atomic<bool> g_on{false};
std::atomic<bool> g_announce{false};     // the game has to be told that we went on or off
std::atomic<bool> g_want_roster{false};  // main thread: work out the roster text, then join g_code
std::mutex g_config_mutex, g_switch_mutex;
Config g_config;
std::string g_code;
std::filesystem::path g_game_root;

std::string Env(const char* name) {
  const char* e = std::getenv(name);
  return e ? e : "";
}

uint64_t RandomId() {  // stands in for the online Xbox id; new at every start, so a copied game folder is no problem
  std::random_device r;
  return 0x0009000000000000ull | ((static_cast<uint64_t>(r()) << 32 | r()) & 0xFFFFFFFFFFFFull);
}
uint32_t VirtualAddress(uint64_t id) {
  const uint32_t a = kPlayerRange | static_cast<uint32_t>((id ^ id >> 24) & 0x1FFFF);
  return (a & 0xFF) == 0 || (a & 0xFF) == 0xFF ? a ^ 0x55 : a;
}

// ---- Same program, same files? ------------------------------------------------------------------------
// Both PCs play the same match by themselves, so everything that decides how a match goes has to be equal:
// the program, the database (ratings, rosters), animations, physics, changed engine tunables. Pictures and
// sounds may differ.
uint64_t Mix(uint64_t h, const char* data, size_t size) {
  for (; size >= 8; data += 8, size -= 8) {
    uint64_t v;
    std::memcpy(&v, data, 8);
    h = (h ^ v) * 0x9E3779B97F4A7C15ull;
    h ^= h >> 32;
  }
  for (; size; data++, size--) h = (h ^ static_cast<uint8_t>(*data)) * 0x100000001B3ull;
  return h ^ h >> 29;
}
uint64_t MixFile(uint64_t h, const std::filesystem::path& file) {
  std::ifstream f(file, std::ios::binary);
  std::vector<char> b(1 << 20);
  while (f) {
    f.read(b.data(), static_cast<std::streamsize>(b.size()));
    h = Mix(h, b.data(), static_cast<size_t>(f.gcount()));
  }
  return h;
}

struct Prints {
  uint64_t build = 0, files = 0;
};
Prints TakePrints(const std::filesystem::path& root) {
  namespace fs = std::filesystem;
  Prints r;
  std::error_code ec;
  wchar_t exe[1024] = {};
  GetModuleFileNameW(nullptr, exe, 1023);
  r.build = MixFile(1, exe) | 1;
  std::map<std::string, fs::path> list;  // sorted by name
  auto add = [&](const fs::path& p) {
    const std::u8string u = fs::relative(p, root, ec).generic_u8string();
    std::string name(u.begin(), u.end());
    std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    list[name] = p;
  };
  for (const char* folder : {"_compiled/db", "_compiled/gamedata", "_compiled/ice"}) {
    for (fs::recursive_directory_iterator i(root / folder, fs::directory_options::skip_permission_denied, ec), end; i != end; i.increment(ec)) {
      if (ec) break;
      if (i->is_regular_file(ec)) add(i->path());
    }
  }
  for (const char* file : {"default.xex", "_compiled/attribdb/physicsattribdb.bin", "_compiled/attribdb/physicsattribdb.opt",
                           "_compiled/attribdb/physicsattribdb.vlt"}) {
    if (fs::exists(root / file, ec)) add(root / file);
  }
  r.files = 2;
  for (const auto& [name, path] : list) r.files = MixFile(Mix(r.files, name.data(), name.size() + 1), path);
  for (const char* archive : {"boot.big", "cache.big", "cacheboot.big", "data0.big", "nocache.big"}) {  // too big to read
    const uint64_t size = fs::file_size(root / archive, ec);
    r.files = Mix(r.files, reinterpret_cast<const char*>(&size), sizeof size);
  }
  const fs::path tunables = rex::filesystem::GetExecutableFolder() / "nhl_tunables.json";
  if (fs::exists(tunables, ec) && fs::file_size(tunables, ec) > 4) r.files = MixFile(r.files, tunables);
  r.files |= 1;
  return r;
}

// ---- Sockets -------------------------------------------------------------------------------------------
SOCKET Native(uint32_t handle) {
  auto s = REX_KERNEL_OBJECTS()->LookupObject<rex::system::XSocket>(handle);
  return s ? static_cast<SOCKET>(s->native_handle()) : INVALID_SOCKET;
}

void SetError(PPCContext& ctx, uint8_t* base, int error) {
  static const GuestFn set = Sdk("__imp__NetDll_WSASetLastError");
  PPCContext c = ctx;
  c.r3.u64 = static_cast<uint32_t>(error);
  set(c, base);
}
void Result(PPCContext& ctx, int32_t value) { ctx.r3.s64 = value; }
void Fail(PPCContext& ctx, uint8_t* base, int error) {
  SetError(ctx, base, error);
  Result(ctx, -1);
}

struct Address {  // host byte order
  uint32_t ip;
  uint16_t port;
};
Address ReadAddress(uint8_t* base, uint32_t p) { return {REX_LOAD_U32(p + 4), static_cast<uint16_t>(REX_LOAD_U16(p + 2))}; }
void WriteAddress(uint8_t* base, uint32_t p, const Address& a) {
  std::memset(At(base, p), 0, 16);
  REX_STORE_U16(p, 2);  // AF_INET
  REX_STORE_U16(p + 2, a.port);
  REX_STORE_U32(p + 4, a.ip);
}

// The game's UDP sockets are never used for real: link.cpp has one socket for everything. They only have a port
// number, by which the packets are told apart. TCP sockets are real; ours is the first line sent on each.
std::mutex g_socket_mutex;
std::map<uint32_t, uint16_t> g_ports;  // UDP handle -> port
std::set<uint32_t> g_first_line;       // TCP handles that haven't sent it yet
bool IsUdp(uint32_t handle) {
  int type = 0, n = sizeof type;
  return getsockopt(Native(handle), SOL_SOCKET, SO_TYPE, reinterpret_cast<char*>(&type), &n) == 0 && type == SOCK_DGRAM;
}
uint16_t PortOf(uint32_t handle) {
  std::lock_guard<std::mutex> l(g_socket_mutex);
  const auto i = g_ports.find(handle);
  return i == g_ports.end() ? 0 : i->second;
}

// Receiving in the background ("overlapped" WSARecvFrom). Requests wait here; the game's own receive thread
// finishes them through WSAWaitForMultipleEvents and WSAGetOverlappedResult.
struct Pending {
  uint32_t handle, buffer, size, from, from_size, overlapped, event;
  uint16_t port;
};
std::mutex g_pending_mutex;
std::vector<Pending> g_pending;
std::atomic<bool> g_wake{false};

// Bytes received, or -1 when nothing (acceptable) is there.
int TryReceive(uint8_t* base, const Pending& p) {
  link::Packet packet;
  while (p.port && link::Receive(p.port, &packet)) {
    const uint32_t n = static_cast<uint32_t>(packet.data.size());
    if (n > p.size) continue;
    std::memcpy(At(base, p.buffer), packet.data.data(), n);
    if (p.from) WriteAddress(base, p.from, {VirtualAddress(link::OpponentId()), packet.from_port});
    if (p.from_size) REX_STORE_U32(p.from_size, 16);
    return static_cast<int>(n);
  }
  return -1;
}

void Forget(uint32_t handle) {
  {
    std::lock_guard<std::mutex> l(g_pending_mutex);
    std::erase_if(g_pending, [&](const Pending& p) { return p.handle == handle; });
  }
  std::lock_guard<std::mutex> l(g_socket_mutex);
  g_ports.erase(handle);
  g_first_line.erase(handle);
}

// ---- Who we are ----------------------------------------------------------------------------------------
void StoreName(uint8_t* base, uint32_t p, uint32_t capacity) {
  const std::string n = Get().name;
  for (uint32_t i = 0; p && i < capacity; i++) {
    REX_STORE_U8(p + i, i + 1 < capacity && i < n.size() ? static_cast<uint8_t>(n[i]) : 0);
  }
}
void StoreXnAddr(uint8_t* base, uint32_t p) {  // XNADDR: address, online address, port, card number, 20 bytes online id
  const uint64_t id = Get().id;
  const uint32_t own = VirtualAddress(id);
  std::memset(At(base, p), 0, 36);
  REX_STORE_U32(p, own);
  REX_STORE_U32(p + 4, own);
  REX_STORE_U16(p + 8, 3074);
  REX_STORE_U8(p + 10, 0x02);
  REX_STORE_U8(p + 11, 0x00);
  REX_STORE_U32(p + 12, static_cast<uint32_t>(id >> 8));
  REX_STORE_U32(p + 32, static_cast<uint32_t>(id));
}
void StoreRandom(uint8_t* base, uint32_t p, uint32_t n) {
  static std::mutex m;
  static std::random_device r;
  std::lock_guard<std::mutex> l(m);
  for (uint32_t i = 0; i < n; i++) REX_STORE_U8(p + i, static_cast<uint8_t>(r()));
}

// ---- Invites --------------------------------------------------------------------------------------------
std::mutex g_invite_mutex;
uint64_t g_invite_host = 0;
std::vector<uint8_t> g_invite;  // XSESSION_INFO of the friend's room

// ---- EA's connection object -----------------------------------------------------------------------------
// sub_825783C0 asks for the console's address with the object's field +340, so the object can be found from
// there. It waits for two things only Xbox Live could tell it.
uint32_t g_connection = 0;
constexpr uint32_t kLiveConnection = 0x02000001, kLiveOn = 0x001510F0, kLiveOff = 0x001510F1;
void HelpConnection(uint8_t* base, uint32_t lr, uint32_t xnaddr) {
  if (lr != 0x825783DC) return;
  const uint32_t o = g_connection = xnaddr - 340;
  if (g_trace) {
    static std::string last;
    char now[200];
    int n = snprintf(now, sizeof now, "connection state %u code %08X flags ", REX_LOAD_U32(o + 400), REX_LOAD_U32(o + 408));
    for (uint32_t i = 472; i < 486; i++) n += snprintf(now + n, sizeof now - n, "%02X", REX_LOAD_U8(o + i));
    if (last != now) Trace("%s", now);
    last = now;
  }
  // State 7 looks up EA's gateway in Xbox's server directory: clear "gateway needed" and it goes on to "online".
  if (REX_LOAD_U32(o + 400) == 7 && REX_LOAD_U8(o + 474)) REX_STORE_U8(o + 474, 0);
  static uint8_t waited = 0;
  const uint8_t waits = REX_LOAD_U8(o + 479);  // waits for "connected to Live"
  if (waits && !waited) REX_KERNEL_STATE()->BroadcastNotification(kLiveConnection, kLiveOn);
  waited = waits;
}

}  // namespace

bool On() { return g_on.load(std::memory_order_relaxed); }

Config Get() {
  std::lock_guard<std::mutex> l(g_config_mutex);
  return g_config;
}

namespace {
std::string CleanName(const std::string& text) {
  std::string name;
  for (char ch : text) {
    if (name.size() < 15 && (std::isalnum(static_cast<unsigned char>(ch)) || ch == '_' || ch == '-')) name += ch;
  }
  return name;
}
}  // namespace

void Init(const std::filesystem::path& game_root) {
  g_game_root = game_root;
  link::g_log = [](const char* line) { REXLOG_INFO("[netplay] {}", line); };
  link::g_trace = [](const char* line) { Trace("%s", line); };
  Config c;
  c.name = CleanName(LoadString("netplay_name", ""));
  c.server = LoadString("netplay_server", "");
  c.password = LoadString("netplay_password", "");
  c.direct = LoadBool("netplay_direct", true);
  bool on = LoadBool("netplay_on", false);
  if (const std::string e = Env("NHL_NETPLAY"); !e.empty()) on = e == "1";
  if (const std::string e = Env("NHL_NETPLAY_SERVER"); !e.empty()) c.server = e;
  if (const std::string e = CleanName(Env("NHL_NETPLAY_NAME")); !e.empty()) c.name = e;
  if (const std::string e = Env("NHL_NETPLAY_PASSWORD"); !e.empty()) c.password = e;
  if (const std::string e = Env("NHL_NETPLAY_DIRECT"); !e.empty()) c.direct = e != "0";
  if (c.name.empty()) c.name = "Player" + std::to_string(100 + std::random_device{}() % 900);
  c.id = RandomId();
  {
    std::lock_guard<std::mutex> l(g_config_mutex);
    g_config = c;
  }
  if (on) GoOnline(c);
  if (const std::string e = Env("NHL_NETPLAY_JOIN"); on && !e.empty()) Join(e);
}

void GoOnline(const Config& wanted) {
  Config c = wanted;
  c.name = CleanName(c.name);
  if (c.name.empty()) c.name = "Player";
  c.id = Get().id;
  {
    std::lock_guard<std::mutex> l(g_config_mutex);
    g_config = c;
  }
  if (!g_on.exchange(true)) {
    g_announce = true;
    REXLOG_INFO("[netplay] on (experimental), player {}", c.name);
  }
  std::thread([c] {
    static std::mutex once;
    static bool done = false;
    static Prints prints;
    std::lock_guard<std::mutex> one(once);
    if (!done) {
      try {
        prints = TakePrints(g_game_root);
      } catch (const std::exception& e) {  // no match without a check: numbers nobody else has
        REXLOG_ERROR("[netplay] can't read the game files: {}", e.what());
        prints = {RandomId(), RandomId()};
      }
      done = true;
    }
    std::lock_guard<std::mutex> l(g_switch_mutex);  // not between GoOffline's two steps
    if (!On()) return;
    link::Settings s;
    s.server = c.server, s.password = c.password, s.name = c.name, s.id = c.id, s.direct = c.direct;
    s.build = prints.build, s.files = prints.files;
    s.bad_line = Env("NHL_NETPLAY_SIM");
    REXLOG_INFO("[netplay] program {:016x}, game files {:016x}", s.build, s.files);
    link::Start(s);
  }).detach();
}

void GoOffline() {
  std::lock_guard<std::mutex> l(g_switch_mutex);
  if (!g_on.exchange(false)) return;
  g_want_roster = false;
  g_announce = true;
  link::Stop();
  REXLOG_INFO("[netplay] off");
}

void Save(const Config& c, bool on) {
  SaveSetting("netplay_name", CleanName(c.name));
  SaveSetting("netplay_server", c.server);
  SaveSetting("netplay_password", c.password);
  SaveSetting("netplay_direct", c.direct ? "1" : "0");
  SaveSetting("netplay_on", on ? "1" : "0");
}

void Join(const std::string& code) {
  std::lock_guard<std::mutex> l(g_config_mutex);
  g_code = code;
  g_want_roster = true;
}

}  // namespace nhl::netplay

using namespace nhl::netplay;

// Starts an override: with netplay off the SDK's function runs instead.
#define NETPLAY_OVERRIDE(NAME)                                  \
  extern "C" REX_FUNC(__imp__##NAME) {                          \
    static const GuestFn sdk = Sdk("__imp__" #NAME);            \
    if (!On()) {                                                \
      sdk(ctx, base);                                           \
      return;                                                   \
    }
#define NETPLAY_END }

// ---- Socket calls ---------------------------------------------------------------------------------------
// Common first argument (r3) = the caller's type; r4 = the socket.

NETPLAY_OVERRIDE(NetDll_connect)
  const Address to = ReadAddress(base, ctx.r5.u32);
  sockaddr_in real{};
  real.sin_family = AF_INET;
  uint32_t ip = 0;
  uint16_t port = 0;
  // Every host name leads to the server's made-up address, EA's statistics collector too: only the two ports we answer.
  if (to.ip != kServerAddress || (to.port != kDirectoryPort && to.port != kMainPort) || !link::ServerAddress(&ip, &port)) {
    Trace("connect refused, port %u", to.port);
    Fail(ctx, base, WSAECONNREFUSED);
    return;
  }
  real.sin_addr.s_addr = ip;
  real.sin_port = port;
  {
    std::lock_guard<std::mutex> l(g_socket_mutex);
    g_first_line.insert(ctx.r4.u32);
  }
  const int r = connect(Native(ctx.r4.u32), reinterpret_cast<sockaddr*>(&real), sizeof real);
  if (r != 0) SetError(ctx, base, WSAGetLastError());
  Result(ctx, r);
NETPLAY_END

NETPLAY_OVERRIDE(NetDll_send)
  const uint32_t handle = ctx.r4.u32;
  const SOCKET s = Native(handle);
  bool first;
  {
    std::lock_guard<std::mutex> l(g_socket_mutex);
    first = g_first_line.contains(handle);
  }
  if (first) {
    const std::string line = link::FirstLine();
    const int n = line.empty() ? -1 : send(s, line.data(), static_cast<int>(line.size()), 0);
    if (n != static_cast<int>(line.size())) {  // not connected yet: the game tries again
      SetError(ctx, base, line.empty() ? WSAECONNRESET : n < 0 ? WSAGetLastError() : WSAECONNRESET);
      Result(ctx, -1);
      return;
    }
    std::lock_guard<std::mutex> l(g_socket_mutex);
    g_first_line.erase(handle);
  }
  const int n = send(s, reinterpret_cast<const char*>(At(base, ctx.r5.u32)), ctx.r6.s32, 0);
  if (n < 0) SetError(ctx, base, WSAGetLastError());
  Result(ctx, n);
NETPLAY_END

NETPLAY_OVERRIDE(NetDll_recv)
  const int n = recv(Native(ctx.r4.u32), reinterpret_cast<char*>(At(base, ctx.r5.u32)), ctx.r6.s32, 0);
  if (n < 0) {
    const int e = WSAGetLastError();
    SetError(ctx, base, e);
    if (e != WSAEWOULDBLOCK) Trace("recv error %d", e);
  }
  Result(ctx, n);
NETPLAY_END

NETPLAY_OVERRIDE(NetDll_bind)
  static std::atomic<uint16_t> any{50000};
  if (IsUdp(ctx.r4.u32)) {
    uint16_t port = ReadAddress(base, ctx.r5.u32).port;
    if (!port) port = any++;
    std::lock_guard<std::mutex> l(g_socket_mutex);
    g_ports[ctx.r4.u32] = port;
  }
  Result(ctx, 0);
NETPLAY_END

NETPLAY_OVERRIDE(NetDll_listen)  // the game never needs a listening TCP port
  Fail(ctx, base, WSAEOPNOTSUPP);
NETPLAY_END

extern "C" REX_FUNC(__imp__NetDll_closesocket) {
  static const GuestFn sdk = Sdk("__imp__NetDll_closesocket");
  Forget(ctx.r4.u32);  // also when we went offline meanwhile
  sdk(ctx, base);
}

// EA's tunnel finds "its" socket by asking every socket for its own port.
NETPLAY_OVERRIDE(NetDll_getsockname)
  Address me{VirtualAddress(Get().id), PortOf(ctx.r4.u32)};
  if (!me.port) {
    sockaddr_in real{};
    int n = sizeof real;
    if (getsockname(Native(ctx.r4.u32), reinterpret_cast<sockaddr*>(&real), &n) != 0) {
      Fail(ctx, base, WSAGetLastError());
      return;
    }
    me.port = ntohs(real.sin_port);
  }
  WriteAddress(base, ctx.r5.u32, me);
  if (ctx.r6.u32) REX_STORE_U32(ctx.r6.u32, 16);
  Result(ctx, 0);
NETPLAY_END

// (caller, socket, data, size, flags, to, to_size)
NETPLAY_OVERRIDE(NetDll_sendto)
  const int size = ctx.r6.s32;
  const uint16_t own_port = PortOf(ctx.r4.u32);
  if (!ctx.r8.u32 || size < 0 || !own_port) {
    Fail(ctx, base, WSAEINVAL);
    return;
  }
  Address to = ReadAddress(base, ctx.r8.u32);
  if (!to.port) to.port = own_port;  // "port 0" = the port the tunnel uses itself
  const uint64_t opponent = link::OpponentId();
  if (!opponent || to.ip != VirtualAddress(opponent)) {
    Trace("sendto refused");
    Fail(ctx, base, WSAEHOSTUNREACH);
    return;
  }
  if (!link::Send(own_port, to.port, reinterpret_cast<const char*>(At(base, ctx.r5.u32)), size)) {
    Trace("sendto failed, %d bytes", size);
    Fail(ctx, base, WSAEMSGSIZE);
    return;
  }
  Result(ctx, size);
NETPLAY_END

// (caller, socket, data, size, flags, from*, from_size*)
NETPLAY_OVERRIDE(NetDll_recvfrom)
  const Pending p{ctx.r4.u32, ctx.r5.u32, ctx.r6.u32, ctx.r8.u32, ctx.r9.u32, 0, 0, PortOf(ctx.r4.u32)};
  const int n = TryReceive(base, p);
  if (n < 0) SetError(ctx, base, WSAEWOULDBLOCK);
  Result(ctx, n);
NETPLAY_END

// (caller, socket, buffers, count, bytes*, flags*, from*, from_size*, overlapped*, completion)
NETPLAY_OVERRIDE(NetDll_WSARecvFrom)
  const uint32_t buffers = ctx.r5.u32, bytes = ctx.r7.u32, overlapped = REX_LOAD_U32(ctx.r1.u32 + 84);
  Pending p{ctx.r4.u32, REX_LOAD_U32(buffers + 4), REX_LOAD_U32(buffers), ctx.r9.u32, ctx.r10.u32, overlapped,
            overlapped ? REX_LOAD_U32(overlapped + 16) : 0, PortOf(ctx.r4.u32)};
  if (!p.port) {
    Fail(ctx, base, WSAENOTSOCK);
    return;
  }
  const int n = TryReceive(base, p);
  if (n >= 0) {
    if (bytes) REX_STORE_U32(bytes, n);
    Result(ctx, 0);
    return;
  }
  if (!overlapped) {
    Fail(ctx, base, WSAEWOULDBLOCK);
    return;
  }
  {
    std::lock_guard<std::mutex> l(g_pending_mutex);
    std::erase_if(g_pending, [&](const Pending& q) { return q.overlapped == overlapped; });
    g_pending.push_back(p);
  }
  REX_STORE_U32(overlapped, ERROR_IO_PENDING);
  Fail(ctx, base, ERROR_IO_PENDING);
NETPLAY_END

// (caller, socket, overlapped*, bytes*, wait, flags*)
NETPLAY_OVERRIDE(NetDll_WSAGetOverlappedResult)
  const uint32_t overlapped = ctx.r5.u32, bytes = ctx.r6.u32;
  std::lock_guard<std::mutex> l(g_pending_mutex);
  for (size_t i = 0; i < g_pending.size(); i++) {
    if (g_pending[i].overlapped != overlapped) continue;
    const int n = TryReceive(base, g_pending[i]);
    if (n < 0) {
      SetError(ctx, base, ERROR_IO_INCOMPLETE);
      Result(ctx, 0);
      return;
    }
    REX_STORE_U32(overlapped, 0);
    REX_STORE_U32(overlapped + 4, n);
    if (bytes) REX_STORE_U32(bytes, n);
    g_pending.erase(g_pending.begin() + i);
    Result(ctx, 1);
    return;
  }
  SetError(ctx, base, ERROR_OPERATION_ABORTED);
  Result(ctx, 0);
NETPLAY_END

NETPLAY_OVERRIDE(NetDll_WSASetEvent)
  g_wake = true;
  sdk(ctx, base);
NETPLAY_END

// (count, events*, all, timeout, alertable). Ends for the game's own "wake up" or for data on a waiting socket.
NETPLAY_OVERRIDE(NetDll_WSAWaitForMultipleEvents)
  const uint32_t count = ctx.r3.u32, events = ctx.r4.u32, timeout = ctx.r6.u32;
  const uint64_t start = GetTickCount64();
  std::vector<Pending> waiting;
  for (;;) {
    if (!On()) {  // went offline while waiting
      sdk(ctx, base);
      return;
    }
    if (g_wake.exchange(false)) {
      Result(ctx, 0);
      return;
    }
    {
      std::lock_guard<std::mutex> l(g_pending_mutex);
      waiting = g_pending;
    }
    for (const Pending& p : waiting) {
      if (!link::HasPacket(p.port)) continue;
      for (uint32_t i = 0; i < count; i++) {
        if (REX_LOAD_U32(events + 4 * i) != p.event) continue;
        Result(ctx, i);
        return;
      }
    }
    link::WaitForPacket(1);
    if (timeout != INFINITE && GetTickCount64() - start >= timeout) {
      Result(ctx, WAIT_TIMEOUT);
      return;
    }
  }
NETPLAY_END

// ---- Xbox network calls ---------------------------------------------------------------------------------
NETPLAY_OVERRIDE(NetDll_XNetGetEthernetLinkStatus)
  Result(ctx, 0x0B);  // cable in, 100 Mbit, full duplex
NETPLAY_END

NETPLAY_OVERRIDE(NetDll_XNetGetTitleXnAddr)
  StoreXnAddr(base, ctx.r4.u32);
  HelpConnection(base, static_cast<uint32_t>(ctx.lr), ctx.r4.u32);
  Result(ctx, 0xE4);  // fixed address, gateway, name server, online
NETPLAY_END

// Every host name is the stand-in server.
NETPLAY_OVERRIDE(NetDll_XNetDnsLookup)
  const uint32_t answer = ctx.r6.u32;
  sdk(ctx, base);
  if (const uint32_t dns = answer ? REX_LOAD_U32(answer) : 0) {
    REX_STORE_U32(dns + 4, 1);  // one address
    REX_STORE_U32(dns + 8, kServerAddress);
    REX_STORE_U32(dns, 0);  // done
  }
NETPLAY_END

NETPLAY_OVERRIDE(NetDll_XNetRandom)
  StoreRandom(base, ctx.r4.u32, ctx.r5.u32);
  Result(ctx, 0);
NETPLAY_END

NETPLAY_OVERRIDE(NetDll_XNetCreateKey)
  StoreRandom(base, ctx.r4.u32, 8);
  StoreRandom(base, ctx.r5.u32, 16);
  REX_STORE_U8(ctx.r4.u32, 0x80);
  Result(ctx, 0);
NETPLAY_END

NETPLAY_OVERRIDE(NetDll_XNetRegisterKey)
  Result(ctx, 0);
NETPLAY_END

// (caller, xnaddr*, key id*, address*): the plain address is inside the Xbox address.
NETPLAY_OVERRIDE(NetDll_XNetXnAddrToInAddr)
  const uint64_t opponent = link::OpponentId();
  const uint32_t address = REX_LOAD_U32(ctx.r4.u32);
  if (address != VirtualAddress(Get().id) && (!opponent || address != VirtualAddress(opponent))) {  // the game asks for itself too
    Trace("unknown player %08X, ours %08X, opponent's %08X", address, VirtualAddress(Get().id), opponent ? VirtualAddress(opponent) : 0);
    Result(ctx, WSAEINVAL);
    return;
  }
  REX_STORE_U32(ctx.r6.u32, address);
  Result(ctx, 0);
NETPLAY_END

NETPLAY_OVERRIDE(NetDll_XNetConnect)
  Result(ctx, 0);
NETPLAY_END

NETPLAY_OVERRIDE(NetDll_XNetGetConnectStatus)
  Result(ctx, 2);  // connected
NETPLAY_END

// ---- Signed in ------------------------------------------------------------------------------------------
NETPLAY_OVERRIDE(XamUserGetSigninState)
  const uint32_t user = ctx.r3.u32;
  sdk(ctx, base);
  if (user == 0) Result(ctx, 2);  // signed in to Live
NETPLAY_END

NETPLAY_OVERRIDE(XamUserGetSigninInfo)
  const uint32_t user = ctx.r3.u32, flags = ctx.r4.u32, info = ctx.r5.u32;
  sdk(ctx, base);
  if (user != 0 || !info) return;
  REX_STORE_U32(info + 12, 2);
  if (flags == 1) REX_STORE_U64(info, Get().id);  // the online id
  StoreName(base, info + 24, 16);
NETPLAY_END

NETPLAY_OVERRIDE(XamUserGetName)
  const uint32_t user = ctx.r3.u32, name = ctx.r4.u32, size = ctx.r5.u32;
  sdk(ctx, base);
  if (user == 0) StoreName(base, name, size < 16 ? size : 16);
NETPLAY_END

NETPLAY_OVERRIDE(XamUserGetXUID)
  const uint32_t user = ctx.r3.u32, kind = ctx.r4.u32, id = ctx.r5.u32;
  sdk(ctx, base);
  if (user != 0 || !id || kind == 1) return;  // 1 = the offline id: it names the save folder, leave it
  REX_STORE_U64(id, Get().id);
  Result(ctx, 0);
NETPLAY_END

NETPLAY_OVERRIDE(XamUserCheckPrivilege)
  const uint32_t answer = ctx.r5.u32;
  sdk(ctx, base);
  if (answer) REX_STORE_U32(answer, 1);
NETPLAY_END

// (app, message, overlapped*, buffer, size)
NETPLAY_OVERRIDE(XMsgStartIORequest)
  const uint32_t app = ctx.r3.u32, message = ctx.r4.u32, overlapped = ctx.r5.u32, buffer = ctx.r6.u32;
  if (app == 0xFB && message == 0xB0010) {  // XSessionCreate: the SDK leaves the session empty
    const uint32_t flags = REX_LOAD_U32(buffer + 4), info = REX_LOAD_U32(buffer + 20), nonce = REX_LOAD_U32(buffer + 24);
    if ((flags & 1) && info && nonce) {  // we are the host
      StoreRandom(base, info, 8);
      REX_STORE_U8(info, 0x80);
      StoreXnAddr(base, info + 8);
      StoreRandom(base, info + 44, 16);
      StoreRandom(base, nonce, 8);
      std::string hex;
      for (uint32_t i = 0; i < kSessionInfoSize; i++) {
        char two[3];
        snprintf(two, sizeof two, "%02X", REX_LOAD_U8(info + i));
        hex += two;
      }
      link::OpenRoom(hex);
      Trace("!ROOM made");
    }
  }
  if (app == 0xFC && message == 0x5000F && g_connection) {
    // The Live ticket for EA's server (sub_82577B50 reads it from the pointer at +76). Our server ignores it.
    static const char kTicket[] = "STICKTOSS-LOCAL-TICKET";
    if (const uint32_t t = REX_LOAD_U32(g_connection + 76)) std::memcpy(At(base, t), kTicket, sizeof kTicket);
    REX_KERNEL_STATE()->CompleteOverlappedImmediate(overlapped, 0);
    Result(ctx, ERROR_IO_PENDING);
    return;
  }
  sdk(ctx, base);
NETPLAY_END

// The game's checksum text of the rosters it has loaded (sub_82A08100 writes 55 letters): equal on both sides or no
// match. The game asks for it itself when the online menu opens; for a player who joins from the main menu we do.
std::atomic<uint32_t> g_calls{0};
REX_EXTERN(__imp__sub_82A08100);
extern "C" REX_FUNC(sub_82A08100) {
  const uint32_t text = ctx.r4.u32;
  __imp__sub_82A08100(ctx, base);
  if (!On()) return;
  std::string roster;
  for (uint32_t i = 0; i < 64; i++) {
    const char ch = static_cast<char>(REX_LOAD_U8(text + i));
    if (!std::isalnum(static_cast<unsigned char>(ch))) break;
    roster += ch;
  }
  link::SetRoster(roster);
}
static void ReadRoster(PPCContext& ctx, uint8_t* base) {
  const uint32_t library = REX_LOAD_U32(0x83D90000u + 15068);  // the database library, its main part, the database
  const uint32_t part = library ? REX_LOAD_U32(library) : 0;
  if (!part || !REX_LOAD_U32(part + 8)) return;
  PPCContext c = ctx;  // a call of our own, further down on this thread's stack
  c.r1.u32 = (ctx.r1.u32 - 0x400) & ~15u;
  REX_STORE_U32(c.r1.u32, ctx.r1.u32);
  c.r3.u64 = REX_LOAD_U32(0x83BD0000u + 29344);
  c.r4.u64 = c.r1.u32 + 0x100;
  c.r5.u64 = 64;
  sub_82A08100(c, base);
}

// XNotifyGetNext(listener, id, id*, value*), without old news: EA's connection object reads its "connected to Live"
// notices only once it is online, so a "not connected" from an earlier Go offline would still be waiting there and
// end the sign-in.
static void NextNotice(PPCContext& ctx, uint8_t* base) {
  static const GuestFn sdk = Sdk("__imp__XNotifyGetNext");
  static std::atomic<bool> was_on{false};
  const bool on = On();
  if (on) was_on = true;
  const auto r3 = ctx.r3, r4 = ctx.r4, r5 = ctx.r5, r6 = ctx.r6;
  for (;;) {
    sdk(ctx, base);
    if (!ctx.r3.u32 || !was_on || !r5.u32 || !r6.u32 || REX_LOAD_U32(r5.u32) != kLiveConnection ||
        REX_LOAD_U32(r6.u32) != (on ? kLiveOff : kLiveOn)) {
      return;
    }
    Trace("old notice dropped: %08X", REX_LOAD_U32(r6.u32));
    ctx.r3 = r3, ctx.r4 = r4, ctx.r5 = r5, ctx.r6 = r6;
  }
}

extern "C" REX_FUNC(__imp__XNotifyGetNext) {
  g_calls++;
  if (!On()) {
    if (g_calls > 600 && g_announce.exchange(false)) {
      REX_KERNEL_STATE()->BroadcastNotification(kLiveConnection, kLiveOff);  // no longer connected to Live
      REX_KERNEL_STATE()->BroadcastNotification(0x0000000A, 1);           // sign-in changed
    }
    NextNotice(ctx, base);
    return;
  }
  auto* k = REX_KERNEL_STATE();
  if (g_calls > 600 && g_announce.exchange(false)) {  // the game is listening by now
    k->BroadcastNotification(0x0000000A, 1);           // sign-in changed
    k->BroadcastNotification(0x02000003, 1);           // network cable in
    k->BroadcastNotification(kLiveConnection, kLiveOn);  // connected to Live
  }
  if (g_calls > 600 && link::Now().state == link::State::kOnline && g_want_roster.exchange(false)) {
    ReadRoster(ctx, base);
    std::lock_guard<std::mutex> l(g_config_mutex);
    link::Join(g_code);
  }
  std::string session;
  uint64_t host = 0;
  if (link::TakeInvite(&host, &session) && session.size() == 2 * kSessionInfoSize) {
    {
      std::lock_guard<std::mutex> l(g_invite_mutex);
      g_invite_host = host;
      g_invite.clear();
      for (uint32_t i = 0; i < kSessionInfoSize; i++) {
        g_invite.push_back(static_cast<uint8_t>(std::strtoul(session.substr(2 * i, 2).c_str(), nullptr, 16)));
      }
    }
    k->BroadcastNotification(0x02000002, 0);  // "invite accepted"
  }
  NextNotice(ctx, base);
NETPLAY_END

// ---- Game functions -------------------------------------------------------------------------------------
#define NETPLAY_GAME_FUNCTION(NAME)      \
  REX_EXTERN(__imp__##NAME);             \
  extern "C" REX_FUNC(NAME)

// XInviteGetAcceptedInfo(user, XINVITE_INFO*)
NETPLAY_GAME_FUNCTION(sub_830D74C0) {
  std::unique_lock<std::mutex> l(g_invite_mutex);
  if (!On() || g_invite.size() != kSessionInfoSize) {
    l.unlock();
    __imp__sub_830D74C0(ctx, base);
    return;
  }
  const uint32_t o = ctx.r4.u32;
  REX_STORE_U64(o, Get().id);
  REX_STORE_U64(o + 8, g_invite_host);
  REX_STORE_U32(o + 16, kTitleId);
  std::memcpy(At(base, o + 20), g_invite.data(), kSessionInfoSize);
  REX_STORE_U32(o + 80, 1);
  Result(ctx, 0);
}

// "Does the server have a newer roster / tuning file?": our server has none, the files on disk are current.
NETPLAY_GAME_FUNCTION(sub_831E74F8) {
  __imp__sub_831E74F8(ctx, base);
  if (On()) Result(ctx, 1);
}
NETPLAY_GAME_FUNCTION(sub_831EB378) {
  __imp__sub_831EB378(ctx, base);
  if (On()) Result(ctx, 1);
}
NETPLAY_GAME_FUNCTION(sub_831443E8) {
  __imp__sub_831443E8(ctx, base);
  if (On()) Result(ctx, 0);
}
