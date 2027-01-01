"""Protocol tests for online/server (nsmbw-server) with fake clients, no game needed.

    python server_test.py [host:port]

Starts nothing: run the server first. Checks room join and the 4-player cap, state forwarding,
event de-duplication (two clients take the same coin), course replay for a late joiner, ready/start,
a silent client timing out while the others keep going, and garbage packets.
"""
import socket
import struct
import sys
import time

MAGIC, VER = 0x4C4E4F53, 21
HELLO, READY, STATE, EVENTS, BYE = 1, 2, 3, 4, 5
WELCOME, REJECT, ROOM, PEERSTATE, PEEREVENTS, PEERENTITIES = 11, 12, 13, 14, 15, 16
ENTITIES = 6
EV_KILL, EV_TILE, EV_FLAG, EV_START, EV_SPAWN, EV_PLAYER_HIT, EV_STAR_COIN = 1, 2, 3, 4, 7, 8, 9
NOCOURSE = 0xFFFF
HOST = sys.argv[1] if len(sys.argv) > 1 else "127.0.0.1:52140"
ADDR = (HOST.split(":")[0], int(HOST.split(":")[1]))


def hdr(t):
    return struct.pack("<IBB", MAGIC, VER, t)


def state(seq, course, x=0.0, y=0.0, parts=15):
    """A PlayerState as WriteState has it: the core, then the parts said to follow (15: all, as nothing)."""
    body = struct.pack("<IH7B3f2f3hHffHfB", seq, course, 0, 1, 0, 0, 0, 0, 0, x, y, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0xFFFF, 0, parts)
    for bit, size in ((1, 13), (2, 19), (4, 48), (8, 28)):
        if parts & bit:
            body += bytes(size)
    return hdr(STATE) + body


def pack_event(e):
    numbers = list(e[3:]) + [0] * (10 - len(e[3:]))
    mask = sum(1 << i for i, v in enumerate(numbers) if v)
    return struct.pack("<BBHH", e[0], e[1], e[2], mask) + b"".join(struct.pack("<I", v) for v in numbers if v)


def unpack_event(body, off):
    typ, slot, course, mask = struct.unpack_from("<BBHH", body, off)
    off += 6
    numbers = []
    for i in range(10):
        if mask & (1 << i):
            numbers.append(struct.unpack_from("<I", body, off)[0])
            off += 4
        else:
            numbers.append(0)
    return (typ, slot, course, *numbers[:5]), off


class Fake:
    def __init__(self, name, room="test"):
        self.s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.s.settimeout(0.05)
        self.name, self.room = name, room
        self.slot = None
        self.rejected = False
        self.room_info = None
        self.events = []      # applied events from the server
        self.entities = []    # (slot, course, area, [(key, x, y)]) from the others
        self.peer_states = {}
        self.peer_parts = {}  # slot -> which parts of its state came with each packet
        self.in_applied = 0
        self.out = []         # our unacked events
        self.out_first = 1
        self.seq = 0

    def send(self, data):
        self.s.sendto(data, ADDR)

    def hello(self):
        self.send(hdr(HELLO) + self.room.encode().ljust(24, b"\0") + self.name.encode().ljust(16, b"\0"))

    def send_events(self):
        body = struct.pack("<IIB", self.in_applied, self.out_first, len(self.out))
        for e in self.out:
            body += pack_event(e)
        self.send(hdr(EVENTS) + body)

    def event(self, typ, course, a, b=0, c=0, d=0, e=0):
        self.out.append((typ, 0, course, a, b, c, d, e))
        self.send_events()

    def poll(self, t=0.2):
        end = time.time() + t
        while time.time() < end:
            try:
                data, _ = self.s.recvfrom(2048)
            except socket.timeout:
                continue
            except ConnectionResetError:
                continue
            magic, ver, typ = struct.unpack_from("<IBB", data)
            body = data[6:]
            if typ == WELCOME:
                self.slot = body[0]
            elif typ == REJECT:
                self.rejected = True
            elif typ == ROOM:
                slots = []
                for i in range(4):
                    con, rdy, course = struct.unpack_from("<BBH", body, i * 20)
                    nm = body[i * 20 + 4:i * 20 + 20].split(b"\0")[0].decode()
                    slots.append((con, rdy, course, nm))
                self.room_info = slots
            elif typ == PEERSTATE:
                slot = body[0]
                seq, course = struct.unpack_from("<IH", body, 5)
                x = struct.unpack_from("<f", body, 5 + 13)[0]
                self.peer_states[slot] = (seq, course, x)
                self.peer_parts.setdefault(slot, []).append(body[5 + 55])
            elif typ == PEERENTITIES:
                slot, course, area, n = struct.unpack_from("<BHBB", body)
                ents = []
                for i in range(n):
                    hi, lo, x, y, sx, sy, d, f, _, _, _ = struct.unpack_from("<IIffffBBhIH", body, 5 + i * 34)
                    ents.append(((hi << 32) | lo, x, y))
                self.entities.append((slot, course, area, ents))
            elif typ == PEEREVENTS:
                ack, first, n = struct.unpack_from("<IIB", body)
                # our channel
                while self.out and self.out_first <= ack:
                    self.out.pop(0)
                    self.out_first += 1
                off = 9
                seq = first
                for _ in range(n):
                    e, off = unpack_event(body, off)
                    if seq == self.in_applied + 1:
                        self.in_applied = seq
                        self.events.append(e)
                    seq += 1
                if n:
                    self.send_events()   # ack


def pump(clients, t=0.3):
    end = time.time() + t
    while time.time() < end:
        for c in clients:
            c.poll(0.02)


failures = 0


def check(cond, what):
    global failures
    print(("PASS " if cond else "FAIL ") + what)
    if not cond:
        failures += 1


room = "t%d" % int(time.time())
cs = [Fake("P%d" % i, room) for i in range(5)]
for c in cs[:4]:
    c.hello()
pump(cs[:4])
check(sorted(c.slot for c in cs[:4]) == [0, 1, 2, 3], "four players join one room with slots 1-4")
extra = cs[4:] + [Fake("P%d" % i, room) for i in range(5, 9)]
for c in extra[:4]:
    c.hello()
pump(extra[:4], 0.3)
check(sorted(c.slot for c in extra[:4]) == [4, 5, 6, 7], "four more join it, slots 5-8")
extra[4].hello()
pump(extra, 0.3)
check(extra[4].rejected and extra[4].slot is None, "a ninth player is refused (room full)")
for c in extra[:4]:
    c.send(hdr(BYE))
pump(cs[:4], 0.2)
other = Fake("Solo", room + "b")
other.hello()
pump([other])
check(other.slot == 0, "a second room is independent")

# states are forwarded to everyone else, newest wins on the client
COURSE = (0 << 8) | 1
for i, c in enumerate(cs[:4]):
    c.send(state(10, COURSE, x=100.0 * i))
pump(cs[:4])
check(all(len(c.peer_states) == 3 for c in cs[:4]), "each player receives the other three players' states")
check(cs[0].peer_states[2][2] == 200.0, "positions arrive intact")
check(not other.peer_states, "the other room sees none of it")

# after a whole state, only what changed goes on; one in another course gets whole ones, now and then
cs[3].send(state(11, (0 << 8) | 2))
pump(cs[:4], 0.3)
for c in cs[:4]:
    c.peer_parts.clear()
for n in range(30):
    cs[0].send(state(11 + n, COURSE, x=1.0, parts=0))
    time.sleep(0.015)
pump(cs[:4], 0.2)
near, far = cs[1].peer_parts.get(cs[0].slot, []), cs[3].peer_parts.get(cs[0].slot, [])
check(len(near) == 30 and near[0] == 15 and set(near[1:]) == {0}, "in the course: one whole state, then changes as they come (%d)" % len(near))
check(0 < len(far) <= 12 and set(far) == {15}, "a player in another course gets whole states, seldom (%d of 30)" % len(far))
cs[3].send(state(12, COURSE))
pump(cs[:4], 0.2)
cs[0].send(state(50, COURSE, parts=0))
cs[0].send(state(51, COURSE, parts=0))
pump(cs[:4], 0.2)
far = cs[3].peer_parts.get(cs[0].slot, [])
check(far[-2:] == [15, 0], "coming into the course: one whole state, then the changes")

# two players take the same coin: the server keeps one
cs[0].event(EV_KILL, COURSE, (0 << 16) | 17)
cs[1].event(EV_KILL, COURSE, (0 << 16) | 17)
pump(cs[:4], 0.5)
kills = [[e for e in c.events if e[0] == EV_KILL] for c in cs[:4]]
check(len(kills[2]) == 1 and len(kills[3]) == 1, "a sprite taken twice at once is reported once")
check(not cs[0].out and not cs[1].out, "reliable events are acknowledged")

# a tile change and a flag
cs[2].event(EV_TILE, COURSE, (0 << 24) | (1 << 16), (40 << 16) | 20, 0x30)
cs[3].event(EV_FLAG, COURSE, 5, 1)
pump(cs[:4], 0.5)
check(any(e[0] == EV_TILE for e in cs[0].events) and any(e[0] == EV_FLAG for e in cs[0].events),
      "block and switch changes reach the others")

# an item comes out of a block for one player: the others in the course see it appear, live
cs[0].event(EV_SPAWN, COURSE, (0 << 24) | 1, (60 << 16) | 0, 0x11, struct.unpack("<I", struct.pack("<f", 320.0))[0],
            struct.unpack("<I", struct.pack("<f", -480.0))[0])
pump(cs[:4], 0.5)
check(all(any(e[0] == EV_SPAWN and e[1] == cs[0].slot and e[5] == 0x11 for e in c.events) for c in cs[1:4]),
      "an item spawn reaches the others with its settings")
# the item, collected by two players at once: one report
cs[1].event(EV_KILL, COURSE, 0xFE000000 | cs[0].slot, 1)
cs[2].event(EV_KILL, COURSE, 0xFE000000 | cs[0].slot, 1)
pump(cs[:4], 0.5)
check(len([e for e in cs[3].events if e[0] == EV_KILL and e[3] >> 24 == 0xFE]) == 1, "an item collected twice at once is reported once")
# a star coin taken by two players at once: everyone hears of it once
cs[0].event(EV_STAR_COIN, COURSE, 1)
cs[1].event(EV_STAR_COIN, COURSE, 1)
pump(cs[:4], 0.5)
check(len([e for e in cs[3].events if e[0] == EV_STAR_COIN and e[3] == 1]) == 1, "a star coin taken twice at once is announced once")
# a player stomps another: only that player hears of it (once, live)
cs[0].event(EV_PLAYER_HIT, COURSE, cs[2].slot, 1)
pump(cs[:4], 0.5)
hits = [[e for e in c.events if e[0] == EV_PLAYER_HIT] for c in cs[:4]]
check(len(hits[2]) == 1 and hits[2][0][1] == cs[0].slot and not hits[1] and not hits[3] and not hits[0],
      "a stomp on a player reaches that player only")
# enemy positions: relayed to the others in that course only
ent = struct.pack("<HBB", COURSE, 0, 2) + struct.pack("<IIffffBBhIH", 0, 77, 500.0, -600.0, 1.0, 0.0, 0, 0, 0, 0, 0) \
    + struct.pack("<IIffffBBhIH", 0, 78, 520.0, -600.0, -1.0, 0.0, 1, 0, 0, 0, 0)
cs[1].send(hdr(ENTITIES) + ent)
pump(cs[:4], 0.3)
check(all(any(s == cs[1].slot and len(es) == 2 and es[0][0] == 77 and es[1][1] == 520.0 for s, _, _, es in c.entities)
          for c in (cs[0], cs[2], cs[3])) and not cs[1].entities, "enemy positions reach the other players in the course")
check(not other.entities, "and nobody in another room")

# a block used up by two players at once: the others hear of it once
EV_BLOCK_USED = 12
cs[0].event(EV_BLOCK_USED, COURSE, 0, (1736 << 16) | 576)
cs[1].event(EV_BLOCK_USED, COURSE, 0, (1736 << 16) | 576)
# two items come out, the first is taken
cs[0].event(EV_SPAWN, COURSE, 50, 60 << 16, 0x11)
cs[0].event(EV_SPAWN, COURSE, 51, 60 << 16, 0x11)
pump(cs[:4], 0.3)
cs[1].event(EV_KILL, COURSE, 0xFE000000 | cs[0].slot, 50)
pump(cs[:4], 0.3)
check(len([e for e in cs[2].events if e[0] == EV_BLOCK_USED]) == 1, "a block used twice at once is reported once")

# one player leaves the course and comes back (a miss): it gets the course's world again
cs[3].send(state(61, NOCOURSE))
pump(cs[:4], 0.2)
before = len(cs[3].events)
cs[3].send(state(62, COURSE))
pump(cs[:4], 0.5)
replay = cs[3].events[before:]
check(len([e for e in replay if e[0] == EV_KILL and e[3] >> 24 != 0xFE]) == 1 and any(e[0] == EV_TILE for e in replay),
      "re-entering a course replays its kills and tiles")
check(len([e for e in replay if e[0] == EV_BLOCK_USED]) == 1, "and its used blocks")
check([e[3] for e in replay if e[0] == EV_SPAWN and e[3] in (50, 51)] == [51], "and the items still out, not the one taken")

# packet loss: drop the server's events by not acking, they come again
keep = lambda: [c.send(state(10, COURSE)) for c in cs[:4]]   # heard from: not dropped as silent meanwhile
keep()
lost = Fake("Lossy", room + "c")
lost.hello()
pump([lost])
helper = Fake("Helper", room + "c")
helper.hello()
pump([lost, helper])
lost.send(state(1, COURSE))
helper.send(state(1, COURSE))
pump([lost, helper], 0.2)
helper.event(EV_KILL, COURSE, 99)
time.sleep(0.15)
try:
    while True:
        lost.s.recvfrom(2048)          # throw away everything (lost packets)
except (socket.timeout, ConnectionResetError):
    pass
pump([lost, helper], 0.6)
check(any(e[0] == EV_KILL and e[3] == 99 for e in lost.events), "lost reliable events are resent")

keep()
# garbage does not crash the server
junk = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
for blob in (b"", b"x", hdr(STATE), hdr(EVENTS) + b"\xff" * 9 + b"\x28", struct.pack("<IBB", MAGIC, VER, 200), b"\0" * 1500):
    junk.sendto(blob, ADDR)
time.sleep(0.2)
cs[0].send(state(70, COURSE, x=5.0))
pump(cs[:4], 0.3)
check(cs[1].peer_states[cs[0].slot][0] == 70, "server survives malformed packets")

# ready + start
for c in cs[:4]:
    c.send(hdr(READY) + struct.pack("<BH", 1, (1 << 8) | 2))
pump(cs[:4], 0.5)
check(all(any(e[0] == EV_START and e[2] == (1 << 8) | 2 for e in c.events) for c in cs[:4]),
      "all ready: every player is sent into the course")

# one player goes silent: the others are not affected, it is dropped after the timeout
silent = cs[1]
silent.send(state(79, COURSE))   # its last packet
t0 = time.time()
seq = 80
dropped = False
while time.time() - t0 < 8:
    for c in (cs[0], cs[2], cs[3]):
        c.send(state(seq, COURSE, x=float(seq)))
    seq += 1
    pump((cs[0], cs[2], cs[3]), 0.05)
    if cs[0].room_info and cs[0].room_info[silent.slot][0] == 0:
        dropped = True
        break
check(dropped and 2.0 < time.time() - t0 < 4.0,   # timed from its last packet, a little before t0
      "a silent player is dropped after ~2.5 s (took %.1f s)" % (time.time() - t0))
check(cs[2].peer_states[cs[0].slot][0] >= seq - 2, "the others kept receiving each other the whole time")
silent.send(state(999, COURSE))
pump([silent], 0.3)
check(silent.rejected, "the dropped player is told to rejoin")
silent.rejected = False
silent.slot = None
silent.hello()
pump(cs[:4], 0.3)
check(silent.slot is not None, "it can join again")

for c in cs[:4]:
    c.send(hdr(BYE))
print("%d failure(s)" % failures)
sys.exit(1 if failures else 0)
