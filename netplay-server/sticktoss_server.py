#!/usr/bin/env python3
"""Sticktoss online play: the meeting point for two players. EXPERIMENTAL.

Players connect outward to this server, so nobody but its owner opens a port. It does three things:
  - rooms: every player gets a code; a friend who types that code is brought into the player's game room;
  - the stand-in for EA's game server ("Blaze") that the game itself wants to talk to;
  - a relay for the match packets, for players whose routers don't allow a direct link.

One port, TCP and UDP (default 42130). Python 3.9 or newer, no other packages.

  python3 sticktoss_server.py [--bind 0.0.0.0] [--port 42130] [--debug]
  STICKTOSS_PASSWORD=...   players must enter this server password (recommended)

TCP connections start with one line, "STICKTOSS 1 HELLO" or "STICKTOSS 1 GAME <token>"; anything else is dropped.
  HELLO = the player's own line to us, text, one command per line:
    <- WELCOME nonce password_needed
    -> LOGIN name id build files direct proof [old_token]
                                                 (proof = HMAC-SHA256(password, nonce), "-" without a password)
       or RESUME token                           (the line broke off and is back)
    <- OK token udp_key code        or NO reason (then closed)
    -> ROSTER text | ROOM session_info | JOIN code | LEAVE | LAN address:port | PING | BYE
    <- WAIT host_name | REFUSED reason | PEER id name link_key public_address lan_address | INVITE id session_info
       UNPEER reason | PONG
  GAME = EA's binary protocol from here on. The token was handed out by OK, so only players who passed the
         password check ever reach the decoder.
UDP packets: "ST", a kind, an 8-byte key, the rest:
  H = "I'm here" (answered with h, same size; also tells us the player's public address)
  R = for the other player: passed on as r with the receiver's key. L = direct link, never seen here.

Privacy: addresses are never written to the log. Players in the same room learn each other's address when both
allow a direct link (needed for it); otherwise only this server knows them.
"""
import argparse, asyncio, hashlib, hmac, os, re, secrets, struct, sys, time

VERSION = 1
CODE_LETTERS = "23456789ABCDEFGHJKMNPQRSTUVWXYZ"  # no 0/O, 1/I/L
MAX_SESSIONS = 200       # players at once
MAX_PER_ADDRESS = 24     # TCP connections from one address (a game uses 2-3)
MAX_PLAYERS_PER_ADDRESS = 8
MAX_WAITING = 100        # connections from everywhere that haven't signed in yet; a real player needs under a second
MAX_MESSAGE = 32 * 1024  # bytes in one message from a game (the biggest seen: 3 KB)
FIRST_LINE_S = 10
IDLE_S = 90              # the player's line sends PING every 10 s
GAME_IDLE_S = 180        # the game pings every 20 s
GRACE_S = 10             # a broken game connection may come back within this time ...
SESSION_GRACE_S = 60     # ... and the player's own line within this one
INVITE_AFTER_S = 6       # the host's game finishes opening the room first
LEAVE_NEWS_S = 2         # see Room.leave
RELAY_PACKETS_S = 400    # a match sends about 30 a second each way
DEBUG = False


def log(*a):
    print(time.strftime("%Y-%m-%d %H:%M:%S"), *a, flush=True)


def debug(*a):
    if DEBUG:
        log("  ", *a)


# ---- EA's message format (TDF) --------------------------------------------------------------------------
# Python values: int, str, bytes, list, tuple (object id), dict = struct, Map([(k, v), ...]) = map,
# U(member, value) = union.
class Map(list):
    pass


class U:
    def __init__(self, member, value):
        self.m, self.v = member, value

    def __repr__(self):
        return f"U({self.m}, {self.v})"


class T(int):  # time value
    pass


class Bad(ValueError):
    pass


UNION_LISTS = {"HNET"}  # a list of unions that is marked as a list of structs


def tag_text(b):
    v = int.from_bytes(b, "big")
    return "".join(chr(((v >> s) & 63) + 32) for s in (18, 12, 6, 0)).strip()


def tag_bytes(t):
    v = 0
    for c in t.ljust(4):
        v = (v << 6) | ((ord(c) - 32) & 63)
    return v.to_bytes(3, "big")


class Reader:
    """Decodes one message from outside: every read is checked against the end, depth and number size are limited."""

    def __init__(self, data):
        self.b, self.i = data, 0

    def byte(self):
        if self.i >= len(self.b):
            raise Bad("cut off")
        self.i += 1
        return self.b[self.i - 1]

    def take(self, n):
        if n < 0 or n > len(self.b) - self.i:
            raise Bad("cut off")
        self.i += n
        return self.b[self.i - n:self.i]

    def number(self):
        c = self.byte()
        negative, v, shift = c & 0x40, c & 0x3F, 6
        while c & 0x80:
            c = self.byte()
            v |= (c & 0x7F) << shift
            shift += 7
            if shift > 76:
                raise Bad("number too long")
        return -v if negative else v

    def count(self):
        n = self.number()
        if n < 0 or n > len(self.b) - self.i:  # every item takes at least one byte
            raise Bad("list too long")
        return n

    def value(self, kind, depth):
        if depth > 12:
            raise Bad("too deep")
        if kind == 0:
            return self.number()
        if kind == 1:
            n = self.count()
            return self.take(n)[:-1].decode("latin1")
        if kind == 2:
            return self.take(self.count())
        if kind == 3:
            return self.struct(depth + 1)
        if kind == 4:
            k = self.byte()
            return [self.value(k, depth + 1) for _ in range(self.count())]
        if kind == 5:
            k, v = self.byte(), self.byte()
            return Map((self.value(k, depth + 1), self.value(v, depth + 1)) for _ in range(self.count()))
        if kind == 6:
            m = self.byte()
            if m == 127:
                return U(127, None)
            self.take(3)
            return U(m, self.value(self.byte(), depth + 1))
        if kind == 7:
            return [self.number() for _ in range(self.count())]
        if kind in (8, 9):
            return tuple(self.number() for _ in range(kind - 6))
        if kind == 10:
            return self.take(4)
        if kind == 11:
            return T(self.number())
        raise Bad(f"unknown kind {kind}")

    def struct(self, depth=0):
        if depth > 12:
            raise Bad("too deep")
        r = {}
        while self.i < len(self.b) and self.b[self.i] != 0:
            t = tag_text(self.take(3))
            kind = self.byte()
            if t in UNION_LISTS and kind == 4:  # each item = member number, then the fields themselves
                self.byte()
                r[t] = [U(self.byte(), self.struct(depth + 1)) for _ in range(self.count())]
            else:
                r[t] = self.value(kind, depth)
        self.i += 1
        return r


def number(v):
    negative, v = v < 0, abs(v)
    o = [(v & 0x3F) | (0x40 if negative else 0)]
    v >>= 6
    while v:
        o[-1] |= 0x80
        o.append(v & 0x7F)
        v >>= 7
    return bytes(o)


def kind_of(v):
    if isinstance(v, T):
        return 11
    if isinstance(v, int):
        return 0
    for c, k in ((str, 1), (bytes, 2), (dict, 3), (Map, 5), (list, 4), (U, 6)):
        if isinstance(v, c):
            return k
    if isinstance(v, tuple):
        return 6 + len(v)
    raise TypeError(repr(v))


def encode_value(v):
    k = kind_of(v)
    if k in (0, 11):
        return number(int(v))
    if k == 1:
        s = v.encode("latin1", "replace") + b"\0"
        return number(len(s)) + s
    if k == 2:
        return number(len(v)) + v
    if k == 3:
        return encode(v) + b"\0"
    if k == 4 and isinstance(v[0], U):
        return b"\x03" + number(len(v)) + b"".join(bytes([x.m]) + encode(x.v) + b"\0" for x in v)
    if k == 4:
        return bytes([kind_of(v[0])]) + number(len(v)) + b"".join(map(encode_value, v))
    if k == 5:
        return (bytes([kind_of(v[0][0]), kind_of(v[0][1])]) + number(len(v)) +
                b"".join(encode_value(a) + encode_value(b) for a, b in v))
    if k == 6:
        if v.m == 127:
            return b"\x7f"
        return bytes([v.m]) + tag_bytes("VALU") + bytes([kind_of(v.v)]) + encode_value(v.v)
    return b"".join(number(x) for x in v)


def encode(d):
    o = b""
    for t in sorted(d, key=tag_bytes):
        v = d[t]
        if v is None or (isinstance(v, list) and not v):  # empty list or map = default
            continue
        o += tag_bytes(t) + bytes([kind_of(v)]) + encode_value(v)
    return o


# ---- What we answer to the game's questions ----------------------------------------------------------------
ENGLISH = 0x656E5553  # "enUS"
GAME_SERVER = "198.51.100.1"  # a made-up address: the game's network layer replaces it by ours
SERVICE = "nhl-2016-xbl2"
NAMES = {(5, 1): "getServerInstance", (1, 0xAA): "xboxLogin", (1, 0x46): "logout", (9, 1): "fetchClientConfig",
         (9, 2): "ping", (9, 7): "preAuth", (9, 8): "postAuth", (0x7802, 0xC): "lookupUser",
         (0x7802, 0x14): "updateNetworkInfo", (0x7802, 0x23): "resumeSession", (4, 1): "createGame",
         (4, 2): "destroyGame", (4, 3): "advanceGameState", (4, 4): "setGameSettings", (4, 7): "setGameAttributes",
         (4, 8): "setPlayerAttributes", (4, 9): "joinGame", (4, 0xB): "removePlayer", (4, 0xF): "finalizeGameCreation",
         (4, 0x1A): "updateGameSession", (4, 0x1D): "updateMeshConnection"}
# The game looks up these groups and settings by name and crashes when one is missing.
# Not O_SG_QMSG (quick match): the game builds that one itself and crashes when it is sent.
GROUPS = {"O_SG_TCKR": {"DEFAULT": ["O_TKfilter", "O_TKsport", "O_TKfriend"]},
          "O_SG_USER": {"UACCT": ["O_SPAMEA", "O_SPAMPART"], "UGEN": ["O_EGstat"]},
          "O_SG_SYSS": {}, "O_SG_LCKR": {}, "O_SG_NRAD": {}}
SETTINGS = sorted({x for v in GROUPS.values() for w in v.values() for x in w})
TEXT = {"SDB_EA_ACCT_WELCOME_BACK_HEADER": "Welcome",
        "SDB_ORIGIN_ACCT_WELCOME_BACK_BODY": "Connected to the sticktoss server.",
        "SDB_CONTINUE": "Continue", "SDB_BACK": "Back"}
FORCED_SETTINGS = {}  # tests only: changes the match settings of every new room, e.g. {"PeriodLength": "1"}


def merge(a, b):
    d = dict(a or [])
    d.update(b or [])
    if len(d) > 200 or sum(len(str(x)) for i in d.items() for x in i) > MAX_MESSAGE:  # a room has about 20 settings
        raise Bad("too many settings")
    return Map(d.items())


class Player:
    """One player: their own line to us, their game's connection, and the partner they share a room with."""
    count = 0

    def __init__(self, name, xuid, build, files, direct):
        Player.count += 1
        self.id = 1000 + Player.count  # the id the games use
        self.name, self.xuid, self.build, self.files, self.direct = name, xuid, build, files, direct
        self.token, self.udp_key = secrets.token_hex(16), secrets.token_bytes(8)
        self.code = ""
        self.address = ""         # only to count players per address
        self.roster = ""
        self.line = None          # their text connection
        self.gone_timer = None
        self.partner = None
        self.link_key = ""
        self.joining = False      # typed a code, not invited yet
        self.session_info = ""
        self.udp = None           # public address, seen on their UDP packets
        self.lan = "-"
        self.budget, self.budget_at = RELAY_PACKETS_S, time.monotonic()
        self.tries = []           # times of recent JOINs
        # their game
        self.game = None          # connection
        self.game_timer = None
        self.signed_in = False
        self.net, self.hardware, self.service = U(127, None), 0, SERVICE
        self.settings = {"FirstTimeFlag": "0"}  # what the game stores on the server; "0" = welcome pages were seen
        self.room = None

    def say(self, *words):
        if self.line:
            send(self.line, (" ".join(words) + "\n").encode("ascii", "replace"))

    def notify(self, component, command, d):
        if self.game:
            self.game.notify(component, command, d)

    def identity(self):
        return {"AID": self.id, "ALOC": ENGLISH, "EXBB": b"", "EXID": self.xuid, "ID": self.id, "NAME": self.name, "ORIG": 0}

    def network(self):
        return {"ADDR": self.net, "BPS": "local", "CTY": "US", "HWFG": self.hardware,
                "QDAT": {"DBPS": 10000000, "NATT": 0, "UBPS": 10000000}, "PSLM": [10]}


class Seat:
    def __init__(self, player, number, r):
        self.player, self.number = player, number
        self.state, self.attributes, self.team, self.type = 2, r.get("PATT"), r.get("TIDX", 0xFFFF), r.get("SLOT", 0)


class Room:
    """The game's own room ("game" in EA's words): two seats, both games talk to each other directly."""
    count = 0

    def __init__(self, server, host, r):
        Room.count += 1
        self.id, self.server, self.host, self.r = Room.count, server, host, r
        self.seats, self.links = [], set()
        self.state, self.nonce, self.session = 1, b"", b""
        self.opened = 0.0

    def data(self):
        r, h = self.r, self.host
        return {"ADMN": [h.id], "ATTR": r.get("ATTR"), "CAP": r.get("PCAP"), "GID": self.id, "GNAM": r.get("GNAM", ""),
                "GPVH": 1, "GSET": r.get("GSET", 0), "GSID": self.id, "GSTA": self.state, "GTYP": r.get("GTYP", ""),
                "GURL": r.get("GURL", ""), "HNET": r.get("HNET"), "HSES": h.id, "IGNO": r.get("IGNO", 0),
                "MATR": r.get("MATR"), "MCAP": r.get("PMAX", 2), "NQOS": {"DBPS": 0, "NATT": 0, "UBPS": 0},
                "NRES": r.get("NRES", 0), "NTOP": r.get("NTOP", 0), "PGID": r.get("PGID", ""), "PGSR": r.get("PGSC", b""),
                "PHST": {"HPID": h.id, "HSLT": 0}, "PRES": r.get("PRES", 1), "PSAS": "local", "QCAP": r.get("QCAP", 0),
                "SEED": 123456 + self.id, "TCAP": r.get("TCAP", 0), "THST": {"HPID": h.id, "HSLT": 0}, "TIDS": r.get("TIDS"),
                "UUID": "sticktoss-%d" % self.id, "VOIP": r.get("VOIP", 0), "VSTR": r.get("VSTR", ""),
                "XNNC": self.nonce, "XSES": self.session}

    def seat_data(self, s):
        p = s.player
        return {"BLOB": b"", "EXID": p.xuid, "GID": self.id, "LOC": ENGLISH, "NAME": p.name, "PATT": s.attributes,
                "PID": p.id, "PNET": p.net, "SID": s.number, "SLOT": s.type, "STAT": s.state, "TIDX": s.team,
                "TIME": int(time.time() * 1000000), "UGID": (0, 0, 0), "UID": p.id}

    def sit(self, player, r):
        used = {s.number for s in self.seats}
        seat = Seat(player, 0 if 0 not in used else 1, r)
        self.seats.append(seat)
        player.room = self
        return seat

    def tell_all(self, command, d):
        for s in list(self.seats):
            s.player.notify(4, command, d)

    def leave(self, player_id, context, reason):
        d = {"CNTX": context, "GID": self.id, "PID": player_id, "REAS": reason}
        rest = [s for s in self.seats if s.player.id != player_id]
        for s in self.seats:
            if s.player.id == player_id:
                s.player.notify(4, 0x28, d)
                s.player.room = None

        def news():
            for s in rest:
                if s in self.seats:
                    s.player.notify(4, 0x28, d)
        # Left by choice (6), usually at the final horn: the other game may still be a moment behind and would
        # report a lost connection, so it hears about it a little later.
        if reason == 6 and rest:
            asyncio.get_running_loop().call_later(LEAVE_NEWS_S, news)
        else:
            news()
        self.seats = rest
        if not rest:
            self.server.rooms.pop(self.id, None)

    def close(self, reason):
        self.tell_all(0x10, {"GID": self.id, "REAS": reason})
        for s in self.seats:
            s.player.room = None
        self.seats = []
        self.server.rooms.pop(self.id, None)

    def connected(self, seat):
        seat.state = 4
        self.tell_all(0x74, {"GID": self.id, "PID": seat.player.id, "STAT": 4})
        self.tell_all(0x1E, {"GID": self.id, "PID": seat.player.id})


class GameLine:
    """The game's own connection (EA's protocol). While we answer a question, news for the same game waits."""

    def __init__(self, server, player, reader, writer):
        self.server, self.player, self.reader, self.writer = server, player, reader, writer
        self.after = None

    def frame(self, component, command, kind, n, d):
        b = encode(d)
        big = len(b) > 0xFFFF
        h = struct.pack(">HHHHB", len(b) & 0xFFFF, component, command, 0, kind << 4)
        h += (n | (0x100000 if big else 0)).to_bytes(3, "big")
        if big:
            h += (len(b) >> 16).to_bytes(2, "big")
        send(self.writer, h + b)

    def notify(self, component, command, d):
        if self.after is not None:
            self.after.append((component, command, d))
            return
        debug(self.player.name, f"<- news {component:X}/{command:X}", d)
        self.frame(component, command, 2, 0, d)

    async def run(self):
        while True:
            h = await asyncio.wait_for(self.reader.readexactly(12), GAME_IDLE_S)
            size, component, command, _error = struct.unpack(">HHHH", h[:8])
            kind, n = h[8] >> 4, int.from_bytes(h[9:12], "big")
            if n & 0x100000:
                size |= int.from_bytes(await asyncio.wait_for(self.reader.readexactly(2), FIRST_LINE_S), "big") << 16
            if size > MAX_MESSAGE:
                raise Bad(f"message of {size} bytes")
            data = await asyncio.wait_for(self.reader.readexactly(size), FIRST_LINE_S)
            if kind != 0:
                continue
            try:
                r = Reader(data).struct()
            except Bad as e:  # some reports use a layout we don't know; the game doesn't mind an empty answer
                debug(self.player.name, f"can't read {component:X}/{command:X}: {e}")
                r = {}
            debug(self.player.name, f"-> {component:X}/{command:X} {NAMES.get((component, command), '')}", r)
            self.after = []
            try:
                a = self.answer(component, command, r)
            finally:
                news, self.after = self.after, None
            debug(self.player.name, "   answer", "(empty, not known)" if a is None else a)
            self.frame(component, command, 1, n & 0xFFFFF, a or {})
            for m in news:
                self.notify(*m)

    def answer(self, component, command, r):
        k, p, now = (component, command), self.player, int(time.time())
        if k == (5, 1):
            ip = int.from_bytes(bytes(map(int, GAME_SERVER.split("."))), "big")
            return {"ADDR": U(0, {"HOST": GAME_SERVER, "IP": ip, "PORT": 42130}), "SECU": 0, "XDNS": 0}
        if k == (9, 7):
            client = r.get("CDAT")
            service = client.get("SVCN") if isinstance(client, dict) else ""
            p.service = service if isinstance(service, str) and 0 < len(service) < 40 else SERVICE
            conf = [("connIdleTimeout", "120s"), ("defaultRequestTimeout", "80s"), ("pingPeriod", "20s"),
                    ("voipHeadsetUpdateRate", "1000"), ("xlspConnectionIdleTimeout", "300")]
            return {"ASRC": "303107", "CIDS": [1, 4, 5, 7, 9, 10, 11, 12, 13, 15, 21, 25, 28, 2249, 2250, 2251, 2262, 2268, 30722],
                    "CONF": {"CONF": Map(conf)}, "ESRC": p.service, "INST": p.service, "MINR": 0, "NASP": "cem_ea_id",
                    "PILD": "", "PLAT": "xbl2",
                    # No test server named here: with one, the game's line test never ends and rooms are refused.
                    "QOSS": {"BWPS": {"PSA": "", "PSP": 0, "SNA": ""}, "LNP": 0, "SVID": 1161889797},
                    "RSRC": "303107", "SVER": "Sticktoss"}
        if k == (1, 0xAA):
            if r.get("XUID") != p.xuid:
                raise Bad("signed in as somebody else")
            p.signed_in = True
            session = {"BUID": p.id, "FRST": 0, "KEY": "local-%d" % p.id, "LLOG": now, "MAIL": "",
                       "PDTL": {"DSNM": p.name, "LAST": now, "PID": p.id, "PLAT": 1, "STAS": 2, "XREF": p.xuid}, "UID": p.id}
            self.notify(0x7802, 2, {"DATA": p.network(), "USER": p.identity()})
            self.notify(0x7802, 8, {"ALOC": ENGLISH, "BUID": p.id, "DSNM": p.name, "FRST": 0, "KEY": "local-%d" % p.id,
                                    "LAST": now, "LLOG": now, "MAIL": "", "PID": p.id, "PLAT": 1, "UID": p.id, "XREF": p.xuid})
            return {"AGUP": 0, "ANON": 0, "NTOS": 0, "SESS": session, "SPAM": 1, "UNDR": 0}
        if k == (9, 2):
            return {"STIM": now}
        if k == (0x7802, 0x23):  # the connection broke off and is back: the token already says who it is
            if not p.signed_in:  # too late: with the line closed the game knows that it has to sign in again
                raise Bad("nothing to resume")
            return {}
        if not p.signed_in:
            return None
        if k == (9, 8):
            return {"PSS": {"ADRS": "", "CSIG": b"", "PJID": "", "PORT": 0, "TIID": 0}, "TELE": self.telemetry(),
                    "TICK": {"ADRS": "127.0.0.1", "PORT": 8999, "SKEY": "local"}, "UROP": {"TMOP": 0, "UID": p.id}}
        if k == (9, 5):
            return self.telemetry()
        if k == (9, 1):
            return {"CONF": Map()}
        if k == (9, 0xA):
            key = r.get("KEY", "")
            return {"DATA": p.settings.get(key, ""), "KEY": key}
        if k == (9, 0xC):
            return {"SMAP": Map(p.settings.items())}
        if k == (9, 0xB):
            key, data = r.get("KEY", ""), r.get("DATA", "")
            if isinstance(key, str) and isinstance(data, str) and len(key) < 64 and len(data) < 4096 and \
                    (key in p.settings or len(p.settings) < 32):
                p.settings[key] = data
            return {}
        if k == (9, 4):
            ids = [x for x in r.get("LSID") or [] if isinstance(x, str)]
            return {"SMAP": Map((x, TEXT.get(x, x)) for x in ids)}
        if k == (1, 0x1D):
            return {"NLST": [{"DEVI": "", "GDAY": "2015-09-15T0:0Z", "GNAM": (r.get("GNLS") or [""])[0], "ID": 1, "ISCO": 0,
                              "PID": p.id, "PJID": r.get("PJID", ""), "PRCA": 0, "PRID": "", "STAT": 1, "STRC": 0,
                              "TAG": r.get("ETAG", ""), "TDAY": "", "TYPE": 1, "UCNT": 0, "VER": 0}]}
        if k == (1, 0x1E):
            return {"AMU": 0, "ASRC": "303107", "CO": "US", "DOB": "1990-01-01", "DTCR": "2015-01-01", "GOPT": 0,
                    "LATH": "2015-01-01", "LN": "en", "MAIL": "", "PML": "", "RC": 0, "STAS": 2, "STAT": 2, "TOSV": "1",
                    "TPOT": 0, "UDU": 0, "UID": p.id}
        if k == (0x8C9, 1):
            return {"LSIN": [{"DEF": 0, "HLAB": "", "ID": i, "LABL": i, "LOCF": 0, "TOGG": 0} for i in SETTINGS]}
        if k == (0x8C9, 2):
            return {"LGRP": [{"ID": g, "LSET": [x for w in v.values() for x in w],
                              "LVWS": [{"ID": n, "LVDS": [{"DEFS": "0", "HLAB": "", "ID": i, "TOGG": 0, "VAL": ""} for i in w]}
                                       for n, w in v.items()]} for g, v in GROUPS.items()]}
        if k == (0x7802, 0x14):
            if isinstance(r.get("ADDR"), U):
                p.net = r["ADDR"]
            self.notify(0x7802, 1, {"DATA": p.network(), "SUBS": 1, "USID": p.id})
            return {}
        if k == (0x7802, 8):
            p.hardware = r.get("HWFG", 0) if isinstance(r.get("HWFG", 0), int) else 0
            return {}
        if k == (0x7802, 0xC):
            o = self.find(r)
            return self.user(o) if o else None
        if k == (0x7802, 0xD):
            return {"ULST": [self.user(o) for o in map(self.find, r.get("ULST") or []) if o]}
        if component == 4:
            return self.room_answer(command, r)
        return None

    def telemetry(self):
        return {"ADRS": "127.0.0.1", "ANON": 0, "DISA": "", "FILT": "", "LOC": ENGLISH, "NOOK": "", "PORT": 9988,
                "SDLY": 15000, "SESS": "local", "SKEY": "local", "SPCT": 0, "STIM": ""}

    def user(self, o):
        return {"EDAT": o.network(), "FLGS": 3, "USER": o.identity()}

    def find(self, q):
        """A game may look up itself and its partner, nobody else."""
        if not isinstance(q, dict):
            return None
        for o in (self.player, self.player.partner):
            if o and ((q.get("ID") and o.id == q["ID"]) or (q.get("EXID") and o.xuid == q["EXID"]) or
                      (q.get("NAME") and o.name == q["NAME"])):
                return o
        return None

    def room_answer(self, command, r):
        p, server = self.player, self.server
        if command == 1:
            if p.room:
                p.room.leave(p.id, 0, 6)
            if FORCED_SETTINGS:
                r["ATTR"] = merge(r.get("ATTR"), FORCED_SETTINGS)
            r["PMAX"] = 2
            room = Room(server, p, r)
            server.rooms[room.id] = room
            seat = room.sit(p, r)
            self.notify(4, 0x14, {"GAME": room.data(), "PROS": [room.seat_data(seat)], "REAS": U(0, {"DCTX": 0})})
            return {"GID": room.id}
        if command == 9:
            # Joined through an invite: the game names only the player who invited, not the room.
            h = p.partner
            room = h.room if h else None
            if not room or room.host is not h or len(room.seats) != 1 or room is p.room:
                debug(p.name, "could not join: no open room")
                return None
            if p.room:
                p.room.leave(p.id, 0, 6)
            seat, other = room.sit(p, r), room.seats[0]
            # Both hear about each other before the room message.
            other.player.notify(0x7802, 2, {"DATA": p.network(), "USER": p.identity()})
            self.notify(0x7802, 2, {"DATA": other.player.network(), "USER": other.player.identity()})
            other.player.notify(4, 0x15, {"GID": room.id, "PDAT": room.seat_data(seat)})
            self.notify(4, 0x14, {"GAME": room.data(), "PROS": [room.seat_data(s) for s in room.seats], "REAS": U(0, {"DCTX": 1})})
            log(p.name, "joined the room of", h.name)
            return {"GID": room.id, "JGS": 0}
        room = p.room
        if not room or r.get("GID") != room.id:
            return None
        host = room.host is p
        if command in (0xF, 0x1A) and host:
            room.nonce, room.session = r.get("XNNC", b""), r.get("XSES", b"")
            room.tell_all(0x73, {"GID": room.id, "XNNC": room.nonce, "XSES": room.session})
            if command == 0xF:
                room.connected(room.seats[0])
                room.opened = time.monotonic()
                log(p.name, "opened a room")
                server.invite_when_ready(p)
            return {}
        if command == 3 and host:
            room.state = r.get("GSTA", 0)
            room.tell_all(0x64, {"GID": room.id, "GSTA": room.state})
            if room.state == 131:
                log("match:", " - ".join(s.player.name for s in room.seats))
            return {}
        if command == 4 and host:
            room.r["GSET"] = r.get("GSET", 0)
            room.tell_all(0x6E, {"ATTR": r.get("GSET", 0), "GID": room.id})
            return {}
        if command == 7 and host:
            room.r["ATTR"] = merge(room.r.get("ATTR"), r.get("ATTR"))
            room.tell_all(0x50, {"ATTR": r.get("ATTR"), "GID": room.id})
            return {}
        if command == 8:
            for s in room.seats:
                if s.player.id == r.get("PID"):
                    s.attributes = merge(s.attributes, r.get("ATTR"))
            room.tell_all(0x5A, {"ATTR": r.get("ATTR"), "GID": room.id, "PID": r.get("PID", 0)})
            return {}
        if command == 0x1D:
            for t in r.get("TARG") or []:
                if not isinstance(t, dict):
                    continue
                other = t.get("PID")
                if t.get("STAT") == 2:
                    room.links.add((p.id, other))
                    continue
                room.links.discard((p.id, other))
                # The link to that player is dead: out of the room (1 = connection lost), else this game waits for ever.
                if other != p.id and any(s.player.id == other and s.state == 4 for s in room.seats):
                    log(p.name, "lost the link to the other player")
                    room.leave(other, 0, 1)
            for s in list(room.seats):  # connected = both directions reported
                others, i = [o.player.id for o in room.seats if o is not s], s.player.id
                if s.state != 4 and others and all((i, x) in room.links and (x, i) in room.links for x in others):
                    room.connected(s)
            return {}
        if command in (0xB, 2):
            if command == 2 and host:
                room.close(r.get("REAS", 0))
                return {"GID": room.id}
            who = r.get("PID", p.id)
            if who == p.id or host:
                log(p.name, "left the room" if who == p.id else "removed the other player")
                room.leave(who, r.get("CNTX", 0), r.get("REAS", 0))
            return {}
        return None


def send(writer, data):
    if writer.is_closing():
        return
    if writer.transport.get_write_buffer_size() > 512 * 1024:  # nobody is reading at the other end
        writer.transport.abort()
        return
    writer.write(data)


class Relay(asyncio.DatagramProtocol):
    def __init__(self, server):
        self.server, self.transport = server, None

    def connection_made(self, transport):
        self.transport = transport

    def datagram_received(self, data, address):
        if len(data) < 11 or len(data) > 1500 or data[:2] != b"ST":
            return
        p = self.server.by_key.get(data[3:11])
        if not p:
            return
        now = time.monotonic()
        p.budget = min(RELAY_PACKETS_S, p.budget + (now - p.budget_at) * RELAY_PACKETS_S)
        p.budget_at = now
        if p.budget < 1:
            return
        p.budget -= 1
        kind = data[2:3]
        if kind == b"H":
            if p.udp != address:
                p.udp = address
                self.server.introduce(p)
            self.transport.sendto(b"STh" + data[3:], address)
        elif kind == b"R":
            o = p.partner
            if o and o.udp:
                self.server.relayed += 1
                self.transport.sendto(b"STr" + o.udp_key + data[11:], o.udp)

    def error_received(self, exc):
        pass


class Server:
    def __init__(self, password=""):
        self.password = password
        self.players, self.by_key, self.by_code, self.rooms = {}, {}, {}, {}  # players by token
        self.addresses = {}      # open TCP connections per address
        self.waiting = {}        # connections that haven't signed in yet, oldest first
        self.flood_told = 0      # when the log last mentioned a flood of them
        self.wrong = {}          # address -> times of wrong passwords
        self.relayed = 0

    async def start(self, bind, port):
        loop = asyncio.get_running_loop()
        self.tcp = await asyncio.start_server(self.accept, bind, port, limit=MAX_MESSAGE)
        _, self.relay = await loop.create_datagram_endpoint(lambda: Relay(self), local_addr=(bind, port))
        self.port = port

    async def accept(self, reader, writer):
        address = (writer.get_extra_info("peername") or ("?",))[0]
        if self.addresses.get(address, 0) >= MAX_PER_ADDRESS:
            writer.transport.abort()
            return
        self.addresses[address] = self.addresses.get(address, 0) + 1
        self.waiting[writer] = True
        if len(self.waiting) > MAX_WAITING:  # drop the oldest, not the newest: a flood can't keep real players out
            oldest = next(iter(self.waiting))
            del self.waiting[oldest]
            oldest.transport.abort()
            if not self.flood_told or time.monotonic() - self.flood_told > 60:
                self.flood_told = time.monotonic()
                log("many connections that don't sign in; dropping the oldest ones")
        try:
            writer.get_extra_info("socket").setsockopt(6, 1, 1)  # TCP_NODELAY
            first = await asyncio.wait_for(self.line(reader), FIRST_LINE_S)
            if first == ["STICKTOSS", str(VERSION), "HELLO"]:
                await self.talk(reader, writer, address)
            elif len(first) == 4 and first[:3] == ["STICKTOSS", str(VERSION), "GAME"] and first[3] in self.players:
                self.waiting.pop(writer, None)
                await self.game(self.players[first[3]], reader, writer)
            elif first[:1] == ["STICKTOSS"] and first[1:2] != [str(VERSION)]:
                send(writer, b"NO server_version\n")
        except (OSError, EOFError, asyncio.TimeoutError, asyncio.LimitOverrunError, Bad) as e:
            debug("connection ended:", type(e).__name__, e if isinstance(e, Bad) else "")
        except (TypeError, ValueError, KeyError, AttributeError, IndexError, RecursionError) as e:  # a message that makes no sense
            log("connection closed, message not understood:", type(e).__name__)
        finally:
            self.waiting.pop(writer, None)
            self.addresses[address] -= 1
            if not self.addresses[address]:
                del self.addresses[address]
            writer.close()

    @staticmethod
    async def line(reader):
        b = await reader.readuntil(b"\n")
        if len(b) > 400:
            raise Bad("line too long")
        return b.decode("ascii", "replace").split()

    # ---- the player's own line --------------------------------------------------------------------------
    async def talk(self, reader, writer, address):
        nonce = secrets.token_hex(16)
        send(writer, f"WELCOME {nonce} {1 if self.password else 0}\n".encode())
        w = await asyncio.wait_for(self.line(reader), FIRST_LINE_S)
        p, no = None, ""
        if len(w) == 2 and w[0] == "RESUME":
            p = self.players.get(w[1])
            no = "" if p else "resume"
        elif len(w) in (7, 8) and w[0] == "LOGIN":
            p, no = self.login(w[1:7], nonce, address, w[7] if len(w) == 8 else "")
        else:
            no = "request"
        if not p:
            send(writer, f"NO {no}\n".encode())
            await writer.drain()
            return
        self.waiting.pop(writer, None)
        if p.gone_timer:
            p.gone_timer.cancel()
            p.gone_timer = None
        old, p.line = p.line, writer
        if old:
            old.close()
        p.say("OK", p.token, p.udp_key.hex(), p.code)
        if p.partner:  # catch up on what was said while the line was down
            self.introduce(p)
            self.invite_when_ready(p.partner)
        elif w[0] == "RESUME":
            p.say("UNPEER", "gone")
        try:
            while True:
                w = await asyncio.wait_for(self.line(reader), IDLE_S)
                if w == ["BYE"]:
                    p.line = None
                    self.forget(p)
                    return
                if w:
                    self.command(p, w)
        finally:
            if p.line is writer:
                p.line = None
                p.gone_timer = asyncio.get_running_loop().call_later(SESSION_GRACE_S, self.forget, p)

    def login(self, w, nonce, address, old_token):
        name, xuid, build, files, direct, proof = w
        if not (re.fullmatch(r"[A-Za-z0-9_-]{1,15}", name) and re.fullmatch(r"[0-9A-F]{16}", xuid) and int(xuid, 16) and
                re.fullmatch(r"[0-9a-f]{16}", build) and re.fullmatch(r"[0-9a-f]{16}", files) and direct in ("0", "1")):
            return None, "request"
        if self.password:
            now = time.monotonic()
            tries = self.wrong[address] = [t for t in self.wrong.get(address, []) if now - t < 600]
            if len(tries) >= 10:
                return None, "slow_down"
            good = hmac.new(self.password.encode(), nonce.encode(), hashlib.sha256).hexdigest()
            if not hmac.compare_digest(good, proof if proof.isascii() else ""):
                tries.append(now)
                if len(self.wrong) > 1000:
                    self.wrong = {a: t for a, t in self.wrong.items() if t and now - t[-1] < 600}
                return None, "password"
            if not tries:
                del self.wrong[address]
        old = self.players.get(old_token)
        if old and old.xuid == int(xuid, 16):  # the same game with new settings; its last line broke off
            self.forget(old)
        if any(o.xuid == int(xuid, 16) for o in self.players.values()):
            return None, "still_here"
        if len(self.players) >= MAX_SESSIONS or sum(o.address == address for o in self.players.values()) >= MAX_PLAYERS_PER_ADDRESS:
            return None, "full"
        p = Player(name, int(xuid, 16), build, files, direct == "1")
        p.address = address
        while not p.code or p.code in self.by_code:
            p.code = "".join(secrets.choice(CODE_LETTERS) for _ in range(6))
        self.players[p.token] = self.by_key[p.udp_key] = self.by_code[p.code] = p
        log(p.name, "is here;", len(self.players), "online")
        return p, ""

    def command(self, p, w):
        if w[0] == "PING":
            p.say("PONG")
        elif w[0] == "ROSTER" and len(w) == 2 and len(w[1]) <= 64:
            p.roster = w[1]
        elif w[0] == "ROOM" and len(w) == 2 and re.fullmatch(r"[0-9A-F]{120}", w[1]):
            p.session_info = w[1]
        elif w[0] == "LAN" and len(w) == 2 and re.fullmatch(r"\d{1,3}(\.\d{1,3}){3}:\d{1,5}", w[1]):
            p.lan = w[1]  # the other player's game believes it only when it is a home network address
        elif w[0] == "LEAVE":
            self.part(p, "left")
            p.say("UNPEER", "left")
        elif w[0] == "JOIN" and len(w) == 2:
            self.join(p, w[1].upper())

    def join(self, p, code):
        now = time.monotonic()
        p.tries = [t for t in p.tries if now - t < 60]
        if len(p.tries) >= 10:
            p.say("REFUSED", "slow_down")
            return
        p.tries.append(now)
        h = self.by_code.get(code)
        no = ("code" if not h else "own_code" if h is p else
              "room_full" if (h.room and len(h.room.seats) > 1) or
              (h.partner not in (None, p) and h.partner.line and h.partner.joining) else
              "in_match" if p.room and len(p.room.seats) > 1 else
              "name" if h.name.lower() == p.name.lower() else
              "build" if h.build != p.build else "files" if h.files != p.files else
              "roster" if h.roster and p.roster and h.roster != p.roster else "")
        if no:
            log(p.name, "could not join", (h.name if h and h is not p else "anybody") + ":", no)
            p.say("REFUSED", no)
            return
        if p.partner is not h:
            self.part(p, "left")
            self.part(h, "replaced")
            p.partner, h.partner = h, p
            p.link_key = h.link_key = secrets.token_hex(8)
            log(p.name, "and", h.name, "are together")
            self.introduce(p)
        p.joining = True
        p.say("WAIT", h.name)
        self.invite_when_ready(h)

    def introduce(self, p):
        """Tell both players where to find each other (again, when an address changed)."""
        o = p.partner
        if not o:
            return
        for a, b in ((p, o), (o, p)):
            both = a.direct and b.direct
            where = "%s:%d" % b.udp[:2] if both and b.udp else "-"
            a.say("PEER", "%016X" % b.xuid, b.name, a.link_key, where, b.lan if both else "-")

    def part(self, p, why):
        o, p.partner, p.joining = p.partner, None, False
        if o:
            o.partner, o.joining = None, False
            o.say("UNPEER", why)
            p.say("UNPEER", why)

    def invite_when_ready(self, h):
        guest, room = h.partner, h.room
        if not guest or not guest.joining or not guest.line or not h.session_info or not room or room.host is not h or not room.opened:
            return
        wait = room.opened + INVITE_AFTER_S - time.monotonic()
        if wait > 0:
            asyncio.get_running_loop().call_later(wait + 0.05, self.invite_when_ready, h)
        elif len(room.seats) == 1:
            guest.joining = False
            if h.roster and guest.roster and h.roster != guest.roster:  # known only since the menus were opened
                log(guest.name, "could not join", h.name + ": roster")
                guest.say("REFUSED", "roster")
                return
            log("invite:", guest.name, "to the room of", h.name)
            guest.say("INVITE", "%016X" % h.xuid, h.session_info)

    def forget(self, p):
        self.part(p, "gone")
        if p.game:
            p.game.writer.close()
        self.game_gone(p)
        self.players.pop(p.token, None)
        self.by_key.pop(p.udp_key, None)
        self.by_code.pop(p.code, None)
        log(p.name, "has left;", len(self.players), "online")

    # ---- the game's line ------------------------------------------------------------------------------------
    async def game(self, p, reader, writer):
        me = GameLine(self, p, reader, writer)
        first = await asyncio.wait_for(reader.readexactly(4), FIRST_LINE_S)
        if first[2:4] == b"\0\5":  # the short question to EA's directory, on a connection of its own
            head = first + await asyncio.wait_for(reader.readexactly(8), FIRST_LINE_S)
            me.frame(5, 1, 1, int.from_bytes(head[9:12], "big") & 0xFFFFF, me.answer(5, 1, {}))
            await writer.drain()
            await asyncio.wait_for(reader.read(MAX_MESSAGE), FIRST_LINE_S)
            await asyncio.sleep(1)
            return
        reader = me.reader = Again(reader, first)
        if p.game_timer:
            p.game_timer.cancel()
            p.game_timer = None
        old, p.game = p.game, me
        if old:
            old.writer.close()
        try:
            await me.run()
        finally:
            if p.game is me:
                p.game = None
                p.game_timer = asyncio.get_running_loop().call_later(GRACE_S, self.game_gone, p)

    def game_gone(self, p):
        if p.game_timer:
            p.game_timer.cancel()
            p.game_timer = None
        p.signed_in = False
        if p.room:
            log(p.name, "dropped out of the room")
            p.room.leave(p.id, 0, 1)


class Again:
    """A reader whose first bytes were already looked at."""

    def __init__(self, reader, first):
        self.reader, self.first = reader, first

    async def readexactly(self, n):
        a, self.first = self.first[:n], self.first[n:]
        return a + await self.reader.readexactly(n - len(a)) if len(a) < n else a


async def main():
    global DEBUG
    a = argparse.ArgumentParser(description="Sticktoss online play server (experimental)")
    a.add_argument("--bind", default="0.0.0.0", help="address to listen on (default: all)")
    a.add_argument("--port", type=int, default=42130, help="TCP and UDP port (default 42130)")
    a.add_argument("--debug", action="store_true", help="log every message of the games")
    o = a.parse_args()
    DEBUG = o.debug
    password = os.environ.get("STICKTOSS_PASSWORD", "")
    if password and not re.fullmatch(r"[!-~]{1,63}", password):  # the game can't send any other
        sys.exit("STICKTOSS_PASSWORD: use 1 to 63 plain letters, digits or signs, no spaces.")
    server = Server(password)
    await server.start(o.bind, o.port)
    log(f"ready on port {o.port} (TCP and UDP),", "password needed" if password else "NO password: anybody can use it")
    async with server.tcp:
        await server.tcp.serve_forever()


if __name__ == "__main__":
    try:
        asyncio.run(main())
    except KeyboardInterrupt:
        sys.exit(0)
